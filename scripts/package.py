"""Stage a release package from a Release build; never publishes anything.

The package holds the Qt launcher, the content importer (bin/psp-content), the CLI and the
project sources a preparation compiles on the user's computer: the runtime, the separate
LGPL ATRAC decoder source and the pinned, patched PSPRecomp core (only its verified sparse
cone, with a per-file SHA-256 record), with the pinned Python, CMake and Ninja. Windows also
gets the Microsoft C++ runtime, Linux and macOS SDL 3 for the session window. Compilers are not
included: "psp.py tools" installs them on the user's computer. Games, firmware, keys, saves,
captures, caches and AOT translations of games are never included.
"""
import argparse
import configparser
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import compute_version  # noqa: E402
from verify_package import achievement_files, EXECUTION_VALIDATED, LAUNCHER, verify  # noqa: E402

# Timestamp of every ZIP entry: before any build, in every time zone (see archive()).
ZIP_TIME = (2020, 1, 1, 0, 0, 0)
PLATFORMS = [f'{system}-{arch}' for system in ('windows', 'linux', 'macos') for arch in ('x64', 'arm64')]
SOURCES = ['CMakeLists.txt', 'deps.lock.json', 'release-tools.lock.json', 'LICENSE', 'README.md', 'README.pt-BR.md',
           'THIRD_PARTY_NOTICES.md', 'launcher/probe.py']
# Everything CMake configures in a preparation (tests are registered targets of the root project).
SOURCE_DIRS = ['src', 'scripts', 'docs', 'patches', 'third_party', 'licenses', 'tests']


def sha(path):
    with open(path, 'rb') as stream:
        digest = hashlib.sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
        return digest.hexdigest()


def text_sha(path):
    """deps.lock.json's source hashes: UTF-8 text with CRLF normalized to LF."""
    return hashlib.sha256(Path(path).read_bytes().replace(b'\r\n', b'\n')).hexdigest()


def git(*args, cwd=ROOT):
    return subprocess.check_output(['git', *args], cwd=cwd, text=True)


def copy(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, destination)


def cached(entry, cache):
    """A pinned archive from the cache, downloaded once and always SHA-256 verified."""
    cache.mkdir(parents=True, exist_ok=True)
    path = cache / entry.get('filename', entry['url'].rsplit('/', 1)[1])
    if not path.exists():
        pending = path.with_suffix(path.suffix + '.pending')
        with urllib.request.urlopen(entry['url'], timeout=120) as source, pending.open('wb') as output:
            shutil.copyfileobj(source, output, 1024 * 1024)
        if sha(pending) != entry['sha256']:
            pending.unlink()
            raise ValueError('download hash mismatch: ' + entry['url'])
        pending.replace(path)
    if sha(path) != entry['sha256']:
        raise ValueError('cached archive hash mismatch: ' + str(path))
    return path


def safe_member(name, prefix=''):
    relative = PurePosixPath(name)
    if relative.is_absolute() or '..' in relative.parts:
        raise ValueError('unsafe archive member: ' + name)
    return relative.relative_to(prefix) if prefix else relative


def export_psprecomp(output):
    """The checked-out sparse cone at the pinned revision with the locked patches applied.

    Title profiles and everything outside the cone stay out (skip-worktree entries)."""
    sdk = ROOT / 'external/psprecomp'
    dependency = json.loads((ROOT / 'deps.lock.json').read_text(encoding='utf-8'))['dependencies'][0]
    if git('rev-parse', 'HEAD', cwd=sdk).strip() != dependency['revision']:
        raise ValueError('PSPRecomp is not at the pinned revision; run scripts/bootstrap.ps1')
    for name, expected in dependency['source_sha256'].items():
        if text_sha(sdk / name) != expected:
            raise ValueError('PSPRecomp source differs from deps.lock.json: ' + name)
    files = {}
    for line in git('ls-files', '-t', '-z', cwd=sdk).split('\0'):
        if not line:
            continue
        tag, name = line[0], line[2:]
        if tag == 'S':
            continue
        if tag != 'H' or not (sdk / name).is_file() or (sdk / name).is_symlink():
            raise ValueError('unexpected PSPRecomp entry: ' + line)
        target = output / 'external/psprecomp' / safe_member(name)
        copy(sdk / name, target)
        files[name] = sha(target)
    if not set(dependency['source_sha256']) <= set(files) or any(n.startswith('profiles/') for n in files):
        raise ValueError('PSPRecomp export is not the verified cone')
    manifest = dict(revision=dependency['revision'], url=dependency['url'], license=dependency['license'],
                    patches=[p['path'] for p in dependency['patches']], files=dict(sorted(files.items())))
    (output / 'external/psprecomp-source.json').write_text(json.dumps(manifest, indent=1) + '\n', encoding='utf-8', newline='\n')
    return dependency['revision']


def project_sources(output):
    tracked = set(git('ls-files', '--cached', '--others', '--exclude-standard', '--', *SOURCES, *SOURCE_DIRS).splitlines())
    for name in sorted(tracked):
        if (ROOT / name).is_file() and '__pycache__' not in PurePosixPath(name).parts:  # bytecode the tests wrote
            copy(ROOT / name, output / name)


def stage_cmake(output, pin, cache, development=False):
    """Use the same Kitware binaries and modules for a checkout, CI and a package."""
    archive_path = cached(pin, cache)
    windows = archive_path.suffix == '.zip'
    suffix = '.exe' if windows else ''
    binaries = {'cmake' + suffix, 'cmcldeps.exe'}
    if development:
        binaries.add('ctest' + suffix)
    share = 'cmake-' + pin['version'].rpartition('.')[0]
    folder = output / 'tools/cmake'
    with (zipfile.ZipFile(archive_path) if windows else tarfile.open(archive_path)) as archive:
        for entry in archive.infolist() if windows else archive:
            if (windows and entry.is_dir()) or (not windows and not entry.isfile()):
                continue
            parts = safe_member(entry.filename if windows else entry.name).parts[1:]
            path = PurePosixPath(*(parts[2:] if parts[:2] == ('CMake.app', 'Contents') else parts))
            if ((path.parent.as_posix() == 'bin' and path.name in binaries) or
                    (path.parts[:2] == ('share', share) and path.parts[2:3] != ('Help',))):
                dest = folder / path
            elif (path.parts[:1] == ('doc',) and 'html' not in path.parts and
                  path.name.lower().startswith(('copying', 'copyright', 'license', 'notice'))):
                dest = output / 'licenses/CMake' / PurePosixPath(*path.parts[2:])
            else:
                continue
            dest.parent.mkdir(parents=True, exist_ok=True)
            with (archive.open(entry) if windows else archive.extractfile(entry)) as source, dest.open('wb') as target:
                shutil.copyfileobj(source, target)
            if not windows and entry.mode & 0o111:
                dest.chmod(0o755)
    if not (folder / 'bin' / ('cmake' + suffix)).is_file() or not (folder / 'share' / share / 'Modules/CMake.cmake').is_file():
        raise ValueError('incomplete CMake archive: ' + archive_path.name)


def windows_runtime(output, architecture, cache):
    """Pinned Python/CMake/Ninja under tools/, and the Microsoft C++ runtime next to the launcher."""
    pins = json.loads((ROOT / 'release-tools.lock.json').read_text(encoding='utf-8'))['windows-' + architecture]
    tools, licenses = output / 'tools', output / 'licenses'
    with zipfile.ZipFile(cached(pins['python'], cache)) as archive:
        for item in archive.infolist():
            safe_member(item.filename)
        archive.extractall(tools / 'python')
    if architecture == 'arm64':
        (tools / 'python/vcruntime140_1.dll').unlink(missing_ok=True)  # an x64 helper no ARM64 binary loads
    # The embeddable Python ignores the script's folder; let it import the CLI's modules.
    pth = next((tools / 'python').glob('python3*._pth'))
    pth.write_text(pth.read_text(encoding='utf-8').rstrip('\n') + '\n../../scripts\n', encoding='utf-8')
    copy(tools / 'python/LICENSE.txt', licenses / 'Python/LICENSE.txt')
    stage_cmake(output, pins['cmake'], cache)
    with zipfile.ZipFile(cached(pins['ninja'], cache)) as archive:
        (tools / 'ninja.exe').write_bytes(archive.read('ninja.exe'))
    vswhere = Path(os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)')) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    installs = subprocess.check_output([str(vswhere), '-products', '*', '-property', 'installationPath'], text=True).splitlines()
    # The newest runtime of any installed toolset; it serves binaries of every older one.
    crts = sorted((c for i in installs if i.strip() for c in (Path(i.strip()) / 'VC/Redist/MSVC').glob('*/' + architecture + '/Microsoft.VC*.CRT')
                   if re.fullmatch(r'[\d.]+', c.parents[1].name)), key=lambda c: tuple(map(int, c.parents[1].name.split('.'))))
    if not crts:
        raise ValueError('Microsoft C++ redistributable runtime not found')
    for dll in crts[-1].glob('*.dll'):
        if architecture != 'arm64' or dll.name != 'vcruntime140_1.dll':
            copy(dll, output / dll.name)
    redist = sorted(r for i in installs if i.strip() for r in Path(i.strip()).glob('Licenses/*/Redist.txt'))
    if redist:
        copy(redist[0], licenses / 'Microsoft/Redist.txt')
    return {name: pins[name]['version'] for name in ('python', 'cmake', 'ninja')}


# Unused parts of the portable Python: tests, the Tk toolkit, packaging tools and what only extensions compile with.
PYTHON_OMITTED = {'test', 'idlelib', 'tkinter', 'turtledemo', 'turtle.py', 'ensurepip', 'site-packages', '__pycache__'}


def posix_runtime(output, target, cache):
    """Pinned portable Python, CMake and Ninja under tools/ (Linux and macOS)."""
    pins = json.loads((ROOT / 'release-tools.lock.json').read_text(encoding='utf-8'))[target]
    tools, licenses = output / 'tools', output / 'licenses'

    def place(archive, member, path):
        path.parent.mkdir(parents=True, exist_ok=True)
        if member.issym():
            path.symlink_to(member.linkname)
        else:
            path.write_bytes(archive.extractfile(member).read())
            path.chmod(0o755 if member.mode & 0o111 else 0o644)
    major = 'python' + pins['python']['version'].rpartition('.')[0]
    with tarfile.open(cached(pins['python'], cache)) as archive:
        for member in archive:
            relative = safe_member(member.name, 'python')
            library = relative.parts[:2] == ('lib', major)
            if (member.isfile() or member.issym()) and (relative.as_posix() in ('bin/python3', 'bin/' + major) or library and not (
                    PYTHON_OMITTED & set(relative.parts[2:]) or relative.parts[2].startswith('config-') or '_tkinter' in relative.name)):
                place(archive, member, tools / 'python' / relative)
    copy(tools / 'python/lib' / major / 'LICENSE.txt', licenses / 'Python/LICENSE.txt')
    copy(cached(pins['python']['license_text'], cache), licenses / 'Python/incorporated-software.rst')
    # The modules the CLI, the updater and the tool installer import.
    subprocess.run([str(tools / 'python/bin/python3'), '-B', '-c', 'import compression.zstd, ctypes, hashlib, json, lzma, ssl, tarfile, urllib.request, zipfile'],
                   check=True)
    stage_cmake(output, pins['cmake'], cache)
    with zipfile.ZipFile(cached(pins['ninja'], cache)) as archive:
        (tools / 'ninja').write_bytes(archive.read('ninja'))
        (tools / 'ninja').chmod(0o755)
    return {name: pins[name]['version'] for name in ('python', 'cmake', 'ninja')}


def qt_licenses(output, cache, version):
    pins = json.loads((ROOT / 'release-tools.lock.json').read_text(encoding='utf-8'))['qt_sources']
    lines = [f'Qt {version} is used under the LGPL-3.0 (dynamically linked, replaceable).',
             'Complete corresponding sources (SHA-256 verified when this package was built):', '']
    for module, entry in pins.items():
        if not entry['url'].endswith(f'/{module}-everywhere-src-{version}.tar.xz'):
            raise ValueError('Qt source version differs from the kit: ' + module)
        attributions = []
        with tarfile.open(cached(entry, cache)) as archive:
            for member in archive:
                relative = PurePosixPath(*safe_member(member.name).parts[1:])
                if member.isfile() and len(relative.parts) == 2 and relative.parts[0] == 'LICENSES':
                    target = output / 'licenses/Qt' / module / relative.parts[1]
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(archive.extractfile(member).read())
                elif member.isfile() and relative.name == 'qt_attribution.json':
                    # Copyright lines of the third-party code inside Qt, which its licenses require.
                    attributions.append(f'== {relative} ==\n' + archive.extractfile(member).read().decode('utf-8'))
        (output / 'licenses/Qt' / module).mkdir(parents=True, exist_ok=True)
        (output / 'licenses/Qt' / module / 'ATTRIBUTIONS.txt').write_text(
            '\n'.join(sorted(attributions)), encoding='utf-8', newline='\n')
        lines.append(f"{entry['url']}\n  sha256 {entry['sha256']}")
    (output / 'licenses/Qt/SOURCES.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
    # Ninja ships without its license text; the Apache-2.0 text is identical in Qt's set.
    copy(output / 'licenses/Qt/qtbase/Apache-2.0.txt', output / 'licenses/Ninja/LICENSE.txt')


def find_built(build, name):
    """A target of the build tree, for single- (Ninja) and multi-configuration generators."""
    for candidate in (build / name, build / 'Release' / name, build / 'launcher' / name, build / 'launcher/Release' / name):
        if candidate.exists():
            return candidate
    raise ValueError('build product not found: ' + name)


def deploy_qt(build, output, cache_values, target):
    version = json.loads((ROOT / 'scripts/qt.lock.json').read_bytes())['version']
    qt_dir = Path(cache_values['Qt6_DIR'])
    if not any(f'set(PACKAGE_VERSION "{version}")' in p.read_text(encoding='utf-8')
               for p in qt_dir.glob('Qt6ConfigVersion*.cmake')):
        raise ValueError('Qt kit differs from the lock: ' + str(qt_dir))
    qt = qt_dir.parents[2]
    exe = '.exe' if target.startswith('windows-') else ''
    copy(find_built(build, 'psp-content' + exe), output / 'bin' / ('psp-content' + exe))
    if target.startswith('windows-'):
        copy(find_built(build, LAUNCHER + '.exe'), output / (LAUNCHER + '.exe'))
        host = Path(cache_values.get('QT_HOST_PATH') or qt)
        arguments = []
        with tempfile.TemporaryDirectory() as directory:
            if cache_values.get('QT_HOST_PATH'):
                # Cross-compiled Qt (ARM64): ask the x64 host tool about the target prefix.
                conf = configparser.ConfigParser()
                conf.optionxform = str
                conf.read(qt / 'bin/target_qt.conf')
                if not conf.has_section('Paths'):
                    conf.add_section('Paths')
                conf['Paths']['Prefix'] = qt.as_posix()
                conf['Paths']['HostPrefix'] = host.as_posix()
                with (Path(directory) / 'target_qt.conf').open('w', encoding='utf-8') as stream:
                    conf.write(stream, space_around_delimiters=False)
                wrapper = Path(directory) / 'qtpaths.cmd'
                wrapper.write_text(f'@echo off\n"{host / "bin/qtpaths.exe"}" -qtconf "{Path(directory) / "target_qt.conf"}" %*\n')
                arguments = ['--qtpaths', str(wrapper)]
            subprocess.run([str(host / 'bin/windeployqt.exe'), *arguments, '--release', '--no-translations',
                            '--no-system-d3d-compiler', '--no-system-dxc-compiler', '--no-opengl-sw', '--no-compiler-runtime',
                            '--include-plugins', 'qoffscreen', '--qmldir', str(ROOT / 'launcher/qml'),
                            '--dir', str(output), str(output / (LAUNCHER + '.exe'))], check=True, stdout=subprocess.DEVNULL)
    elif target.startswith('macos-'):
        app = output / (LAUNCHER + '.app')
        shutil.copytree(find_built(build, LAUNCHER + '.app'), app, symlinks=True)
        subprocess.run([str(qt / 'bin/macdeployqt'), str(app), '-qmldir=' + str(ROOT / 'launcher/qml'), '-codesign=-'], check=True)
        offscreen = qt / 'plugins/platforms/libqoffscreen.dylib'
        if offscreen.is_file():
            copy(offscreen, app / 'Contents/PlugIns/platforms/libqoffscreen.dylib')
            subprocess.run(['codesign', '--force', '--deep', '--sign', '-', str(app)], check=True)
    else:
        deploy_qt_linux(find_built(build, LAUNCHER), output, qt)
    return version


# X11 helpers and WebP (the launcher's own artwork; Qt for ARM64 uses the system's), which a desktop may lack.
BUNDLED_LIBRARIES = r'libxcb-(cursor|icccm|image|keysyms|render-util|util|xkb)\.so\.\d+|libxkbcommon(-x11)?\.so\.\d+|lib(webp(demux|mux)?|sharpyuv)\.so\.\d+'


def deploy_qt_linux(binary, output, qt):
    """Bundle the Qt libraries, plugins and QML modules the launcher loads, beside it."""
    # The modules the launcher's QML imports, without nested duplicates.
    scan = json.loads(subprocess.check_output([str(qt / 'libexec/qmlimportscanner'), '-rootPath', str(ROOT / 'launcher/qml'),
                                               '-importPath', str(qt / 'qml')], text=True))
    modules = sorted({Path(entry['path']).resolve() for entry in scan
                      if entry.get('path') and Path(entry['path']).resolve().is_relative_to((qt / 'qml').resolve())})
    modules = [m for m in modules if not any(m != other and m.is_relative_to(other) for other in modules)]
    plugins = [d for d in (qt / 'plugins').iterdir() if d.name in
               {'platforms', 'xcbglintegrations', 'imageformats', 'iconengines', 'platforminputcontexts', 'platformthemes', 'tls'}]
    sources = [binary]
    for module in modules:
        shutil.copytree(module, output / 'qml' / module.relative_to((qt / 'qml').resolve()), symlinks=True)
        sources += list(module.rglob('*.so'))
    for folder in plugins:
        for library in folder.glob('*.so'):
            # Only the X11 and offscreen platforms: the others need a display stack Qt does not ship.
            # The launcher shows no TIFF image, whose plugin needs more system libraries.
            if library.name != 'libqtiff.so' and (folder.name != 'platforms' or library.name in {'libqxcb.so', 'libqoffscreen.so'}):
                copy(library, output / 'plugins' / folder.name / library.name)
                sources.append(library)
    # Every Qt library (and Qt's ICU) these binaries resolve, and those of BUNDLED_LIBRARIES;
    # the other system libraries stay with the system.
    qt_lib = (qt / 'lib').resolve()
    for source in sources:
        for name, resolved in re.findall(r'^\s*(\S+) => (/\S+|not found)', subprocess.check_output(['ldd', str(source)], text=True), re.M):
            helper = re.fullmatch(BUNDLED_LIBRARIES, name)
            if resolved == 'not found':
                if helper:
                    raise ValueError('install the library to package: ' + name)
                continue
            if (output / 'lib' / name).exists():
                continue
            if Path(resolved).resolve().is_relative_to(qt_lib):
                copy(Path(resolved).resolve(), output / 'lib' / name)
            elif helper:
                copy(Path(resolved).resolve(), output / 'lib' / name)
                subprocess.run(['patchelf', '--set-rpath', '$ORIGIN', str(output / 'lib' / name)], check=True)
                owner = subprocess.check_output(['dpkg', '-S', '*/' + Path(resolved).resolve().name], text=True).split(':')[0]
                copy(Path('/usr/share/doc') / owner / 'copyright', output / 'licenses' / owner / 'copyright')
    if not (output / 'lib/libxcb-cursor.so.0').is_file():
        raise ValueError('the X11 platform library was not packaged')
    copy(binary, output / 'psp-native')
    subprocess.run(['patchelf', '--set-rpath', '$ORIGIN/lib', str(output / 'psp-native')], check=True)
    (output / 'qt.conf').write_text('[Paths]\nPrefix=.\nLibraries=lib\nPlugins=plugins\nQmlImports=qml\n', encoding='utf-8')


def bundle_sdl3(prefix, output):
    """SDL 3 headers, shared library and CMake package, for preparing and running sessions."""
    target = output / 'sdl3'
    shutil.copytree(prefix / 'include/SDL3', target / 'include/SDL3')
    shutil.copytree(prefix / 'lib/cmake/SDL3', target / 'lib/cmake/SDL3')
    for library in (prefix / 'lib').glob('libSDL3*'):
        if library.is_symlink():
            (target / 'lib' / library.name).symlink_to(os.readlink(library))
        elif library.suffix != '.a':
            copy(library, target / 'lib' / library.name)
    license_file = next(prefix.glob('share/licenses/SDL3/LICENSE.txt'), None)
    if license_file is None:
        raise ValueError('SDL 3 license text not found in ' + str(prefix))
    copy(license_file, output / 'licenses/SDL3/LICENSE.txt')


def archive(output, destination):
    destination = destination.resolve()
    checksum = destination.with_name(destination.name + '.sha256')
    if destination.exists() or checksum.exists():
        raise ValueError('archive already exists; keep the previous candidate')
    top = destination.name.removesuffix('.zip').removesuffix('.tar.gz')
    pending = destination.with_name(destination.name + '.pending')
    try:
        if destination.name.endswith('.tar.gz'):
            with tarfile.open(pending, 'w:gz') as files:
                files.add(output, arcname=top)
        else:
            with zipfile.ZipFile(pending, 'x', zipfile.ZIP_DEFLATED, compresslevel=6) as files:
                for path in sorted(output.rglob('*')):
                    if path.is_symlink():
                        item = zipfile.ZipInfo(top + '/' + path.relative_to(output).as_posix())
                        item.create_system = 3
                        item.external_attr = (0o120777) << 16
                        files.writestr(item, os.readlink(path))
                    elif path.is_file():
                        # ZIP stores local time without a zone. The build time would lie in the future of a
                        # user west of UTC, where CMake and Ninja regenerate forever; a fixed past time cannot.
                        item = zipfile.ZipInfo.from_file(path, top + '/' + path.relative_to(output).as_posix())
                        item.date_time = ZIP_TIME
                        item.compress_type = zipfile.ZIP_DEFLATED
                        with path.open('rb') as stream, files.open(item, 'w') as entry:
                            shutil.copyfileobj(stream, entry, 1024 * 1024)
            with zipfile.ZipFile(pending) as files:
                if files.testzip() is not None:
                    raise ValueError('ZIP verification failed')
        pending.replace(destination)
        checksum.write_text(sha(destination) + '  ' + destination.name + '\n', encoding='ascii', newline='\n')
    finally:
        pending.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True, help='Release build with the launcher')
    parser.add_argument('--output', type=Path, required=True, help='new package directory')
    parser.add_argument('--platform', choices=PLATFORMS)
    parser.add_argument('--archive', type=Path, help='also write this .zip/.tar.gz and its .sha256')
    parser.add_argument('--require-clean', action='store_true', help='refuse modified or untracked project sources, as a release does')
    parser.add_argument('--cache', type=Path, default=ROOT / '.local/release-cache', help='pinned download cache')
    parser.add_argument('--sdl3', type=Path, help='installed SDL 3 prefix (Linux and macOS sessions)')
    args = parser.parse_args()
    host = {'Windows': 'windows', 'Linux': 'linux', 'Darwin': 'macos'}[platform.system()]
    target = args.platform or host + '-' + ('arm64' if platform.machine().lower() in {'arm64', 'aarch64'} else 'x64')
    if not target.startswith(host + '-'):
        parser.error('packages are built on their own operating system')
    build, output = args.build.resolve(), args.output.resolve()
    values = dict(re.findall(r'^([A-Za-z_0-9]+):[^=]*=(.*)$', (build / 'CMakeCache.txt').read_text(encoding='utf-8'), re.M))
    if 'Qt6_DIR' not in values and (build / 'launcher/CMakeCache.txt').is_file():
        launcher = dict(re.findall(r'^([A-Za-z_0-9]+):[^=]*=(.*)$',
                                   (build / 'launcher/CMakeCache.txt').read_text(encoding='utf-8'), re.M))
        if launcher.get('NativeAchievements_DIR') != values.get('NativeAchievements_DIR'):
            parser.error('launcher and runtime must use the same achievements SDK')
        values.update({k: v for k, v in launcher.items() if k in ('Qt6_DIR', 'QT_HOST_PATH')})
    if values.get('CMAKE_BUILD_TYPE', 'Release') != 'Release' or 'Qt6_DIR' not in values:
        parser.error('a Release build with the launcher (Qt 6) is required')
    hook = Path(values.get('CMAKE_PROJECT_psp_native_INCLUDE', ''))
    if not values.get('NativeAchievements_DIR') or hook.resolve() != (ROOT / 'scripts/achievements.cmake').resolve():
        parser.error('configure both the launcher and runtime with the NativeAchievements SDK')
    if host != 'windows' and not args.sdl3:
        parser.error('Linux and macOS packages need --sdl3')
    if output.is_relative_to(ROOT) and not output.is_relative_to(ROOT / '.local'):
        parser.error('stage the package outside the source tree (or under .local)')
    changes = git('status', '--porcelain', '--', *SOURCES, *SOURCE_DIRS).strip()
    if args.require_clean and changes:
        parser.error('modified project sources:\n' + changes)
    version = compute_version.current()
    output.mkdir(parents=True, exist_ok=False)
    project_sources(output)
    (output / 'VERSION').write_text(version + '\n', encoding='utf-8', newline='\n')
    revision = export_psprecomp(output)
    qt_version = deploy_qt(build, output, values, target)
    tools = windows_runtime(output, target.split('-')[1], args.cache) if host == 'windows' else posix_runtime(output, target, args.cache)
    sdk = Path(values['NativeAchievements_DIR'])
    for name in achievement_files(target):
        copy(sdk / name, output / 'tools/achievements' / name)
    if host != 'windows':
        bundle_sdl3(args.sdl3.resolve(), output)
    qt_licenses(output, args.cache, qt_version)
    files = {p.relative_to(output).as_posix(): sha(p) for p in sorted(output.rglob('*')) if p.is_file() and not p.is_symlink()}
    manifest = dict(format=1, name='psp-native', version=version, platform=target,
                    source_commit=git('rev-parse', 'HEAD').strip(),
                    source_dirty=bool(changes),
                    psprecomp_revision=revision, qt_version=qt_version, bundled_tools=tools,
                    interactive_host=True, execution_validated=target in EXECUTION_VALIDATED,
                    files=files,
                    links={p.relative_to(output).as_posix(): os.readlink(p) for p in sorted(output.rglob('*')) if p.is_symlink()})
    (output / 'package-manifest.json').write_text(json.dumps(manifest, indent=1) + '\n', encoding='utf-8', newline='\n')
    verify(output)
    if args.archive:
        archive(output, args.archive)
    print(json.dumps(dict(package=str(output), version=version, platform=target, files=len(files),
                          bytes=sum(p.stat().st_size for p in output.rglob('*') if p.is_file()))))


if __name__ == '__main__':
    main()
