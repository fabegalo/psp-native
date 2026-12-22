"""The private Linux compiler of preparation: pinned Ubuntu 24.04 packages and an H.264-only FFmpeg.

Nothing is installed in the system and no administrator is asked: the packages are downloaded from Ubuntu's
dated archive, checked against release-tools.lock.json and unpacked into the user's tools folder. Two roots
keep them apart: host/ holds the compiler and its libraries, sysroot/ the headers and libraries it links.
FFmpeg is compiled here from its pinned source with only the H.264 decoder, and stays a shared library.
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import tarfile
import tempfile
import time
import urllib.parse
import urllib.request

COMMANDS = ('clang', 'clang++', 'ld', 'ar', 'ranlib', 'nm', 'strip', 'make')


def sha(data):
    return hashlib.sha256(data).hexdigest()


def fetch(url, expected):
    """A pinned download, held in memory until its SHA-256 matches; transport errors are retried."""
    for attempt in range(4):
        try:
            with urllib.request.urlopen(url, timeout=60) as response:
                data = response.read()
        except OSError as error:
            if attempt == 3:
                raise ValueError(f'could not download {url}: {error}') from error
            time.sleep(2 ** attempt)
            continue
        if sha(data) != expected:
            raise ValueError('SHA-256 mismatch: ' + url)
        return data


def deb_files(data):
    """The data archive of a Debian package (an ar archive), as a tar stream."""
    if data[:8] != b'!<arch>\n':
        raise ValueError('not a Debian package')
    at = 8
    while at + 60 <= len(data):
        name, size = data[at:at + 16].decode('ascii').strip().rstrip('/'), int(data[at + 48:at + 58])
        if name.startswith('data.tar'):
            return tarfile.open(fileobj=io.BytesIO(data[at + 60:at + 60 + size]), mode='r:*')
        at += 60 + size + (size & 1)
    raise ValueError('the Debian package has no data')


def merged(name):
    """A package path as Ubuntu installs it (merged /usr), relative to the root."""
    path = PurePosixPath('/', name)
    if '..' in path.parts:
        raise ValueError('unsafe package path: ' + name)
    path = path.relative_to('/')
    return PurePosixPath('usr') / path if path.parts[:1] and path.parts[0] in ('lib', 'lib64', 'bin', 'sbin') else path


def unpack_deb(data, root):
    with deb_files(data) as package:
        for member in package:
            relative = merged(member.name)
            if relative.parts[:1] != ('usr',) or (relative.parts[1:2] == ('share',) and relative.name != 'copyright'):
                continue
            path = root / relative
            if member.isdir():
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            if member.issym():
                # Absolute links resolve inside this root, never in the user's system.
                target = member.linkname
                if target.startswith('/'):
                    target = os.path.relpath(merged(target), relative.parent)
                if not Path(os.path.normpath(root / relative.parent / target)).is_relative_to(root):
                    raise ValueError('unsafe package link: ' + member.name)
                path.unlink(missing_ok=True)
                path.symlink_to(target)
            elif member.islnk():
                shutil.copy2(root / merged(member.linkname), path)
            elif member.isfile():
                path.unlink(missing_ok=True)
                with path.open('wb') as out:
                    shutil.copyfileobj(package.extractfile(member), out, 1 << 20)
                path.chmod(0o755 if member.mode & 0o111 else 0o644)


def write_commands(folder, clang, triplet):
    """bin/: relocatable commands that run the private tools with their own libraries."""
    folder.joinpath('bin').mkdir()
    for name in COMMANDS:
        if name.startswith('clang'):
            mode = ' --driver-mode=g++' if name == 'clang++' else ''
            program = f'usr/lib/llvm-{clang}/bin/clang"{mode} --sysroot="$root/sysroot" -B"$root/bin"'
        else:
            program = f'usr/bin/{name if name == "make" else triplet + "-" + name}"'
        command = folder / 'bin' / name
        command.write_text('#!/bin/sh\nroot=${0%/*}/..\n'
                           f'LD_LIBRARY_PATH="$root/host/usr/lib/{triplet}" exec "$root/host/{program} "$@"\n',
                           encoding='ascii', newline='\n')
        command.chmod(0o755)


def logged(command, log, **options):
    with log.open('ab') as stream:
        result = subprocess.run([str(c) for c in command], stdout=stream, stderr=subprocess.STDOUT, **options)
    if result.returncode:
        print(log.read_text(encoding='utf-8', errors='replace')[-6000:], flush=True)
        raise ValueError(f'{Path(command[0]).name} stopped with code {result.returncode}')


def build_ffmpeg(source, folder, work, jobs):
    """libavcodec and libavutil with only the H.264 decoder, as replaceable shared libraries (LGPL)."""
    with tarfile.open(fileobj=io.BytesIO(source), mode='r:xz') as archive:
        archive.extractall(work, filter='data')
    tree = next(p for p in work.iterdir() if p.is_dir())
    tools, log = folder / 'bin', work / 'ffmpeg.log'
    # configure runs small programs from TMPDIR; the system's /tmp may forbid that.
    env = dict(os.environ, TMPDIR=str(work), PATH=str(tools) + os.pathsep + os.environ.get('PATH', os.defpath))
    # The unrecorded relative prefix keeps the folder relocatable; nothing reads FFmpeg's data directory.
    logged(['./configure', '--prefix=/ffmpeg', f'--cc={tools / "clang"}', f'--ar={tools / "ar"}', f'--ranlib={tools / "ranlib"}',
            f'--nm={tools / "nm"} -g', f'--strip={tools / "strip"}', '--disable-everything', '--enable-decoder=h264',
            '--disable-autodetect', '--disable-programs', '--disable-doc', '--disable-avdevice', '--disable-avformat',
            '--disable-avfilter', '--disable-swscale', '--disable-swresample', '--disable-network', '--disable-debug',
            '--disable-x86asm', '--enable-shared', '--disable-static'], log, cwd=tree, env=env)
    logged([tools / 'make', f'-j{jobs}'], log, cwd=tree, env=env)
    logged([tools / 'make', 'install-libs', 'install-headers', 'DESTDIR=' + str(work / 'out')], log, cwd=tree, env=env)
    shutil.copytree(work / 'out/ffmpeg', folder / 'ffmpeg', symlinks=True)
    shutil.copy(tree / 'COPYING.LGPLv2.1', folder / 'ffmpeg/COPYING.LGPLv2.1')


def check_compiler(folder, work):
    """The private compiler builds a C++ program that this computer runs."""
    source = work / 'check.cpp'
    source.write_text('#include <iostream>\n#include <thread>\nint main(){std::thread([]{std::cout<<"ready"<<std::endl;}).join();}\n')
    logged([folder / 'bin/clang++', '-std=c++20', source, '-o', work / 'check', '-pthread'], work / 'check.log')
    if subprocess.run([work / 'check'], capture_output=True, text=True, timeout=60).stdout.strip() != 'ready':
        raise ValueError('the private compiler does not produce programs this computer runs')


def record_files(folder):
    """What a later use verifies: every command, compiler library and FFmpeg library."""
    names = [p for part in ('bin', 'host/usr/bin', 'host/usr/lib', 'ffmpeg/lib') for p in (folder / part).rglob('*')
             if p.is_file() and not p.is_symlink() and (p.suffix != '.h')]
    return {p.relative_to(folder).as_posix(): sha(p.read_bytes()) for p in sorted(names)}


def installed(pin, folder):
    """Whether folder holds this exact pinned set, unaltered."""
    try:
        record = json.loads((folder / 'toolset.json').read_text(encoding='utf-8'))
        return record['pin'] == pin and all(sha((folder / n).read_bytes()) == h for n, h in record['files'].items())
    except (OSError, ValueError, KeyError, TypeError):
        return False


def ensure(pin, tools, step, jobs):
    """The verified private compiler folder, installed on first use."""
    target = tools / pin['folder']
    if installed(pin, target):
        return target
    try:
        import compression.zstd  # noqa: F401  Ubuntu packages use Zstandard; Python has it since 3.14
    except ImportError as error:
        raise ValueError('Installing the private compiler needs Python 3.14 or newer (the release package brings it), '
                         "or this system's own Clang: see Requirements in the README") from error
    tools.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix=pin['folder'] + '.', suffix='.partial', dir=tools))
    try:
        folder, work = staging / 'toolset', staging / 'work'
        work.mkdir()
        for name in ('host', 'sysroot'):
            (folder / name / 'usr').mkdir(parents=True)
            for link in ('lib', 'lib64'):
                (folder / name / link).symlink_to('usr/' + link)
        step('Downloading the compiler')
        packages = pin['packages']
        sources = [(pin['base_url'] + p['path'].replace('+', '%2B'), p['sha256']) for p in packages]
        sources.append((pin['ffmpeg']['url'], pin['ffmpeg']['sha256']))
        unique = list(dict(sources).items())
        with ThreadPoolExecutor(6) as pool:
            data = {}
            for index, (item, content) in enumerate(zip(unique, pool.map(lambda i: fetch(*i), unique)), 1):
                data[item[0]] = content
                print(f'[{index}/{len(unique)}] {urllib.parse.unquote(item[0].rsplit("/", 1)[1])}', flush=True)
        step('Unpacking the compiler')
        for package, (url, _) in zip(packages, sources):
            unpack_deb(data[url], folder / package['into'])
        triplet = next((folder / 'sysroot/usr/lib').glob('*-linux-gnu/crt1.o')).parent.name
        write_commands(folder, pin['clang'], triplet)
        check_compiler(folder, work)
        step('Compiling the H.264 decoder')
        build_ffmpeg(data[pin['ffmpeg']['url']], folder, work / 'ffmpeg', jobs)
        (folder / 'toolset.json').write_text(json.dumps(dict(pin=pin, files=record_files(folder))) + '\n', encoding='utf-8')
        if target.exists():
            shutil.rmtree(target)  # an incomplete or altered install of this pinned set
        os.replace(folder, target)
    except (OSError, ValueError, subprocess.SubprocessError, tarfile.TarError) as error:
        raise ValueError(f'Could not install the compiler: {error}') from error
    finally:
        shutil.rmtree(staging, ignore_errors=True)
    return target
