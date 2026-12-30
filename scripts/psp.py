"""psp-native CLI: read-only import, offline Allegrex/VFPU AOT preparation with verified
reuse, and supervised native sessions. One step per output line (the launcher shows them).

Originals are only read. Preparation runs the pinned PSPRecomp tools and the native
compiler offline; a session never compiles or interprets code. Content-supplied files
are never executed or used as build scripts.
"""
import argparse
import contextlib
import errno
import functools
import hashlib
import json
import os
import platform
from pathlib import Path, PurePosixPath
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import uuid

from compute_version import current as current_version  # VERSION in packages and CI, else computed -dev

ROOT = Path(__file__).resolve().parents[1]
VERSION = current_version()


def user_data():
    """Where a release package keeps user data: the launcher's folder (Qt GenericDataLocation)."""
    if os.name == 'nt':
        return Path(os.environ.get('LOCALAPPDATA') or Path.home() / 'AppData/Local') / 'psp-native'
    if sys.platform == 'darwin':
        return Path.home() / 'Library/Application Support/psp-native'
    return Path(os.environ.get('XDG_DATA_HOME') or Path.home() / '.local/share') / 'psp-native'


# A release package keeps user data outside its own folder, so replacing the package keeps the
# catalog, preparations, Memory Stick and build cache; PSP_NATIVE_DATA_DIR overrides.
DATA = os.environ.get('PSP_NATIVE_DATA_DIR')
LOCAL = (Path(DATA).resolve() if DATA else user_data() if (ROOT / 'package-manifest.json').is_file()
         else ROOT / '.local')
BUILD = LOCAL / 'build'
EXE = '.exe' if os.name == 'nt' else ''
HOST = ('windows' if os.name == 'nt' else 'macos' if sys.platform == 'darwin' else 'linux') + (
    '-arm64' if platform.machine().lower() in ('arm64', 'aarch64') else '-x64')
SHARED = {'windows': '{}.dll', 'macos': 'lib{}.dylib', 'linux': 'lib{}.so'}[HOST.split('-')[0]]
PREPARED_LIBRARY = 'psp_prepared_module.lib' if os.name == 'nt' else 'libpsp_prepared_module.a'
MODULE_LIMIT = 64 * 1024 * 1024
SFO_LIMIT = 64 * 1024
ICON_LIMIT = 1024 * 1024
DEFAULT_LOAD_BASE = 0x08804000
# Floating-point model of prepared modules (CMakeLists.txt); libraries built under another are never reused.
FP_MODEL = 'strict'
# The hardware profiles of docs/architecture.md and the generation suffix of each one's firmware variants.
MODELS = {'psp-1000': '01g', 'psp-2000': '02g', 'psp-3000': '03g', 'psp-go': '05g', 'psp-street': '11g'}
UMD_EXECUTABLE = 'PSP_GAME/SYSDIR/EBOOT.BIN'
DIRECT_EXECUTABLE = 'PSP_GAME/SYSDIR/BOOT.BIN'
# Separate GPLv3 CLI, never linked or redistributed: the first preparation that needs it installs the
# official Windows asset of John-K/pspdecrypt 1.0 (source e1c1dd6adccc84e0b95c0036d5343237fb06d7d5)
# from its own release into the user's tools folder, and only this executable is ever accepted.
DECRYPT_TOOL_SHA256 = '6eea3ad4003718e36fb8655f74f30101553d97fe95f01ebe09c1d4f66741e756'
DECRYPT_TOOL_URL = 'https://github.com/John-K/pspdecrypt/releases/download/1.0/pspdecrypt-1.0-windows.zip'
# No pinned executable exists for the other hosts: there the same source is compiled on the user's computer
# (release-tools.lock.json, pspdecrypt_source).
DECRYPT_TOOL_LIMIT = 16 * 1024 * 1024
ACCESS_WAIT = 15  # seconds
CLOSED_NORMALLY = ('Host requested session close', 'Original software requested ExitGame', 'All PSP threads exited')


def sha_file(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def sha_text(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(',', ':')).encode()).hexdigest()


def step(text):
    print('Stage:', text, flush=True)


@contextlib.contextmanager
def session_stop():
    """On Linux and macOS a stop reaches the whole process group: the session saves and ends, this process waits for it."""
    if os.name == 'nt':
        yield
        return
    previous = signal.signal(signal.SIGTERM, lambda *_: None)
    try:
        yield
    finally:
        signal.signal(signal.SIGTERM, previous)


def patiently(operation, *arguments, **options):
    """On Windows an antivirus that is examining a new file or folder denies access to it for a moment.
    A deleted file that it still holds also keeps its folder from being empty."""
    deadline = time.monotonic() + ACCESS_WAIT
    while True:
        try:
            return operation(*arguments, **options)
        except OSError as error:
            held = isinstance(error, PermissionError) or error.errno == errno.ENOTEMPTY
            if not held or os.name != 'nt' or time.monotonic() >= deadline:
                raise
            time.sleep(0.05)


def replace(source, target):
    patiently(os.replace, source, target)


def remove_tree(path):
    # An interrupted attempt may have removed part of the folder, or all of it.
    patiently(lambda: os.path.lexists(path) and shutil.rmtree(path))


@contextlib.contextmanager
def temporary_folder(**options):
    """A leftover temporary folder is harmless; it must not undo the work done in it."""
    folder = tempfile.mkdtemp(**options)
    try:
        yield folder
    finally:
        with contextlib.suppress(OSError):
            remove_tree(folder)


def execute(command, **options):
    """subprocess.run, once Windows lets a program that was just built or installed start."""
    return patiently(subprocess.run, command, **options)


def run(args, **kw):
    print('+', subprocess.list2cmdline([str(a) for a in args]), flush=True)
    return execute([str(a) for a in args], check=True, **kw)


def write_json(path, value):
    pending = path.with_name(path.name + '.pending')
    pending.write_text(json.dumps(value, indent=2) + '\n', encoding='utf-8', newline='\n')
    replace(pending, path)


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))  # receipts of scripts/prepare.ps1 carry a BOM


# ------------------------------------------------------------------ identification

def inspector():
    """psp-content: the C++ importer (src/content.cpp). Packages ship it; checkouts build it."""
    chosen = os.environ.get('PSP_NATIVE_CONTENT_TOOL')  # tests: the build tree's own binary
    for candidate in ([Path(chosen)] if chosen else []) + [ROOT / 'bin' / ('psp-content' + EXE), ROOT / 'build/Release/psp-content.exe',
                      ROOT / 'build' / ('psp-content' + EXE), BUILD / ('psp-content' + EXE)]:
        if candidate.is_file():
            return candidate
    raise ValueError('psp-content was not found; build the project first (see the README)')


def inspect(path):
    result = execute([str(inspector()), 'inspect', str(path)], capture_output=True, timeout=300)
    if result.returncode or len(result.stdout) > 64 * 1024 * 1024:
        raise ValueError(result.stderr.decode('utf-8', 'replace').strip().removeprefix('psp-content: ') or 'Content inspection failed')
    return json.loads(result.stdout)


def read_range(path, entry, limit):
    if entry['size'] > limit:
        raise ValueError(entry['path'] + ' is larger than expected')
    with open(path, 'rb') as stream:
        stream.seek(entry['offset'])
        data = stream.read(entry['size'])
    if len(data) != entry['size']:
        raise ValueError('Truncated entry: ' + entry['path'])
    return data


def parse_sfo(data):
    """PARAM.SFO key/value table (UTF-8 strings and 32-bit integers); bounds-checked."""
    if len(data) < 20 or data[:4] != b'\0PSF':
        raise ValueError('Invalid PARAM.SFO')
    keys, values, count = int.from_bytes(data[8:12], 'little'), int.from_bytes(data[12:16], 'little'), int.from_bytes(data[16:20], 'little')
    if count > 256 or 20 + count * 16 > len(data) or keys > len(data) or values > len(data):
        raise ValueError('Invalid PARAM.SFO table')
    result = {}
    for i in range(count):
        at = 20 + i * 16
        key_offset, fmt = int.from_bytes(data[at:at + 2], 'little'), int.from_bytes(data[at + 2:at + 4], 'little')
        length, data_offset = int.from_bytes(data[at + 4:at + 8], 'little'), int.from_bytes(data[at + 12:at + 16], 'little')
        start, end = values + data_offset, values + data_offset + length
        name_end = data.find(b'\0', keys + key_offset)
        if end > len(data) or name_end < 0:
            raise ValueError('Invalid PARAM.SFO entry')
        name = data[keys + key_offset:name_end].decode('ascii', 'replace')
        if fmt == 0x0404 and length == 4:
            result[name] = int.from_bytes(data[start:end], 'little')
        elif fmt in (0x0004, 0x0204):
            result[name] = data[start:end].split(b'\0', 1)[0].decode('utf-8', 'replace')
    return result


def registered_decryption_tool():
    """The user's explicit registration, shared by the launcher and the CLI (A7, like A14's reader)."""
    # Never discover executables in the library, firmware, saves or PSP_NATIVE_DATA_DIR.
    tools = user_data() / 'tools'
    registration = tools / 'pspdecrypt.json'
    try:
        if (not tools.is_absolute() or not registration.is_file() or registration.stat().st_size > 4096
                or registration.resolve() != registration):
            return None
        config = read_json(registration)
        if not isinstance(config, dict):
            return None
        folder, pin = config.get('folder'), config.get('sha256')
        if not isinstance(folder, str) or not re.fullmatch(r'pspdecrypt-[a-zA-Z0-9_.-]{1,64}', folder):
            return None
        tool = tools / folder / ('pspdecrypt' + EXE)
        # Elsewhere the pin is the executable this CLI built from the pinned source.
        accepted = (pin == DECRYPT_TOOL_SHA256 if os.name == 'nt' else
                    config.get('source_sha256') == decryption_source()['tree_sha256'])
        if not accepted or not tool.is_file() or tool.resolve() != tool or sha_file(tool) != pin:
            return None
    except (OSError, ValueError, RuntimeError):
        return None
    return tool


def decryption_tool():
    # An explicit override owns the choice, including a wrong path.
    chosen = os.environ.get('PSP_NATIVE_DECRYPT_TOOL')
    if not chosen:
        return registered_decryption_tool()
    tool = Path(chosen)
    if not tool.is_absolute() or not tool.is_file() or sha_file(tool) != DECRYPT_TOOL_SHA256:
        raise ValueError('PSP_NATIVE_DECRYPT_TOOL must name the verified pspdecrypt 1.0 Windows executable')
    return tool


def decryption_source():
    return json.loads((ROOT / 'release-tools.lock.json').read_text(encoding='utf-8'))['pspdecrypt_source']


def build_decryption_tool(archive=None):
    """Compile the pinned pspdecrypt 1.0 source with the user's compiler and register the result (Linux and macOS)."""
    import io
    import tarfile
    import urllib.request
    pin = decryption_source()
    private = linux_toolset()
    compilers = shutil.which('clang'), shutil.which('clang++')
    if not all(compilers) or sys.platform == 'darwin' and not apple_tools():
        raise ValueError('Installing pspdecrypt 1.0 needs Clang; run "psp.py tools"')
    include, link = [], ['-lz', '-lcrypto']
    if sys.platform == 'darwin':
        # zlib comes with Apple's SDK; the few OpenSSL calls are provided over CommonCrypto.
        include, link = ['-I' + str(ROOT / 'scripts/openssl_shim')], ['-lz']
    elif private:
        link = ['-l:libz.a', '-l:libcrypto.a']  # the program must not need this set's libraries at run time
    tools = user_data() / 'tools'
    target = tools / 'pspdecrypt-1.0'
    tools.mkdir(parents=True, exist_ok=True)
    try:
        if archive is None:
            step('Downloading the pspdecrypt 1.0 source')
            with urllib.request.urlopen(pin['url'], timeout=60) as response:
                data = response.read(DECRYPT_TOOL_LIMIT + 1)
        else:
            data = Path(archive).read_bytes()
        if len(data) > DECRYPT_TOOL_LIMIT:
            raise ValueError('the archive is larger than expected')
        sources = {}
        with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as package:
            for member in package:
                name = PurePosixPath(*PurePosixPath(member.name).parts[1:])
                if member.isfile() and '..' not in name.parts and (name.suffix in ('.c', '.cpp', '.h') or str(name) == 'LICENSE.TXT'):
                    if member.size > DECRYPT_TOOL_LIMIT:
                        raise ValueError('a source file is larger than expected')
                    sources[str(name)] = package.extractfile(member).read()
        # The source files are the pin; the archive around them is only transport.
        listing = ''.join(f'{hashlib.sha256(sources[name]).hexdigest()}  {name}\n' for name in sorted(sources))
        if hashlib.sha256(listing.encode()).hexdigest() != pin['tree_sha256']:
            raise ValueError('source SHA-256 mismatch')
        step('Compiling pspdecrypt 1.0')
        with temporary_folder(prefix='pspdecrypt.', suffix='.partial', dir=tools) as temporary:
            work = Path(temporary)
            for name, content in sources.items():
                (work / name).parent.mkdir(parents=True, exist_ok=True)
                (work / name).write_bytes(content)
            objects = []
            for name in sorted(n for n in sources if n.endswith(('.c', '.cpp'))):
                objects.append(name + '.o')
                # The original targets have a signed char; ARM Linux does not.
                compile_quietly([compilers[name.endswith('.cpp')], '-O3', '-fsigned-char', '-w', *include, '-c', name, '-o', name + '.o'], work)
            compile_quietly([compilers[1], '-o', 'pspdecrypt', *objects, *link], work)
            digest = sha_file(work / 'pspdecrypt')
            target.mkdir(exist_ok=True)
            (target / 'LICENSE.TXT').write_bytes(sources['LICENSE.TXT'])
            replace(work / 'pspdecrypt', target / 'pspdecrypt')
        write_json(tools / 'pspdecrypt.json', dict(folder=target.name, sha256=digest, source_sha256=pin['tree_sha256']))
    except (OSError, ValueError, tarfile.TarError) as error:
        raise ValueError(f'Could not install pspdecrypt 1.0: {error}') from error
    tool = decryption_tool()
    if tool is None:
        raise ValueError('The installed pspdecrypt 1.0 does not verify')
    return tool


def compile_quietly(command, work):
    result = execute(command, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if result.returncode:
        print(result.stdout, flush=True)
        raise ValueError('its compilation stopped')


def install_decryption_tool(archive=None):
    """Install the pinned executable from its author's release (or a given copy of that archive) and register it."""
    import io
    import urllib.request
    import zipfile
    if os.name != 'nt':
        return build_decryption_tool(archive)
    tools = user_data() / 'tools'
    target = tools / 'pspdecrypt-1.0'
    tools.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix='pspdecrypt.', suffix='.partial', dir=tools))
    try:
        if archive is None:
            step('Downloading pspdecrypt 1.0')
            with urllib.request.urlopen(DECRYPT_TOOL_URL, timeout=60) as response:
                data = response.read(DECRYPT_TOOL_LIMIT + 1)
        else:
            data = Path(archive).read_bytes()
        if len(data) > DECRYPT_TOOL_LIMIT:
            raise ValueError('the archive is larger than expected')
        with zipfile.ZipFile(io.BytesIO(data)) as package:
            members = [m for m in package.infolist() if PurePosixPath(m.filename).name == 'pspdecrypt.exe']
            if len(members) != 1 or members[0].file_size > DECRYPT_TOOL_LIMIT:
                raise ValueError('the archive does not hold one pspdecrypt.exe')
            (staging / 'pspdecrypt.exe').write_bytes(package.read(members[0]))
        # The executable is the pin; the archive around it is only transport.
        if sha_file(staging / 'pspdecrypt.exe') != DECRYPT_TOOL_SHA256:
            raise ValueError('SHA-256 mismatch')
        target.mkdir(exist_ok=True)
        replace(staging / 'pspdecrypt.exe', target / 'pspdecrypt.exe')
        write_json(tools / 'pspdecrypt.json', dict(folder=target.name, sha256=DECRYPT_TOOL_SHA256))
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        raise ValueError(f'Could not install pspdecrypt 1.0: {error}. Connect to the internet and try again') from error
    finally:
        shutil.rmtree(staging, ignore_errors=True)
    tool = decryption_tool()
    if tool is None:
        raise ValueError('The installed pspdecrypt 1.0 does not verify')
    return tool


def require_decryption_tool():
    return decryption_tool() or install_decryption_tool()


def unpack_psp(source, output):
    """One bounded boot module through the external offline tool."""
    tool = require_decryption_tool()
    if not 0x150 <= source.stat().st_size <= MODULE_LIMIT:
        raise ValueError('Invalid PSP container size')
    with source.open('rb') as stream:
        header = stream.read(0x150)
    elf_size = int.from_bytes(header[0x28:0x2c], 'little')
    if (header[:4] != b'~PSP' or int.from_bytes(header[0x2c:0x30], 'little') != source.stat().st_size
            or not 52 <= elf_size <= MODULE_LIMIT):
        raise ValueError('Invalid PSP container header')
    source_sha, tool_sha = sha_file(source), sha_file(tool)
    # Relative ASCII arguments also work when the user's data directory contains Unicode.
    with temporary_folder(prefix='unpack-', dir=output.parent) as temporary:
        work = Path(temporary)
        shutil.copyfile(source, work / 'module.psp')
        result = execute([str(tool), '-o', 'module.elf', 'module.psp'], cwd=work,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        candidate = work / 'module.elf'
        if result.returncode or not candidate.is_file() or candidate.stat().st_size != elf_size:
            raise ValueError('PSP container preparation failed or produced an unexpected module size')
        with candidate.open('rb') as stream:
            elf = stream.read(52)
        if (elf[:7] != b'\x7fELF\x01\x01\x01' or elf[18:20] != b'\x08\x00'
                or int.from_bytes(elf[16:18], 'little') not in (2, 0xffa0)):
            raise ValueError('PSP container preparation did not produce a MIPS ELF32 module')
        if sha_file(source) != source_sha or sha_file(tool) != tool_sha:
            raise ValueError('PSP preparation inputs changed; no module published')
        if output.exists():
            raise ValueError('PSP preparation destination already exists')
        replace(candidate, output)
    return dict(source_sha256=source_sha, tool='John-K/pspdecrypt 1.0', tool_sha256=tool_sha,
                tag=header[0xd0:0xd4][::-1].hex(), artifact_sha256=sha_file(output))


def identify(path):
    """Read-only identity of one ISO/PBP/ELF/PRX: hashes, PARAM.SFO and the boot module."""
    path = Path(path).resolve(strict=True)
    if not path.is_file():
        raise ValueError('Import expects one ISO, PBP, ELF or PRX file')
    inventory = inspect(path)
    entries = inventory['entries']
    by_path = {e['path']: e for e in entries}
    sfo_entry = by_path.get('PSP_GAME/PARAM.SFO') or by_path.get('PARAM.SFO')
    sfo = parse_sfo(read_range(path, sfo_entry, SFO_LIMIT)) if sfo_entry else {}
    icon = by_path.get('PSP_GAME/ICON0.PNG') or by_path.get('ICON0.PNG')
    record = dict(path=str(path), size=path.stat().st_size, sha256=sha_file(path), container=inventory['container'],
                  entry_count=len(entries), sfo=sfo, module=None, kind='game', status='ready', reason=None,
                  icon=dict(offset=icon['offset'], size=icon['size']) if icon and icon['size'] <= ICON_LIMIT else None)
    if record['container'] == 'pbp' and 'DATA.PSAR' in by_path:
        # A system update package. The 6.61 one for disc models (BOOTABLE 1) and the PSP Go's (2) install the
        # flash0 their models boot; every other release is only identified.
        record['kind'] = 'firmware'
        if sfo.get('UPDATER_VER') != VSH_RELEASE:
            record.update(status='unsupported', reason='firmware-not-bootable')
        return record
    # The container determines which entry can start. In particular, a plain
    # BOOT.BIN cannot make a disc ready when VSH requests EBOOT.BIN.
    name = {'iso9660': UMD_EXECUTABLE, 'pbp': 'DATA.PSP'}.get(record['container'], 'module')
    entry = by_path.get(name)
    if entry and name == UMD_EXECUTABLE:
        record['umd_entry'] = dict(entry)
    if not entry or entry['format'] not in ('elf', 'encrypted_or_compressed_psp'):
        record.update(status='unsupported', reason='no-boot-module')
    elif entry['size'] > MODULE_LIMIT:
        raise ValueError('Executable exceeds the current 64 MiB preparation limit')
    elif entry['format'] == 'encrypted_or_compressed_psp' and not decryption_tool():
        record.update(status='unsupported', reason='encrypted-executable')
    else:
        record['module'] = entry
    return record


def import_content(path, *, umd_digest=None):
    """Catalog entry plus the boot module extracted (and verified) once per source hash."""
    step('Identifying the game')
    record = identify(path)
    if record['kind'] == 'firmware':
        raise ValueError('This is a PSP system update, not a game: use install-firmware')
    if record['reason'] == 'encrypted-executable':
        require_decryption_tool()
        record = identify(path)
    if umd_digest is not None and record['sha256'] != umd_digest:
        raise ValueError('The UMD changed during identification')
    if record['container'] == 'iso9660' and record['status'] != 'ready':
        raise ValueError('The UMD has no supported EBOOT.BIN for the PSP menu')
    if record['status'] != 'ready':
        raise ValueError({'encrypted-executable': 'Encrypted boot module: pspdecrypt 1.0 is not available',
                          'no-boot-module': 'No plain ELF boot module was found'}[record['reason']])
    if umd_digest is not None:
        if record['container'] != 'iso9660' or record['module']['path'] != UMD_EXECUTABLE:
            raise ValueError('The PSP menu requires a verified EBOOT.BIN. Direct boot cannot replace it')
    catalog = LOCAL / 'catalog'
    directory = catalog / record['sha256']
    directory.mkdir(parents=True, exist_ok=True)
    # A legacy direct import owns entry.elf. A distinct menu executable
    # must never overwrite it, even if publication fails halfway through.
    index = directory.with_suffix('.json')
    existing = read_json(index) if index.exists() else {}
    if existing and existing.get('sha256') != record['sha256']:
        raise ValueError('The UMD catalog belongs to a different image')
    previous = existing.get('module') or {}
    current = record['module']['path']
    module = directory / 'entry.elf'
    if previous.get('path') == UMD_EXECUTABLE and current == DIRECT_EXECUTABLE:
        raise ValueError('Refusing to replace a prepared UMD executable with a direct boot module')
    if current == UMD_EXECUTABLE and (previous.get('path') == DIRECT_EXECUTABLE or
                                      (previous.get('path') == UMD_EXECUTABLE and
                                       Path(previous.get('local_path', '')).name == 'umd.elf')):
        module = directory / 'umd.elf'
    pending = directory / (uuid.uuid4().hex + '.tmp')
    unpacked = directory / (uuid.uuid4().hex + '.tmp')
    try:
        result = execute([str(inspector()), 'extract', record['path'], record['module']['path'], str(pending)],
                                capture_output=True, timeout=300)
        if result.returncode:
            raise ValueError('Module extraction failed')
        if record['module']['format'] == 'encrypted_or_compressed_psp':
            step('Preparing the PSP container offline')
            record['module']['preparation'] = unpack_psp(pending, unpacked)
            replace(unpacked, pending)
        digest = sha_file(pending)
        if module.exists():
            # Re-import verifies the exact source range instead of trusting an old extraction.
            if sha_file(module) != digest:
                raise ValueError('Existing module differs; preserved it for investigation: ' + str(module))
        else:
            replace(pending, module)
    finally:
        pending.unlink(missing_ok=True)
        unpacked.unlink(missing_ok=True)
    record['module'].update(local_path=str(module), sha256=digest)
    write_json(index, dict(schema_version=2, **record))
    print('Catalog:', index, flush=True)
    return record


# ------------------------------------------------------------------ native toolchain

@functools.lru_cache(maxsize=None)
def linux_toolset():
    """The pinned private compiler of a Linux package, installed on first use and put first on PATH; None elsewhere.
    A source checkout keeps this system's Clang when there is one."""
    if sys.platform != 'linux' or not (ROOT / 'package-manifest.json').is_file() and shutil.which('clang++'):
        return None
    import toolset
    pin = json.loads((ROOT / 'release-tools.lock.json').read_text(encoding='utf-8'))[HOST]['toolset']
    folder = toolset.ensure(pin, user_data() / 'tools', step, default_jobs(memory=available_memory()))
    os.environ['PATH'] = str(folder / 'bin') + os.pathsep + os.environ.get('PATH', os.defpath)
    return folder


def apple_tools():
    """Whether Apple's Command Line Tools (or Xcode) are selected; without them /usr/bin/clang++ only opens a dialog."""
    selected = execute(['/usr/bin/xcode-select', '-p'], capture_output=True, text=True)
    folder = Path(selected.stdout.strip() or '/nonexistent')
    return selected.returncode == 0 and any((folder / name).is_file() for name in (
        'usr/bin/clang++', 'Toolchains/XcodeDefault.xctoolchain/usr/bin/clang++'))


def install_apple_tools():
    """Apple's own dialog installs its Command Line Tools and shows its license; this waits for it."""
    step("Waiting for Apple's installer")
    execute(['/usr/bin/xcode-select', '--install'], capture_output=True)
    deadline = time.monotonic() + 2 * 3600
    while not apple_tools():
        if time.monotonic() > deadline:
            raise ValueError("Apple's Command Line Tools were not installed")
        time.sleep(3)


def microsoft_tools():
    """Whether a Visual Studio installation has the C++ tools for this computer."""
    vswhere = Path(os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)')) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    component = 'Microsoft.VisualStudio.Component.VC.Tools.' + ('ARM64' if HOST.endswith('arm64') else 'x86.x64')
    return bool(shutil.which('cl') or vswhere.is_file() and execute(
        [vswhere, '-latest', '-products', '*', '-requires', component, '-property', 'installationPath'],
        capture_output=True, text=True, errors='replace').stdout.strip())


def install_microsoft_tools():
    step("Waiting for Microsoft's installer")
    with temporary_folder(prefix='psp-native-') as folder:
        run([Path(os.environ['SystemRoot']) / 'System32/WindowsPowerShell/v1.0/powershell.exe', '-NoProfile', '-NonInteractive',
             '-ExecutionPolicy', 'Bypass', '-File', ROOT / 'scripts/install-build-tools.ps1', '-Folder', folder])
    if not microsoft_tools():
        raise ValueError('The Microsoft C++ Build Tools were not installed')


def prepare_tools():
    """Everything a preparation needs, installed now: the launcher's "Install tools"."""
    missing = [name for name in ('cmake', 'ninja') if not shutil.which(name)]
    if missing:
        raise ValueError('Missing ' + ' and '.join(missing) + ': the release package brings them; a source checkout uses this system\'s')
    if os.name == 'nt':
        if not microsoft_tools():
            install_microsoft_tools()
        llvm_toolchain()
    elif sys.platform == 'darwin':
        if not apple_tools():
            install_apple_tools()
    else:
        linux_toolset()
    require_decryption_tool()
    print('Tools ready', flush=True)


def require_tools():
    # Windows preparation compiles with the pinned LLVM (llvm_toolchain); MSVC supplies the C++ library, CRT and SDK.
    # A Linux package uses its pinned private Clang and macOS Apple's.
    linux_toolset()
    missing = [name for name in ('cmake', 'ninja', 'cl' if os.name == 'nt' else 'clang++') if not shutil.which(name)]
    if sys.platform == 'darwin' and not apple_tools():
        missing.append("Apple's Command Line Tools")
    if missing:
        raise ValueError('Missing preparation tools: ' + ', '.join(missing) + ' (choose Install tools in the launcher, or run "psp.py tools")')
    if sys.platform == 'linux' and not ffmpeg_library():
        raise ValueError('Missing the FFmpeg development files that sessions decode H.264 movies with '
                         '(libavcodec-dev on Ubuntu; see the README)')
    machine = HOST.split('-')[1]
    if os.name == 'nt' and os.environ.get('VSCMD_ARG_TGT_ARCH', machine) != machine:
        # Its LIB and INCLUDE paths are the C++ library and SDK that prepared code links.
        raise ValueError(f'The {machine} Microsoft C++ environment is required (use the {machine} developer environment)')
    return shutil.which('cmake')


# Windows preparation uses x360-native's compiler: the official LLVM release pinned in release-tools.lock.json,
# targeting this computer's architecture. Only the driver, linker, librarian, intrinsic headers and builtins are kept.
LLVM_FILES = ('bin/clang-cl.exe', 'bin/lld-link.exe', 'bin/llvm-lib.exe')


def llvm_pin():
    return json.loads((ROOT / 'release-tools.lock.json').read_text(encoding='utf-8'))[HOST]['llvm']


def llvm_member(name, major):
    """The installed path of an archive member that preparation needs, or None."""
    parts = PurePosixPath(name).parts[1:]  # below clang+llvm-<version>-<target>/
    if not parts or '..' in parts:
        return None
    relative = PurePosixPath(*parts)
    text = relative.as_posix()
    if text in LLVM_FILES:
        return relative
    if text.startswith(f'lib/clang/{major}/include/') or re.fullmatch(rf'lib/clang/{major}/lib/windows/clang_rt\.builtins-\w+\.lib', text):
        return relative
    return None


def install_llvm(pin, target, archive=None):
    """Download (unless given) and SHA-256 verify the pinned archive, then extract the needed files into target."""
    import lzma
    import tarfile
    import urllib.request
    major = pin['version'].split('.')[0]
    target.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix=target.name + '.', suffix='.partial', dir=target.parent))
    try:
        if archive is None:
            step(f"Downloading LLVM {pin['version']} for native preparation")
            archive = staging / 'llvm.tar.xz'
            digest = hashlib.sha256()
            with urllib.request.urlopen(pin['url'], timeout=60) as response, archive.open('wb') as out:
                while chunk := response.read(1 << 20):
                    digest.update(chunk)
                    out.write(chunk)
            actual = digest.hexdigest()
        else:
            actual = sha_file(archive)
        if actual != pin['sha256']:
            raise ValueError(f"LLVM {pin['version']} archive SHA-256 mismatch")
        step(f"Unpacking LLVM {pin['version']}")
        root = staging / 'llvm'
        with tarfile.open(archive, mode='r|xz') as stream:
            for member in stream:
                relative = llvm_member(member.name, major)
                source = stream.extractfile(member) if relative is not None and member.isfile() else None
                if source is None:
                    continue
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                with path.open('wb') as out:
                    shutil.copyfileobj(source, out, 1 << 20)
        files = {name: sha_file(root / name) for name in LLVM_FILES if (root / name).is_file()}
        if len(files) != len(LLVM_FILES) or not (root / f'lib/clang/{major}/include').is_dir():
            raise ValueError(f"LLVM {pin['version']} archive lacks the preparation tools")
        write_json(root / 'llvm.json', dict(version=pin['version'], archive_sha256=pin['sha256'], files=files))
        replace(root, target)
    except (OSError, lzma.LZMAError, tarfile.TarError) as error:
        raise ValueError(f"Could not install LLVM {pin['version']}: {error}") from error
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def llvm_toolchain(install=True):
    """The pinned LLVM bin folder, installed into the user's tools folder on first use (Windows only)."""
    pin = llvm_pin()
    if 'PSP_NATIVE_LLVM_DIR' in os.environ:
        # An explicit LLVM folder (for example x360-native's) must hold the pinned release.
        folder = Path(os.environ['PSP_NATIVE_LLVM_DIR']) / 'bin'
        banner = execute([folder / 'clang-cl.exe', '--version'], capture_output=True, text=True,
                                errors='replace').stdout if (folder / 'clang-cl.exe').is_file() else ''
        if f"clang version {pin['version']} " not in banner or not (folder / 'lld-link.exe').is_file():
            raise ValueError(f"PSP_NATIVE_LLVM_DIR must hold LLVM {pin['version']}")
        return folder
    target = user_data() / 'tools' / f"llvm-{pin['version']}-{HOST.split('-')[1]}"
    manifest = target / 'llvm.json'
    for attempt in range(2):
        try:
            record = read_json(manifest) if manifest.is_file() else None
            if (isinstance(record, dict) and record.get('archive_sha256') == pin['sha256'] and
                    all(sha_file(target / name) == record['files'].get(name) for name in LLVM_FILES)):
                return target / 'bin'
        except (OSError, ValueError, KeyError, AttributeError):
            pass
        if attempt or not install:
            break
        if target.exists():
            remove_tree(target)  # an incomplete or altered install of this pinned version
        install_llvm(pin, target)
    raise ValueError(f"LLVM {pin['version']} is not installed; run a preparation online once")


def ffmpeg_library():
    """The libavcodec a Linux session links, by its exact release; '' when its development files are missing."""
    if linux_toolset():
        return (linux_toolset() / 'ffmpeg/lib/libavcodec.so').resolve().name
    found = Path(execute([shutil.which('clang++') or 'clang++', '-print-file-name=libavcodec.so'],
                                capture_output=True, text=True, errors='replace').stdout.strip())
    return found.resolve().name if found.is_absolute() and found.exists() else ''


def compiler_args():
    """CMake compiler settings for preparation: clang-cl and lld-link from the pinned LLVM on Windows, else Clang."""
    if os.name != 'nt':
        args = ['-DCMAKE_CXX_COMPILER=' + str(shutil.which('clang++'))]
        if folder := linux_toolset():
            args += [f'-DCMAKE_AR={folder}/bin/ar', f'-DCMAKE_RANLIB={folder}/bin/ranlib', f'-DFFMPEG_INCLUDE_DIR={folder}/ffmpeg/include',
                     f'-DAVCODEC_LIBRARY={folder}/ffmpeg/lib/libavcodec.so', f'-DAVUTIL_LIBRARY={folder}/ffmpeg/lib/libavutil.so']
        return args
    bin_dir = llvm_toolchain()
    return ['-DCMAKE_CXX_COMPILER=' + (bin_dir / 'clang-cl.exe').as_posix(),
            '-DCMAKE_LINKER=' + (bin_dir / 'lld-link.exe').as_posix(),
            '-DCMAKE_AR=' + (bin_dir / 'llvm-lib.exe').as_posix()]


def compiler_identity():
    if os.name != 'nt':
        clang = Path(shutil.which('clang++') or 'clang++')
        banner = execute([clang, '--version'], capture_output=True, text=True, errors='replace').stdout
        if not re.search(r'clang version \d+', banner):
            raise ValueError('Clang is required')
        return dict(path=str(clang.resolve()), version=banner.splitlines()[0].strip())
    clang = llvm_toolchain() / 'clang-cl.exe'
    banner = execute([clang, '--version'], capture_output=True, text=True, errors='replace').stdout
    version = re.search(r'clang version (\d+\.\d+\.\d+)', banner)
    if not version or ('aarch64' if HOST.endswith('arm64') else 'x86_64') + '-pc-windows-msvc' not in banner:
        raise ValueError('The pinned LLVM compiler is required')
    return dict(path=str(clang.resolve()), version=version[1], sdk=os.environ.get('WindowsSDKVersion', '').strip('\\'))


def leave_older_package():
    """CMake refuses a build folder configured from another source folder, which each new version's package is."""
    cache = BUILD / 'CMakeCache.txt'
    home = re.search(r'^CMAKE_HOME_DIRECTORY:INTERNAL=(.+)$', cache.read_text(encoding='utf-8', errors='replace'),
                     re.MULTILINE) if cache.is_file() else None
    if home and not (os.path.isdir(home[1]) and os.path.samefile(home[1], ROOT)):
        print('Continuing the build folder of', home[1], flush=True)
        patiently(cache.unlink)


def configure(cmake, aot='', reuse=False, optimization='release', source_module_sha=''):
    leave_older_package()
    cache = BUILD / 'CMakeCache.txt'
    args = [cmake, '-S', ROOT, '-B', BUILD, *package_achievement_args()]
    if cache.is_file():
        if 'CMAKE_GENERATOR:INTERNAL=Ninja' not in cache.read_text(encoding='utf-8', errors='replace'):
            raise ValueError(f'{BUILD} was configured by another generator; choose an empty build folder')
    else:
        args += ['-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DPSP_NATIVE_LAUNCHER=OFF']
    # Passed on every run: a folder configured with another compiler is reconfigured from scratch by CMake.
    args += compiler_args()
    args += ['-DPSP_NATIVE_SHARED_AOT=OFF', '-DPSP_NATIVE_PRX_DIRS=',
             '-DPSP_NATIVE_VULKAN=' + ('ON' if os.environ.get('PSP_NATIVE_VULKAN') == '1' else 'OFF'),
             '-DPSP_NATIVE_AOT_DIR=' + (Path(aot).as_posix() if aot else ''), '-DPSP_NATIVE_REUSE_PREPARED_LIBRARY=' + ('ON' if reuse else 'OFF'),
             '-DPSP_NATIVE_AOT_OPTIMIZATION=' + optimization, '-DPSP_NATIVE_SOURCE_MODULE_SHA256=' + source_module_sha]
    run(args)


def available_memory():
    """Free physical memory in bytes, or None when the host does not report it."""
    try:
        if os.name == 'nt':
            import ctypes

            class Status(ctypes.Structure):
                _fields_ = [('length', ctypes.c_uint32), ('load', ctypes.c_uint32)] + \
                           [(name, ctypes.c_uint64) for name in ('total', 'available', 'total_page', 'available_page',
                                                                 'total_virtual', 'available_virtual', 'extended')]
            status = Status(length=ctypes.sizeof(Status))
            return status.available if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)) else None
        return os.sysconf('SC_AVPHYS_PAGES') * os.sysconf('SC_PAGE_SIZE')
    except (AttributeError, OSError, ValueError):
        return None


def default_jobs(cpus=None, memory=None):
    """Compiler processes for a preparation: one per logical CPU while free memory allows 1.5 GiB each after
    leaving 2 GiB to the OS and UI (the budget x360-native uses). Without a memory reading, half the CPUs up to 4."""
    cpus = cpus or os.cpu_count() or 2
    if memory is None:
        return max(1, min(4, cpus // 2))
    budget = max(0, memory - (2 << 30)) // (3 << 29)
    return max(1, min(cpus, 64, budget))


def build(cmake, jobs, *targets):
    run([cmake, '--build', BUILD, '--target', *targets, '--parallel', str(jobs)])


def integration_inputs():
    return [dict(path=name, sha256=sha_file(ROOT / name)) for name in ('CMakeLists.txt', 'deps.lock.json', 'scripts/psp.py')]


def runtime_sources():
    """Everything a session binary is built from besides the prepared library."""
    # VERSION exists in packages and CI; a checkout's computed version follows from these sources.
    files = [p for p in (ROOT / 'CMakeLists.txt', ROOT / 'VERSION', ROOT / 'deps.lock.json') if p.is_file()]
    for folder in ('src', 'third_party/atrac', 'third_party/minimp3', 'third_party/aacdec'):
        files += sorted(p for p in (ROOT / folder).rglob('*') if p.is_file() and '__pycache__' not in p.parts)
    return {p.relative_to(ROOT).as_posix(): sha_file(p) for p in files}


# ------------------------------------------------------------------ preparation

def library_matches(directory, module_sha, optimization, load_base, lock_sha, revision):
    try:
        receipt = read_json(directory / 'receipt.json')
        lock = [i['sha256'] for i in receipt['integration_inputs'] if i['path'] == 'deps.lock.json']
        return (receipt['schema_version'] == 1 and receipt['stage'] == 'compiled_module' and receipt['host'] == HOST
                and receipt['configuration'] == 'Release' and receipt['source_module_sha256'] == module_sha
                and receipt['load_base'] == load_base and receipt.get('aot_optimization') == optimization
                and receipt.get('fp_model') == FP_MODEL
                and receipt['recompiler_revision'] == revision and lock == [lock_sha]
                and (directory / 'generated/generated_registry.cpp').is_file()
                and sha_file(directory / 'module.elf') == module_sha and sha_file(directory / 'module.lib') == receipt['artifact_sha256'])
    except (OSError, ValueError, KeyError, TypeError):
        return False


def sync_generated(pending, generated):
    """Replace only changed units so the build reuses objects of an interrupted preparation."""
    generated.mkdir(exist_ok=True)
    fresh = {p.name for p in pending.iterdir() if p.is_file()}
    for old in generated.iterdir():
        if old.is_file() and old.name not in fresh:
            patiently(old.unlink)
    for name in fresh:
        target = generated / name
        if target.is_file() and target.read_bytes() == (pending / name).read_bytes():
            patiently((pending / name).unlink)
        else:
            replace(pending / name, target)
    remove_tree(pending)


def prepare_library(cmake, module, module_sha, optimization, load_base, jobs, source_module_sha=''):
    lock = json.loads((ROOT / 'deps.lock.json').read_text(encoding='utf-8'))
    lock_sha, revision = sha_file(ROOT / 'deps.lock.json'), lock['dependencies'][0]['revision']
    root = LOCAL / 'prepared'
    root.mkdir(parents=True, exist_ok=True)
    receipts = sorted(root.glob('*/receipt.json'), key=lambda p: p.stat().st_mtime, reverse=True)
    modes = ('release', 'diagnostic') if optimization == 'auto' else (optimization,)
    for mode in modes:
        for receipt in receipts:
            if library_matches(receipt.parent, module_sha, mode, load_base, lock_sha, revision):
                print('Reusing verified AOT library:', receipt.parent, flush=True)
                return receipt.parent, False
    if optimization == 'auto':
        optimization = 'diagnostic'
        print('No verified library found. Preparing diagnostic AOT.', flush=True)
    # One deterministic folder per input set: a failed preparation resumes where it stopped.
    work = root / sha_text(dict(module=module_sha, lock=lock_sha, optimization=optimization, base=load_base, fp=FP_MODEL))[:32]
    if (work / 'receipt.json').exists():
        raise ValueError(f'A completed preparation no longer verifies; preserved it for investigation: {work}')
    work.mkdir(exist_ok=True)
    if not (work / 'module.elf').exists():
        shutil.copyfile(module, work / 'module.elf')
    if sha_file(work / 'module.elf') != module_sha:
        raise ValueError('Module changed during preparation')
    inputs = integration_inputs()
    step('Building the preparation tools')
    configure(cmake, optimization=optimization)
    build(cmake, jobs, 'psp_analyze', 'psp_recomp')
    tools = [BUILD / 'external/psprecomp' / (name + EXE) for name in ('psp_analyze', 'psp_recomp')]
    step('Analyzing the module')
    run([tools[0], work / 'module.elf', work / 'analysis.json', load_base])
    step('Translating Allegrex/VFPU code')
    pending = work / 'generated.pending'
    remove_tree(pending)
    # MSVC skips /O2 for functions as large as 16 KiB units (C4883); 4 KiB units stay optimized.
    run([tools[1], work / 'module.elf', '--auto', pending, load_base, '0x1000'])
    sync_generated(pending, work / 'generated')
    step('Compiling native code')
    configure(cmake, aot=work / 'generated', optimization=optimization, source_module_sha=source_module_sha)
    build(cmake, jobs, 'psp_prepared_module', 'psp-session', 'psp_atrac')
    shutil.copyfile(BUILD / PREPARED_LIBRARY, work / 'module.lib')
    if inputs != integration_inputs() or sha_file(work / 'module.elf') != module_sha:
        raise ValueError('Integration inputs changed while preparing; no receipt published')
    receipt = dict(schema_version=1, stage='compiled_module', runnable=False, source_module_sha256=module_sha,
                   load_base=load_base, recompiler_revision=revision, host=HOST, configuration='Release',
                   integration_inputs=inputs, tools=[dict(path=t.name, sha256=sha_file(t)) for t in tools],
                   generated_outputs=[dict(path=p.name, sha256=sha_file(p)) for p in sorted((work / 'generated').iterdir()) if p.is_file()],
                   aot_optimization=optimization, fp_model=FP_MODEL, compiler=compiler_identity(), version=VERSION,
                   artifact_sha256=sha_file(work / 'module.lib'),
                   remaining='Offline AOT library; a session binary links it with the shared runtime')
    write_json(work / 'receipt.json', receipt)
    print('Compiled offline module:', work, flush=True)
    return work, True


ACHIEVEMENTS_ARCHIVE = 'lib/NativeAchievements.lib' if os.name == 'nt' else 'lib/libNativeAchievements.a'


def package_achievement_args():
    if not (ROOT / 'package-manifest.json').is_file():
        return []
    return ['-DNativeAchievements_DIR=' + achievements_sdk().as_posix(),
            '-DCMAKE_PROJECT_psp_native_INCLUDE=' + (ROOT / 'scripts/achievements.cmake').as_posix()]


def achievements_sdk():
    """The installed SDK wins over a build cache from an older location."""
    if (ROOT / 'package-manifest.json').is_file():
        sdk = ROOT / 'tools/achievements'
        if not (sdk / ACHIEVEMENTS_ARCHIVE).is_file():
            raise ValueError('Missing RetroAchievements library. Repair the package.')
        return sdk
    cache = BUILD / 'CMakeCache.txt'
    if not cache.is_file():
        return None
    options = dict(re.findall(r'^(NativeAchievements_DIR|CMAKE_PROJECT_psp_native_INCLUDE):[^=\n]+=(.*)$',
                              cache.read_text(encoding='utf8', errors='replace'), re.MULTILINE))
    sdk = options.get('NativeAchievements_DIR')
    hook = options.get('CMAKE_PROJECT_psp_native_INCLUDE')
    if not sdk or not hook or Path(hook).resolve() != (ROOT / 'scripts/achievements.cmake').resolve():
        return None
    return Path(sdk)


def achievements_inputs(sdk):
    sources = ['native_achievements.hpp', ACHIEVEMENTS_ARCHIVE, 'LICENSE-rcheevos.txt', 'LICENSE-native-achievements.txt',
               'NativeAchievementsConfig.cmake', 'cmake/NativeAchievementsTargets.cmake',
               'cmake/NativeAchievementsTargets-release.cmake']
    return dict(hook=sha_file(ROOT / 'scripts/achievements.cmake'),
                sdk={name: sha_file(sdk / name) for name in sources})


def install_session(cmake, library, jobs, fresh, source_module_sha=''):
    """The native session binary for one prepared library, reused while its inputs are unchanged."""
    receipt = read_json(library / 'receipt.json')
    compiler = compiler_identity()
    identity = dict(schema=1, library=receipt['artifact_sha256'], module=receipt['source_module_sha256'],
                    base=receipt['load_base'], sources=runtime_sources(), compiler=compiler, version=VERSION,
                    source_module_sha256=source_module_sha)
    if os.environ.get('PSP_NATIVE_VULKAN') == '1':
        identity['vulkan'] = True
    if sys.platform == 'linux':
        identity['ffmpeg'] = ffmpeg_library()  # a system upgrade that replaces it needs a new link
    sdk = achievements_sdk()
    if sdk:
        identity['achievements'] = achievements_inputs(sdk)
    key = sha_text(identity)
    directory = LOCAL / 'sessions' / key[:32]
    ledger = directory / 'session.json'
    if ledger.is_file():
        stored = read_json(ledger)
        if stored.get('identity') == identity and all(sha_file(directory / n) == h for n, h in stored['files'].items()):
            print('Reusing verified native session:', directory, flush=True)
            return directory
        raise ValueError(f'A session binary no longer verifies; preserved it for investigation: {directory}')
    if not fresh:
        step('Linking the native session')
        configure(cmake, aot=library / 'generated', reuse=True, source_module_sha=source_module_sha)
        build(cmake, jobs, 'psp-session', 'psp_atrac')
    pending = directory.with_name(directory.name + '.pending')
    remove_tree(pending)
    pending.mkdir(parents=True)
    # SDL 3 is the window, audio and input library of the Linux and macOS sessions.
    sdl = [] if os.name == 'nt' else sorted(p.name for p in BUILD.glob('libSDL3.*'))
    for name in ('psp-session' + EXE, SHARED.format('psp_atrac'), 'ATRAC-LGPL-2.1.txt', *sdl):
        shutil.copy(BUILD / name, pending / name)
    if folder := linux_toolset():
        # The session finds its libraries beside it: each FFmpeg library under the name it is loaded by.
        for library in sorted((folder / 'ffmpeg/lib').glob('lib*.so.*')):
            if re.fullmatch(r'lib\w+\.so\.\d+', library.name):
                shutil.copyfile(library, pending / library.name)
        shutil.copyfile(folder / 'ffmpeg/COPYING.LGPLv2.1', pending / 'FFmpeg-LGPL-2.1.txt')
    if sdk:
        if achievements_inputs(sdk) != identity['achievements']:
            raise ValueError('RetroAchievements SDK changed during session preparation')
        for notice in ('LICENSE-rcheevos.txt', 'LICENSE-native-achievements.txt'):
            shutil.copyfile(sdk / notice, pending / notice)
    # The C++ runtime of the compiler that built the session, so it starts without a system install.
    redist = os.environ.get('VCToolsRedistDir')
    crts = sorted(Path(redist).glob(HOST.split('-')[1] + '/Microsoft.VC*.CRT')) if redist else []
    for dll in (crts[-1].glob('*.dll') if crts else []):
        shutil.copyfile(dll, pending / dll.name)
    files = {p.name: sha_file(p) for p in sorted(pending.iterdir())}
    write_json(pending / 'session.json', dict(identity=identity, files=files, library=str(library)))
    replace(pending, directory)
    print('Native session:', directory, flush=True)
    return directory


def prepare(args):
    record = import_content(args.content)
    cmake = require_tools()
    load_base = '0x{:08X}'.format(args.load_base)
    module = Path(record['module']['local_path'])
    source_sha = record['module'].get('preparation', {}).get('source_sha256', '')
    library, fresh = prepare_library(cmake, module, record['module']['sha256'], args.optimization, load_base, args.jobs, source_sha)
    session = install_session(cmake, library, args.jobs, fresh, source_sha)
    print('Prepared:', session, flush=True)
    return record, library, session


# ------------------------------------------------------------------ sessions

def lanes(value):
    if value != 'auto':
        return value
    return str(max(1, min(8, (os.cpu_count() or 2) - 2)))


def session_ending(lines):
    ending = ''
    failure = ''
    for line in lines:
        print(line, end='', flush=True)
        # Native exceptions may be followed by a multiline register dump.
        if line.startswith('psp-session: '):
            failure = line
        # The Vulkan destructor prints counters after the guest stop reason.
        if line.strip() and not line.startswith('Vulkan GE: batches='):
            ending = line
    return (failure or ending).strip()


def authenticated_reader(env):
    """Use one explicitly registered, pinned reader across console profiles."""
    registered_tool(env, 'PSP_NATIVE_PGD', 'pgd-reader', 'pgd', 'pgd-reader.exe')


def savedata_reference(env):
    """The registered, pinned local reference for chnnlsv's savedata KIRK commands (A16)."""
    registered_tool(env, 'PSP_NATIVE_SAVEDATA', 'savedata-kirk', 'savedata', 'savedata-kirk.exe')


def registered_tool(env, variable, registration_name, prefix, executable):
    # Never discover executables in the library, firmware, saves or PSP_NATIVE_DATA_DIR.
    # An explicit override owns the entire pair, including an incomplete configuration.
    if variable + '_TOOL' in env or variable + '_SHA256' in env:
        return
    tools = user_data() / 'tools'
    registration = tools / (registration_name + '.json')
    try:
        if (not tools.is_absolute() or not registration.is_file() or registration.stat().st_size > 4096
                or registration.resolve() != registration):
            return
        config = read_json(registration)
        if not isinstance(config, dict):
            return
        folder, pin = config.get('folder'), config.get('sha256')
        if not isinstance(folder, str) or not re.fullmatch(prefix + r'-[a-zA-Z0-9_-]{1,64}', folder):
            return
        if not isinstance(pin, str) or not re.fullmatch('[0-9a-f]{64}', pin):
            return
        reader = tools / folder / executable
        if not reader.is_file() or reader.resolve() != reader or sha_file(reader) != pin:
            return
    except (OSError, ValueError, RuntimeError):
        return  # Optional adapter. The host still refuses reads without authentication.
    # The host checks the pinned file again at the time of each authenticated read.
    env.update({variable + '_TOOL': str(reader), variable + '_SHA256': pin})


def session_environment(args):
    """Use the same host controls across direct boot and VSH LoadExec generations."""
    env = dict(os.environ, PSP_NATIVE_GE_EXECUTION=args.ge, PSP_NATIVE_RASTER_THREADS=lanes(args.lanes),
               PSP_NATIVE_RASTER_MEMORY=args.raster_memory, PSP_NATIVE_MODEL=args.model)
    if os.name == 'nt':
        authenticated_reader(env)
        savedata_reference(env)
    # Existing VSH automation can supply these settings through the environment.
    if args.seconds is not None:
        env['PSP_NATIVE_VSH_SECONDS' if args.start_vsh else 'PSP_NATIVE_SESSION_SECONDS'] = str(args.seconds)
    if args.volume is not None:
        env['PSP_NATIVE_VOLUME'] = str(args.volume)
    if args.scale is not None:
        env['PSP_NATIVE_WINDOW_SCALE'] = str(args.scale)
    if args.captures or not args.start_vsh:
        env['PSP_NATIVE_CAPTURE_DIR'] = str(LOCAL / 'captures') if args.captures else 'none'
    if args.keymap:
        env['PSP_NATIVE_KEYMAP'] = args.keymap
    if args.input_file:
        env['PSP_NATIVE_INPUT_FILE'] = str(args.input_file.resolve())
    return env


def play(args):
    record, library, session = prepare(args)
    if sha_file(library / 'module.elf') != record['module']['sha256']:
        raise ValueError('Prepared module changed before launch')
    stored = read_json(session / 'session.json')
    if any(sha_file(session / n) != h for n, h in stored['files'].items()):
        raise ValueError('Native session binary changed before launch')
    memory_stick = LOCAL / 'state' / args.model / 'ms0'
    memory_stick.mkdir(parents=True, exist_ok=True)
    env = session_environment(args)
    env['PSP_NATIVE_MEMORY_STICK'] = str(memory_stick)
    command = [session / ('psp-session' + EXE), library / 'module.elf'] + ([record['path']] if record['container'] == 'iso9660' else [])
    step('Running')
    print('+', subprocess.list2cmdline([str(a) for a in command]), flush=True)
    with session_stop():
        process = subprocess.Popen([str(a) for a in command], env=env, cwd=session, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace', bufsize=1)
        ending = session_ending(process.stdout)
        code = process.wait()
    # Closing the window, the software's own exit and a requested duration end a session normally.
    expected = CLOSED_NORMALLY + (('Session duration limit reached',) if args.seconds else ())
    if code and ending.startswith(expected):
        code = 0
    print('Session ended:', ending or f'exit code {code}', flush=True)
    return code


def prx_cache(identity):
    return LOCAL / 'prx' / sha_text(identity)[:32]


def verified_prx(identity):
    root = prx_cache(identity)
    try:
        receipt = read_json(root / 'receipt.json')
        digest = receipt['artifact_sha256']
        if receipt['identity'] != identity or not re.fullmatch('[a-f0-9]{64}', digest):
            return None
        binary = root / (digest + identity['extension'])
        if binary.is_file() and sha_file(binary) == digest:
            return binary, digest
    except (OSError, KeyError, TypeError, ValueError):
        pass
    return None


def prior_prx_builds():
    """Index possible Ninja input trees. A receipt here is only a lookup hint."""
    versions = {}
    for path in (LOCAL / 'prx').glob('*/receipt.json'):
        try:
            receipt = read_json(path)
            version = receipt['identity']['version']
            generator = receipt['identity']['generator']
            if isinstance(version, str) and isinstance(generator, str) and (path.parent / 'generated').is_dir():
                versions.setdefault(receipt['artifact_sha256'], []).append((path.stat().st_mtime_ns, version, generator))
        except (OSError, KeyError, TypeError, ValueError):
            continue
    return versions


def matching_prx_sources(identity, binary, stage, builds):
    """Keep Ninja paths stable only for byte-identical regenerated inputs and a verified build output."""
    if not builds or not binary.is_file():
        return None
    digest = sha_file(binary)
    # A reproducible build may have emitted the same DLL in several generations.
    # A rebuilt generator may differ while producing byte-identical compiler inputs.
    # Keep its hash in the new receipt. Only the paths handed to Ninja can be reused.
    for _, version, generator in sorted(builds.get(digest, ()), reverse=True):
        prior = dict(identity, version=version, generator=generator)
        verified = verified_prx(prior)
        if not verified or verified[1] != digest:
            continue
        generated = prx_cache(prior) / 'generated'
        try:
            if generated.is_symlink() or generated.parent.is_symlink():
                continue
            old = {p.name: p for p in generated.iterdir()}
            new = {p.name: p for p in stage.iterdir()}
            if old.keys() == new.keys() and all(
                    p.is_file() and not p.is_symlink() and p.stat().st_size == new[name].stat().st_size
                    and p.read_bytes() == new[name].read_bytes() for name, p in old.items()):
                return generated
        except OSError:
            continue
    return None


# Original 6.61 PSP-1000 flash modules for direct VSH startup, in pspbtcnf VSH order
# (vshmain last among the boot images), at the guest bases the runtime places them.
# Drivers absent here are served by shared HLE. opening_plugin, mpeg_vsh and the
# plugins after them are loaded by the firmware itself through sceKernelLoadModuleVSH;
# their bases are the VSH allocator's placements at that point. opening_plugin loads
# high twice: for the boot animation, when the top of user memory is still free, and for
# the game-start animation from the XMB, whose own allocations then end the highest free
# block at 0x09F8F500; its base lies in that block in both layouts, below sysconf_plugin (the
# initial-setup wizard of a fresh registry, high right below the boot-time opening), and
# impose_plugin low, in the first free user block (whose first 0x100 bytes a transient
# allocation still holds in some runs); game_plugin (Game > Memory Stick) low, in the first
# free block that holds its 0x59C10 bytes once the XMB runs.
VSH_661_01G = (
    (0x08330000, 'kd/registry.prx'), (0x08360000, 'kd/mgr.prx'), (0x08370000, 'kd/msaudio.prx'),
    (0x08310000, 'kd/chkreg.prx'), (0x08300000, 'kd/chnnlsv.prx'), (0x08320000, 'kd/utility.prx'),
    (0x08350000, 'kd/impose_01g.prx'), (0x08340000, 'kd/vshbridge.prx'), (0x08A00000, 'vsh/module/paf.prx'),
    (0x08C10000, 'vsh/module/common_gui.prx'), (0x08C00000, 'vsh/module/common_util.prx'),
    (0x089A3300, 'vsh/module/vshmain.prx'), (0x09F4C000, 'vsh/module/opening_plugin.prx'),
    (0x09FD0000, 'kd/mpeg_vsh.prx'), (0x09F5BE00, 'vsh/module/sysconf_plugin.prx'),
    (0x08800400, 'vsh/module/impose_plugin.prx'), (0x08805000, 'vsh/module/game_plugin.prx'),
    # Plugins the XMB opens one at a time share the first free block, so their bases repeat; a path listed
    # twice serves layouts or partitions that differ between the plugins that load it.
    (0x08805000, 'vsh/module/savedata_plugin.prx'), (0x08805000, 'vsh/module/launcher_plugin.prx'),
    (0x08805000, 'vsh/module/msvideo_plugin.prx'), (0x08805000, 'vsh/module/video_plugin.prx'),
    (0x08805000, 'vsh/module/camera_plugin.prx'), (0x08805000, 'vsh/module/update_plugin.prx'),
    (0x08805000, 'vsh/module/psn_plugin.prx'), (0x08805000, 'vsh/module/netplay_client_plugin.prx'),
    (0x08805000, 'vsh/module/radioshack_plugin.prx'), (0x08805000, 'vsh/module/premo_plugin.prx'),
    (0x08805000, 'vsh/module/lftv_plugin.prx'), (0x08809200, 'vsh/module/lftv_main_plugin.prx'),
    (0x0886D400, 'vsh/module/lftv_middleware.prx'),
    # Photo and Music: the browser with its parser and both players, then the column's own list.
    (0x0880A400, 'vsh/module/content_browser.prx'), (0x08845900, 'vsh/module/file_parser_base.prx'),
    (0x08850600, 'vsh/module/music_player.prx'), (0x08895100, 'vsh/module/music_parser.prx'),
    (0x088AEC00, 'vsh/module/visualizer_plugin.prx'), (0x088C5100, 'vsh/module/photo_player.prx'),
    (0x08903300, 'vsh/module/photo_main_plugin.prx'), (0x08905C00, 'vsh/module/photo_browser.prx'),
    (0x08903300, 'vsh/module/music_main_plugin.prx'), (0x08905D00, 'vsh/module/music_browser.prx'),
    # Video, and the plugins that open above another one.
    (0x08808800, 'vsh/module/msvideo_main_plugin.prx'), (0x08809D00, 'vsh/module/video_main_plugin.prx'),
    (0x08834300, 'vsh/module/htmlviewer_plugin.prx'), (0x088A0000, 'vsh/module/netconf_plugin.prx'),
    (0x08860000, 'vsh/module/osk_plugin.prx'), (0x088F0000, 'vsh/module/auth_plugin.prx'),
    (0x088E0000, 'vsh/module/dnas_plugin.prx'), (0x088D0000, 'vsh/module/libpspvmc.prx'),
    # RSS Channel above the players, the information board, and the pieces other plugins add.
    (0x08903300, 'vsh/module/rss_main_plugin.prx'), (0x08907F00, 'vsh/module/rss_common.prx'),
    (0x08920400, 'vsh/module/rss_browser.prx'), (0x08937500, 'vsh/module/rss_downloader.prx'),
    (0x08948C00, 'vsh/module/rss_subscriber.prx'), (0x08850600, 'vsh/module/content_browser.prx'),
    (0x08951000, 'vsh/module/recommend_launcher_plugin.prx'), (0x08954600, 'vsh/module/recommend_main.prx'),
    (0x08956F00, 'vsh/module/recommend_browser.prx'), (0x08951000, 'vsh/module/adhoc_transfer.prx'),
    (0x08960200, 'vsh/module/netconf_plugin_auto_bfl.prx'), (0x08960200, 'vsh/module/netconf_plugin_auto_nec.prx'),
    (0x09F5B400, 'kd/pspnet_adhoc_transfer_int.prx'),
    # Kernel drivers that plugins load go below the boot drivers.
    (0x08280000, 'kd/ifhandle.prx'), (0x08283E00, 'kd/memab.prx'), (0x08287D00, 'kd/pspnet_adhoc_auth.prx'),
    (0x0828C800, 'kd/http_storage.prx'), (0x0828D200, 'kd/cert_loader.prx'), (0x0828E600, 'kd/mcctrl.prx'),
    (0x0828FE00, 'kd/np_core.prx'), (0x08290D00, 'kd/libdnas_core.prx'), (0x08295E00, 'kd/mlnbridge.prx'),
    (0x082A7400, 'kd/mlnbridge_msapp.prx'), (0x082A7D00, 'kd/mgvideo.prx'), (0x082B2F00, 'kd/usbacc.prx'),
    (0x082B3D00, 'kd/usbcam.prx'), (0x082BD400, 'kd/usbstor.prx'), (0x082BFB00, 'kd/usbstormgr.prx'),
    (0x082C6D00, 'kd/usbstorms.prx'), (0x082CC600, 'kd/usbstorboot.prx'), (0x082CE300, 'kd/lflash_fatfmt.prx'),
    # Network libraries stay together in the large block below the thread stacks.
    (0x09E40000, 'kd/pspnet.prx'), (0x09E4C900, 'kd/pspnet_adhoc.prx'), (0x09E54400, 'kd/pspnet_adhocctl.prx'),
    (0x09E5C500, 'kd/pspnet_adhoc_matching.prx'), (0x09E61100, 'kd/pspnet_inet.prx'),
    (0x09E96F00, 'kd/pspnet_resolver.prx'), (0x09E99A00, 'kd/pspnet_apctl.prx'), (0x09EB2500, 'kd/libssl.prx'),
    (0x09EE4100, 'kd/libhttp.prx'), (0x09F00900, 'kd/libparse_http.prx'), (0x09F01200, 'kd/libparse_uri.prx'),
    (0x09F03E00, 'kd/np.prx'), (0x09F09E00, 'kd/np_auth.prx'), (0x09F0D800, 'kd/np_service.prx'),
    (0x09F1F400, 'kd/np_commerce2.prx'), (0x09F2A200, 'kd/np_commerce2_store.prx'),
    (0x09F44500, 'kd/np_commerce2_regcam.prx'),
    # Media and service libraries take the second free block from its end.
    (0x08903300, 'vsh/module/mcore.prx'), (0x08909A00, 'vsh/module/mlncmn.prx'), (0x08944800, 'kd/mp4msv.prx'),
    (0x08944800, 'vsh/module/mlnbb.prx'),
    (0x0896A700, 'kd/libasfparser.prx'), (0x08977E00, 'kd/libdnas.prx'), (0x0897C300, 'kd/libupdown.prx'),
    (0x08980300, 'kd/pspnet_upnp.prx'), (0x0898B800, 'kd/pspnet_wispr.prx'), (0x0898FA00, 'kd/libaudiocodec2.prx'),
    (0x08994800, 'kd/pspnet_adhoc_download.prx'), (0x08BD4000, 'vsh/module/mlnusb.prx'),
    (0x08BF0800, 'vsh/module/libfont_arib.prx'),
    # Plugins with little memory of their own load the network libraries in the volatile memory partition.
    (0x08690000, 'kd/pspnet.prx'), (0x0869C900, 'kd/pspnet_inet.prx'), (0x086D2700, 'kd/pspnet_apctl.prx'),
    (0x086EB200, 'kd/pspnet_resolver.prx'), (0x086EDD00, 'kd/libparse_http.prx'), (0x086EE600, 'kd/libparse_uri.prx'),
    (0x086F1200, 'kd/libhttp.prx'), (0x0870DA00, 'kd/libssl.prx'), (0x0873F600, 'kd/libdnas.prx'),
    (0x08743B00, 'kd/np.prx'), (0x08749B00, 'kd/np_auth.prx'), (0x0874D500, 'kd/np_service.prx'),
    (0x0875F100, 'kd/np_commerce2.prx'), (0x08769F00, 'kd/np_commerce2_store.prx'),
    (0x08784200, 'kd/np_commerce2_regcam.prx'),
    # The Internet Browser: only libwww is loaded in the volatile memory partition.
    (0x08400000, 'vsh/module/libwww.prx'), (0x09E37300, 'vsh/module/netfront.prx'),
    (0x08859000, 'vsh/module/mm_flash.prx'), (0x08933600, 'vsh/module/htmlviewer_ui.prx'),
    (0x08BD4000, 'vsh/module/libslim.prx'), (0x08BE9400, 'vsh/module/libfont_hv.prx'),
    (0x08BF5000, 'vsh/module/hvauth_r.prx'), (0x09F5F000, 'vsh/module/osk_plugin.prx'),
    (0x09F79000, 'vsh/module/auth_plugin.prx'), (0x09F7BE00, 'vsh/module/netconf_plugin.prx'),
    (0x09FA3E00, 'kd/pspnet_upnp.prx'), (0x08C04300, 'kd/pspnet_wispr.prx'),
    (0x08C04300, 'vsh/module/netconf_plugin_auto_bfl.prx'), (0x08C04300, 'vsh/module/netconf_plugin_auto_nec.prx'),
    # Coming from RSS Channel or Internet Radio, the network pools are already at the start of that partition.
    (0x0844B000, 'vsh/module/libwww.prx'), (0x08470800, 'vsh/module/libwww.prx'),
    # Remote Play runs above psn_plugin; a card with videos brings the network libraries up before the player.
    (0x08813200, 'vsh/module/premo_plugin.prx'), (0x09E37300, 'vsh/module/msvideo_main_plugin.prx'),
    (0x0896A700, 'vsh/module/mcore.prx'),
)
# What only the PSP Go's XMB opens: the clock and calendar of the closed console and the Bluetooth settings.
VSH_661_05G = (
    (0x0A267300, 'vsh/module/slide_plugin.prx'),
    (0x08805000, 'vsh/module/bluetooth_plugin.prx'),
    # The slide plugin and the larger Bluetooth connection list move what comes after them.
    (0x0A720C00, 'kd/pspnet_upnp.prx'), (0x082CF900, 'kd/usbstoreflash.prx'),
)
VSH_BOOT_COUNT = 1 + [path for _, path in VSH_661_01G].index('vsh/module/vshmain.prx')


def vsh_modules(model='psp-1000'):
    """The direct-startup modules of a console: the _NNg variants and, with more memory, the bases differ."""
    if model == 'psp-1000':
        return VSH_661_01G
    # With 64 MiB the XMB's volatile partition moves from 0x08400000 to 0x0B800000 and its user partition ends
    # there instead of at 0x0A000000 (sysmem+0x119a8), so what loads at the high end moves with it.
    def placed(base):
        return base + (0x03400000 if 0x08400000 <= base < 0x08800000 else 0x01800000 if base >= 0x09000000 else 0)
    modules = tuple((placed(base), path.replace('_01g.', f'_{MODELS[model]}.')) for base, path in VSH_661_01G)
    if model != 'psp-go':
        return modules
    # The PSP Go's update has the same files except its _05g drivers and what follows from its hardware.
    return tuple((base, path.replace('netconf_plugin.', 'netconf_bt_plugin.')) for base, path in modules) + VSH_661_05G


# Modules the original utility.prx loads itself during a game's savedata request (A12/A16). It locks the
# volatile partition (0x08400000, 4 MiB), where the firmware's allocations are 256-byte blocks: the automatic
# dialog, or PAF followed by its two work pools (0x230000 and 0x30000 bytes) and then, in request order, the
# dialog modules, all placed low; the dialog's thread stacks come from the top. Any overlap stops the session.
GAME_SAVEDATA_661_01G = (
    (0x08400000, 'vsh/module/savedata_auto_dialog.prx'),
    (0x08400000, 'vsh/module/pafmini.prx'),
    (0x08762C00, 'vsh/module/common_gui.prx'),
    (0x08769F00, 'vsh/module/common_util.prx'),
    (0x0876E200, 'vsh/module/dialogmain.prx'),
    (0x08778400, 'vsh/module/savedata_utility.prx'),
)


# vshmain reads flash0:/vsh/etc/index_<model>.dat through mesg_led's sceResmgr_9DC14891: a container
# (tag at +0xD0, plaintext size at +0xB0) whose KIRK decryption needs console key material.
# A plaintext the user decrypted elsewhere is imported against it (the container stays untouched) and
# takes priority. Maintainer decision (2026-12-14): otherwise the same installation's version.txt is the
# provisional plaintext, on historical evidence that index.dat encrypts version.txt (uOFW psp_doc p. 196),
# when tag, model, release, the declared size and the line structure agree; byte equality for 6.61 is not
# certified until a pin in INDEX_VERSION_TXT records it.
VSH_RELEASE, INDEX_TAGS = '6.61', {'01g': 0x0B2B90F0, '02g': 0x0B2B91F0, '03g': 0x0B2B92F0, '05g': 0x0B2B93F0,
                           '11g': 0x0B2B92F0}  # mesg_led_11g is mesg_led_03g
INDEX_VERSION_TXT = {}  # (model, container sha256) -> sha256 of the plaintext proven equal to version.txt
INDEX_FIELDS = ('release', 'build', 'system', 'vsh', 'target')


def flash_files(root):
    """flash0 files and the flash1 skeleton (empty folders included) that a new console starts from."""
    return {path.relative_to(root).as_posix(): sha_file(path) if path.is_file() else None
            for partition in ('F0', 'F1') for path in sorted((root / partition).rglob('*'))}


def flash_models(flash):
    """The implemented models a flash0 starts: the PSP Go has its own update package, the others share one."""
    return [model for model, generation in MODELS.items()
            if (flash / f'vsh/etc/index_{generation}.dat').is_file()]


def check_flash(flash):
    """The files the boot of each model of the package and its savedata dialog map, in the release the runtime implements."""
    models = flash_models(flash)
    if not models:
        raise ValueError('The system software belongs to no implemented model')
    for relative in sorted({path for model in models for _, path in vsh_modules(model) + GAME_SAVEDATA_661_01G}):
        path = flash / relative
        if not path.is_file():
            raise ValueError(f'The system software has no {relative}')
        with path.open('rb') as stream:
            if stream.read(4) != b'\x7fELF':
                raise ValueError(f'{relative} was not prepared')
    if any(vsh_index(flash, model) is None for model in models):
        raise ValueError('The system index does not match version.txt')


def install_firmware(package):
    """flash0 of the user's 6.61 update package (flash1 beside it), extracted once per profile and verified on reuse."""
    package = package.resolve(strict=True)
    record = identify(package)
    if record['kind'] != 'firmware':
        raise ValueError('Expected the PSP 6.61 update file (EBOOT.PBP)')
    if record['status'] != 'ready':
        raise ValueError(f"PSP update {record['sfo'].get('UPDATER_VER', '?')} is not supported: use the 6.61 update")
    root = LOCAL / 'firmware'
    target = root / record['sha256']
    receipt = target / 'firmware.json'
    if receipt.is_file():
        stored = read_json(receipt)
        if stored.get('source_sha256') == record['sha256'] and stored.get('files') == flash_files(target):
            print('Reusing verified PSP system software:', target / 'F0', flush=True)
            return target / 'F0'
    tool = require_decryption_tool()
    step('Installing the PSP system software')
    root.mkdir(parents=True, exist_ok=True)
    # Relative ASCII arguments also work when the user's data directory contains Unicode.
    with temporary_folder(prefix='install-', dir=root) as temporary:
        work = Path(temporary)
        shutil.copyfile(package, work / 'update.pbp')
        if sha_file(work / 'update.pbp') != record['sha256']:
            raise ValueError('The PSP update changed during installation')
        result = execute([str(tool), '-A', '-O', 'out', 'update.pbp'], cwd=work,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
        if result.returncode or not all((work / 'out' / name).is_dir() for name in ('F0', 'F1')):
            raise ValueError('The PSP update could not be extracted')
        check_flash(work / 'out/F0')
        ready = work / 'ready'
        ready.mkdir()
        for name in ('F0', 'F1'):
            replace(work / 'out' / name, ready / name)
        write_json(ready / 'firmware.json', dict(
            schema_version=1, release=VSH_RELEASE, source_sha256=record['sha256'],
            tool='John-K/pspdecrypt 1.0', tool_sha256=sha_file(tool), files=flash_files(ready)))
        if target.exists():
            # Never overwrite an altered or manually supplied folder; keep it beside the new installation.
            replace(target, root / f"{record['sha256']}.previous-{uuid.uuid4().hex[:8]}")
        replace(ready, target)
    print('Installed PSP system software:', target / 'F0', flush=True)
    return target / 'F0'


def system_flash(source):
    """An extracted flash0 folder as given, or the one an update package installs."""
    return install_firmware(source) if source.is_file() else source


def index_container(flash, model='psp-1000'):
    path = flash / 'vsh/etc' / f'index_{MODELS[model]}.dat'
    data = path.read_bytes()
    if len(data) < 0x160 or int.from_bytes(data[0xD0:0xD4], 'little') != INDEX_TAGS[MODELS[model]]:
        raise ValueError(f'{path.name} is not the mesg_led index container')
    size = int.from_bytes(data[0xB0:0xB4], 'little')
    if not 0 < size <= len(data) - 0x150:
        raise ValueError(f'{path.name} declares an invalid plaintext size')
    return path, hashlib.sha256(data).hexdigest(), size


def index_fields(text):
    """vshmain splits the index at '\\n' into lines and each line at ':' into fields."""
    if not text.endswith(b'\n') or any(b < 0x20 and b != 0x0A or b > 0x7E for b in text):
        raise ValueError('Index text is not newline-terminated printable ASCII')
    fields = {}
    for line in text[:-1].split(b'\n'):
        parts = line.split(b':')
        name = parts[0].decode()
        if len(parts) < 2 or not parts[1] or name not in INDEX_FIELDS or name in fields:
            raise ValueError('Unexpected index line: ' + line.decode())
        fields[name] = parts[1:]
    if tuple(fields) != INDEX_FIELDS:
        raise ValueError('Index lines differ from ' + ', '.join(INDEX_FIELDS))
    return fields


def import_index(flash, source, model='psp-1000'):
    container, digest, size = index_container(flash, model)
    if source.name.lower() != container.name.lower():
        raise ValueError(f'Decrypted index must be {container.name} for {model}')
    text, version = source.read_bytes(), (flash / 'vsh/etc/version.txt').read_bytes()
    if len(text) != size:
        raise ValueError(f'Decrypted index has {len(text)} bytes; the container declares {size}')
    if index_fields(text)['release'][0] != VSH_RELEASE.encode() or index_fields(version)['release'][0] != VSH_RELEASE.encode():
        raise ValueError(f'Decrypted index or version.txt is not release {VSH_RELEASE}')
    root = LOCAL / 'firmware-index' / digest
    root.mkdir(parents=True, exist_ok=True)
    pending = root / (container.name + '.pending')
    pending.write_bytes(text)
    replace(pending, root / container.name)
    equal = text == version
    write_json(root / 'receipt.json', dict(
        model=MODELS[model], release=VSH_RELEASE, container=container.name, container_sha256=digest,
        tag=f'0x{INDEX_TAGS[MODELS[model]]:08X}',
        plaintext_size=size, plaintext_sha256=hashlib.sha256(text).hexdigest(),
        version_txt_sha256=hashlib.sha256(version).hexdigest(), version_txt_equal=equal))
    print(f'Imported decrypted {container.name}: {size} bytes, sha256 {hashlib.sha256(text).hexdigest()}', flush=True)
    print('version.txt is byte-identical' if equal else 'version.txt differs from the decrypted index', flush=True)


def vsh_index(flash, model='psp-1000'):
    """The (container, plaintext, basis) triple for the runtime's sceResmgr, or None."""
    container, digest, size = index_container(flash, model)
    root = LOCAL / 'firmware-index' / digest
    if (root / 'receipt.json').is_file():
        receipt, text = read_json(root / 'receipt.json'), root / container.name
        if (receipt.get('model'), receipt.get('release'), receipt.get('container_sha256')) != (MODELS[model], VSH_RELEASE, digest) \
                or receipt.get('plaintext_size') != size or sha_file(text) != receipt.get('plaintext_sha256'):
            raise ValueError('Imported index does not match its receipt')
        return container, text, 'imported'
    version, proven = flash / 'vsh/etc/version.txt', INDEX_VERSION_TXT.get((MODELS[model], digest))
    if not version.is_file() or version.stat().st_size != size:
        return None
    if proven:
        return (container, version, 'certified') if sha_file(version) == proven else None
    if index_fields(version.read_bytes())['release'][0] != VSH_RELEASE.encode():
        raise ValueError(f'version.txt is not release {VSH_RELEASE}')
    return container, version, 'provisional version.txt'


# IdStorage: the user's own PSP leaves (512 bytes per key), read-only from the user's dump and kept with
# the one logical console they were imported into, never in Git or releases. idstorage.prx mirrors keys
# 0x100-0x11F at 0x120-0x13F. chkreg reads keys 0x102-0x106, each leaf falling back to its copy, and
# takes the UMD region table at +0xB0 of them, accepting it only when a (1, 0) or (1, 0x70000000) pair
# appears among its 256 (code, flags) pairs; key 0x100 holds the certificate only chkreg's KIRK 0x12
# paths read.
IDSTORAGE_LEAF, IDSTORAGE_INDEX, IDSTORAGE_REGION_TABLE = 0x200, 0x200, 0xB0
# A logical console without an original IdStorage is created with a region (chkreg's UMD region table
# only, built by the runtime; see DeviceServices::configure_region). The region belongs to the console,
# never to the inserted disc, and stays fixed like a retail console's.
CONSOLE_REGIONS = {'us': 'North America', 'none': 'no IdStorage'}
IDSTORAGE_NAME = re.compile(r'(?:0x)?([0-9a-fA-F]{1,4})(?:\.bin)?')


def idstorage_leaves(source):
    """The validated {key: leaf} of an IdStorage dump directory (one file per key)."""
    if not source.is_dir():
        raise ValueError('IdStorage source must be a directory of leaves')
    leaves = {}
    for path in sorted(source.iterdir()):
        match = IDSTORAGE_NAME.fullmatch(path.name)
        if not path.is_file() or not match:
            raise ValueError(f'Unexpected IdStorage entry: {path.name}')
        key = int(match[1], 16)
        if key > 0xFFEF:
            raise ValueError(f'IdStorage key 0x{key:04X} is outside the index range')
        if key in leaves:
            raise ValueError(f'Duplicate IdStorage key 0x{key:04X}')
        data = path.read_bytes()
        if len(data) != IDSTORAGE_LEAF:
            raise ValueError(f'IdStorage leaf 0x{key:04X} has {len(data)} bytes, not {IDSTORAGE_LEAF}')
        leaves[key] = data
    if not leaves or len(leaves) > IDSTORAGE_INDEX:
        raise ValueError('IdStorage must hold between 1 and 512 keys')
    for key in range(0x100, 0x120):
        if key in leaves and key + 0x20 in leaves and leaves[key] != leaves[key + 0x20]:
            raise ValueError(f'IdStorage leaf 0x{key:04X} differs from its copy 0x{key + 0x20:04X}')
    region = [leaves.get(key, leaves.get(key + 0x20)) for key in range(0x102, 0x107)]
    if any(region):
        if not all(region):
            raise ValueError('Incomplete IdStorage region table (keys 0x102-0x106 or their copies)')
        pairs = struct.iter_unpack('<II', b''.join(region)[IDSTORAGE_REGION_TABLE:IDSTORAGE_REGION_TABLE + 256 * 8])
        if not any(code == 1 and flags in (0, 0x70000000) for code, flags in pairs):
            raise ValueError('IdStorage region table has no end pair chkreg accepts')
    return leaves


def idstorage_manifest(leaves):
    hashes = {f'{key:04X}': hashlib.sha256(data).hexdigest() for key, data in sorted(leaves.items())}
    return dict(leaf_size=IDSTORAGE_LEAF, leaves=hashes, set_sha256=sha_text(hashes))


def console_idstorage(console):
    """The verified IdStorage directory of a logical console, or None when it has none."""
    root = console / 'idstorage'
    if not root.exists():
        return None
    manifest = read_json(root / 'manifest.json')
    files = {path.name for path in root.iterdir()} - {'manifest.json'}
    if files != {f'{key}.bin' for key in manifest['leaves']} or manifest != idstorage_manifest(
            {int(key, 16): (root / f'{key}.bin').read_bytes() for key in manifest['leaves']}):
        raise ValueError('Console IdStorage does not match its manifest')
    return root


def console_settings(console, region, model='psp-1000'):
    """The logical console's persistent settings; a region is chosen once, when the console is created."""
    path = console / 'console.json'
    settings = read_json(path) if path.exists() else None
    if settings is None:
        settings = dict(model=MODELS[model], region=region or 'us')
        if settings['region'] not in CONSOLE_REGIONS:
            raise ValueError(f'Unknown console region: {settings["region"]}')
        write_json(path, settings)
    elif settings.get('model') != MODELS[model] or settings.get('region') not in CONSOLE_REGIONS:
        raise ValueError('Invalid console settings')
    elif region and region != settings['region']:
        raise ValueError(f'This logical console was created with region {settings["region"]}; use another console state')
    return settings


def import_idstorage(console, source):
    """Copy a validated dump into the console; a console never takes another console's IdStorage."""
    leaves = idstorage_leaves(source)
    manifest = idstorage_manifest(leaves)
    if console_idstorage(console):
        if read_json(console / 'idstorage' / 'manifest.json')['set_sha256'] != manifest['set_sha256']:
            raise ValueError('This logical console already holds a different IdStorage; use another console state')
    else:
        pending = Path(tempfile.mkdtemp(dir=console, prefix='idstorage-'))
        try:
            for key, data in leaves.items():
                (pending / f'{key:04X}.bin').write_bytes(data)
            write_json(pending / 'manifest.json', manifest)
            replace(pending, console / 'idstorage')
        except BaseException:
            shutil.rmtree(pending, ignore_errors=True)
            raise
    # Only structure, never leaf contents, hashes or identifiers.
    region = 'present' if any(key in leaves or key + 0x20 in leaves for key in range(0x102, 0x107)) else 'absent'
    certificate = 'present' if 0x100 in leaves or 0x120 in leaves else 'absent'
    print(f'IdStorage imported: {len(leaves)} leaves; region table {region}; certificate leaf {certificate}', flush=True)


GAME_LOAD_BASE = 0x08804000


def umd_game(iso, *, prepare=False):
    """The imported boot module of an original UMD, for the LoadExec the original VSH performs."""
    digest = sha_file(iso)
    path = LOCAL / 'catalog' / (digest + '.json')
    record = read_json(path) if path.is_file() else None
    if record is not None and record.get('sha256') != digest:
        raise ValueError('The UMD catalog belongs to a different image')
    if record is None or record['module']['path'] == DIRECT_EXECUTABLE:
        if not prepare:
            if record is None:
                raise MissingPrx('Import this UMD first or prepare its menu executable')
            raise MissingPrx('Only BOOT.BIN is prepared. The PSP menu requires a verified EBOOT.BIN')
        record = import_content(iso, umd_digest=digest)
    module = record['module']
    if module['path'] != UMD_EXECUTABLE or sha_file(Path(module['local_path'])) != module['sha256']:
        raise ValueError('The imported UMD boot module no longer verifies; import the UMD again')
    # The disc holds the original module; an encrypted one was decrypted offline into local_path.
    return Path(module['local_path']), module.get('preparation', {}).get('source_sha256', module['sha256'])


class MissingPrx(ValueError):
    """Only a cache miss, never a running session failure, may trigger a build."""
    variant = False  # the missing module is the selected model's own _NNg driver


def start_prepared_vsh(args):
    from copy import copy
    try:
        prepare_prxs(args)
    except MissingPrx as missing:
        # A disc prepared under another model only lacks the firmware modules that differ between them.
        if args.umd and not missing.variant:
            raise MissingPrx('Prepare the disc before inserting it') from None
        print('Stage: Preparing PSP', flush=True)
        prepare = copy(args)
        prepare.command = 'prepare-prx'
        prepare.start_vsh = False
        prepare.console_state = False
        prepare.umd = None
        prepare_prxs(prepare)
        print('Stage: Verifying XMB modules', flush=True)
        prepare_prxs(args)


def generate_prx_inputs(generator, jobs, parallelism):
    """Generate independent modules before any CMake build or receipt publication."""
    from concurrent.futures import ThreadPoolExecutor
    builds = prior_prx_builds() if any(binary.is_file() for _, _, _, binary in jobs) else None

    def generate(job):
        identity, source, target, binary = job
        base = identity['base']
        root = prx_cache(identity)
        root.mkdir(parents=True, exist_ok=True)
        with temporary_folder(dir=root) as stage:
            # MSVC skips /O2 for functions as large as 16 KiB units (C4883); 4 KiB units stay optimized.
            unit = '0x1000' if identity['optimization'] == 'release' else '0x4000'
            run([generator, source, '--auto', stage, base, unit])
            report = read_json(Path(stage) / 'auto_codegen_report.json')
            if report['source_sha256'] != identity['source'] or report['load_base'] != base:
                raise ValueError('PRX code generation identity mismatch')
            generated = matching_prx_sources(identity, binary, Path(stage), builds)
            if generated is None:
                generated = root / 'generated'
                sync_generated(Path(stage), generated)
            else:
                print('Reusing identical PRX build inputs:', source)
        return identity, target, generated

    # Dispatch large images first. The original mapping order stays in requests.
    jobs.sort(key=lambda job: job[1].stat().st_size, reverse=True)
    with ThreadPoolExecutor(max_workers=min(parallelism, len(jobs))) as pool:
        return list(pool.map(generate, jobs))


def run_modules(command, modules, **kw):
    """Run psp-aot-check with its modules in a file: the whole XMB set exceeds a Windows command line."""
    with temporary_folder(dir=LOCAL) as folder:
        listing = Path(folder) / 'modules.txt'
        listing.write_bytes(''.join(field + '\n' for field in modules).encode())
        run([*command, '--modules', listing], **kw)


def prepare_prxs(args):
    """Prepare relocatable images by source and base, independently of any game."""
    cmake = shutil.which('cmake')
    checking = args.command == 'check-prx'
    if not checking and (not cmake or not shutil.which('ninja')):
        raise ValueError('PRX preparation needs CMake and Ninja')
    sources = [(args.load_base, args.content)] + [(int(base, 0), Path(path)) for base, path in args.prx]
    # Only XMB plugins that never coexist may share a base; the boot images and explicit --prx mappings may not.
    exclusive = sources[:VSH_BOOT_COUNT] if args.vsh_set else sources
    if len({base for base, _ in exclusive}) != len(exclusive) or len(set(sources)) != len(sources):
        raise ValueError('Duplicate PRX mapping')
    # The game is a separate boot (LoadExec), so its user-partition base never coexists with the VSH images.
    game = umd_game(args.umd, prepare=not checking) if args.umd else None
    # A game started from the XMB also gets the firmware its savedata requests load, at the game boot's bases.
    savedata = [(base, args.vsh_flash / path) for base, path in GAME_SAVEDATA_661_01G] if game and args.vsh_set else []
    sources += savedata
    if game:
        sources.append((GAME_LOAD_BASE, game[0]))
    for base, source in sources:
        if base & 255 or not 0x08000000 <= base < (0x0A000000 if args.model == 'psp-1000' else 0x0C000000):
            raise ValueError('Invalid PRX base')
        with source.open('rb') as f:
            header = f.read(18)
            if header[:4] != b'\x7fELF' or header[16:] != b'\xa0\xff' or source.stat().st_size > MODULE_LIMIT:
                raise ValueError('Expected an offline ELF PRX image')
    config = [cmake, '-S', ROOT, '-B', BUILD, *package_achievement_args(), '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
              '-DPSP_NATIVE_LAUNCHER=OFF', '-DPSP_NATIVE_SHARED_AOT=ON', '-DPSP_NATIVE_AOT_DIR=',
              '-DPSP_NATIVE_REUSE_PREPARED_LIBRARY=OFF']
    if not checking:
        require_tools()
        config += compiler_args()
        leave_older_package()
        run(config + ['-DPSP_NATIVE_PRX_DIRS='])
        build(cmake, args.jobs, 'psp_recomp', 'psp-aot-check')
    generator = BUILD / 'external/psprecomp' / ('psp_recomp' + EXE)
    if checking and getattr(args, 'prepare_missing', False) and not (generator.is_file() and (BUILD / 'prx-abi.txt').is_file() and
                         (BUILD / ('psp-aot-check' + EXE)).is_file()):
        raise MissingPrx('Missing PRX tools, run prepare-prx offline')
    core_id, prefix, extension = (BUILD / 'prx-abi.txt').read_text().split('|')
    common = dict(abi=1, version=VERSION, core=core_id, extension=extension,
                  generator=sha_file(generator), entry=sha_file(ROOT / 'src/aot_entry.cpp'),
                  build=sha_file(ROOT / 'CMakeLists.txt'), fp_model=FP_MODEL, configuration='Release')
    # As for a main module, auto prefers verified Release code and prepares Diagnostic code when cold.
    modes = ('release', 'diagnostic') if args.optimization == 'auto' else (args.optimization,)
    requests, missing = [], {}
    for address, source in sources:
        base = f'0x{address:08X}'
        source_sha = sha_file(source)
        identity = next((i for i in (dict(common, source=source_sha, base=base, optimization=m) for m in modes)
                         if verified_prx(i)), None)
        if identity:
            requests.append((source.resolve(), identity))
            print('Reusing verified PRX:', source, f"({identity['optimization']})")
            continue
        identity = dict(common, source=source_sha, base=base, optimization=modes[-1])
        requests.append((source.resolve(), identity))
        if checking:
            error = MissingPrx(f'Missing or stale PRX cache for {source}, run prepare-prx offline')
            error.variant = re.search(r'_\d\dg$', source.stem) is not None
            raise error
        target = 'prx_' + identity['source'] + '_' + base
        missing[target] = (identity, source.resolve(), target, BUILD / (prefix + target + extension))
    pending = generate_prx_inputs(generator, list(missing.values()), args.jobs) if missing else []
    candidates = {}
    for mode in sorted({i['optimization'] for i, _, _ in pending}):
        group = [item for item in pending if item[0]['optimization'] == mode]
        dirs = ';'.join(path.as_posix() for _, _, path in group)
        run(config + ['-DPSP_NATIVE_PRX_DIRS=' + dirs, '-DPSP_NATIVE_PRX_OPTIMIZATION=' + mode])
        build(cmake, args.jobs, *(target for _, target, _ in group))
        for identity, target, _ in group:
            root = prx_cache(identity)
            binary = BUILD / (prefix + target + extension)
            digest = sha_file(binary)
            with temporary_folder(dir=root) as stage:
                copy = Path(stage) / binary.name
                shutil.copyfile(binary, copy)
                if sha_file(copy) != digest:
                    raise ValueError('PRX changed during publication')
                replace(copy, root / (digest + extension))
            candidates[root] = (root / (digest + extension), digest)
    command, modules = [BUILD / ('psp-aot-check' + EXE)], []
    game_env = {}
    if game:
        source, identity = requests.pop()
        artifact = candidates.get(prx_cache(identity)) or verified_prx(identity)
        if not artifact or sha_file(source) != identity['source']:
            raise ValueError('Unverified game module before mapping')
        game_env = dict(PSP_NATIVE_VSH_GAME='|'.join([str(source), str(artifact[0]), identity['source'], artifact[1],
                                                      identity['base'], game[1]]))
        firmware = []
        for source, identity in requests[len(requests) - len(savedata):]:
            artifact = candidates.get(prx_cache(identity)) or verified_prx(identity)
            if not artifact or sha_file(source) != identity['source']:
                raise ValueError('Unverified savedata firmware before mapping')
            firmware.append('|'.join([str(source), str(artifact[0]), identity['source'], artifact[1], identity['base']]))
        del requests[len(requests) - len(savedata):]
        if firmware:
            game_env['PSP_NATIVE_VSH_SAVEDATA'] = ';'.join(firmware)
    if args.start_vsh:
        # Boot images end with vshmain (btcnf VSH order); later --prx images are
        # plugins that the original firmware loads itself through ModuleMgr.
        names = [source.name.lower() for source, _ in requests]
        if names.count('vshmain.prx') != 1:
            raise ValueError('Direct VSH startup needs exactly one vshmain.prx')
        command.extend(['--start-vsh', str(names.index('vshmain.prx') + 1)])
    elif args.vsh_set:
        # The boot images stay resident together; each plugin then registers and retires alone.
        command.extend(['--resident', str(VSH_BOOT_COUNT)])
    elif args.start_prxs or args.cycle_prxs:
        command.extend(['--cycle' if args.cycle_prxs else '--start', str(len(requests))])
    if args.guest:
        receipt = read_json(args.guest / 'receipt.json')
        command.extend(['--guest', args.guest / 'module.elf', receipt['source_module_sha256'], receipt['load_base']])
    if args.savedata_catalog:
        catalog = read_json(args.savedata_catalog)
        if catalog['module']['sha256'] != receipt['source_module_sha256']:
            raise ValueError('Savedata catalog does not match mapped ELF')
        if catalog['kind'] != 'game' or catalog['container'] != 'iso9660' or sha_file(Path(catalog['path'])) != catalog['sha256']:
            raise ValueError('Savedata probe requires the verified original UMD image')
        sfo = catalog['sfo']
        command[1:1] = ['--savedata', '1']
        command.extend(['--sfo', sfo['DISC_ID'], str(sfo['PARENTAL_LEVEL']), sfo['PSP_SYSTEM_VER'],
                        sfo.get('GAMEDATA_ID', ''), sfo.get('APP_VER', ''), str(sfo['BOOTABLE']),
                        str(sfo.get('OPNSSMP_VER', 0)), catalog['path']])
        stick_index = len(command)
    for source, identity in requests:
        artifact = candidates.get(prx_cache(identity)) or verified_prx(identity)
        if not artifact or sha_file(source) != identity['source']:
            raise ValueError('Unverified PRX before mapping')
        binary, digest = artifact
        modules.extend([str(source), str(binary), identity['source'], digest, identity['base']])
    if args.savedata_catalog:
        with temporary_folder(dir=LOCAL) as stick:
            command.insert(stick_index, stick)
            if args.savedata_roundtrip:
                env = dict(os.environ, PSP_NATIVE_MODEL=args.model, PSP_NATIVE_PROBE_STICK=str(Path(stick).resolve()))
                for operation in ('--list-save', '--list-load'):
                    run_modules([command[0], operation, *command[2:]], modules, env=env)
                    slot = Path(stick) / 'PSP' / 'SAVEDATA' / (sfo['DISC_ID'] + '00')
                    param, payload = slot / 'PARAM.SFO', slot / 'DATA.BIN'
                    if not (0 < param.stat().st_size <= SFO_LIMIT and payload.stat().st_size > 0):
                        raise ValueError('Missing savedata metadata or payload')
                    metadata = parse_sfo(param.read_bytes())
                    if metadata.get('SAVEDATA_DIRECTORY') != slot.name:
                        raise ValueError('Savedata directory mismatch')
                    hashes = sha_file(param), sha_file(payload)
                    if operation == '--list-save':
                        saved = hashes
                        print('Savedata slot published', flush=True)
                    elif hashes != saved:
                        raise ValueError('LISTLOAD modified the savedata files')
                    else:
                        print('Savedata roundtrip verified in a fresh process', flush=True)
            else:
                run_modules(command, modules, env=dict(os.environ, PSP_NATIVE_MODEL=args.model))
    elif args.start_vsh:
        print('Stage: Starting PSP', flush=True)
        # A game started from the XMB renders like a direct session: same GE execution, raster lanes and memory.
        env = session_environment(args)
        # A previous session must never supply the new drive or its executable.
        env.pop('PSP_NATIVE_VSH_GAME', None)
        env.pop('PSP_NATIVE_VSH_SAVEDATA', None)
        env.pop('PSP_NATIVE_VSH_UMD', None)
        env.update(game_env)
        if getattr(args, 'vsh_flash', None) and (index := vsh_index(args.vsh_flash, args.model)):
            env.update(PSP_NATIVE_VSH_INDEX_CONTAINER=str(index[0].resolve()), PSP_NATIVE_VSH_INDEX_TEXT=str(index[1].resolve()))
            print(f'VSH index plaintext ({index[2]}):', index[1], flush=True)
        disc = args.umd
        if disc:
            env.update(PSP_NATIVE_VSH_UMD=str(disc.resolve()))
            print('UMD inserted:', disc.name, flush=True)
        if args.console_state:
            # One console keeps its flash1 (registry, themes), memory stick and IdStorage across boots.
            console = LOCAL / 'state' / ('console' if args.model == 'psp-1000' else 'console-' + args.model)
            console.mkdir(parents=True, exist_ok=True)
            if args.import_idstorage:
                import_idstorage(console, args.import_idstorage)
            settings = console_settings(console, args.console_region, args.model)
            if idstorage := console_idstorage(console):
                # The user's own factory IdStorage replaces the regional configuration; they never mix.
                env.update(PSP_NATIVE_IDSTORAGE=str(idstorage.resolve()))
                print('Console IdStorage: imported', flush=True)
            elif settings['region'] != 'none':
                env.update(PSP_NATIVE_CONSOLE_REGION=settings['region'])
                print('Console IdStorage: regional configuration,', CONSOLE_REGIONS[settings['region']], flush=True)
            else:
                print('Console IdStorage: absent', flush=True)
            command.insert(3, console)
            with session_stop():
                run_modules(command, modules, env=env)
        else:
            region = args.console_region or 'us'
            if region == 'none':
                print('Console IdStorage: absent', flush=True)
            else:
                env.update(PSP_NATIVE_CONSOLE_REGION=region)
                print('Console IdStorage: regional configuration,', CONSOLE_REGIONS[region], flush=True)
            with temporary_folder(dir=LOCAL) as stick:
                command.insert(3, stick)
                with session_stop():
                    run_modules(command, modules, env=env)
    else:
        run_modules(command, modules, env=dict(os.environ, PSP_NATIVE_MODEL=args.model, **game_env))
    # Publish only after the host accepts the ABI, mappings and registration.
    for identity, _, _ in pending:
        root = prx_cache(identity)
        write_json(root / 'receipt.json', dict(identity=identity, artifact_sha256=candidates[root][1]))


NO_DRIVE = 'The PSP Go has no UMD drive; choose another model for a disc'


def route_disc(args):
    """Use the same original console profile for CLI ISO and launcher requests."""
    global LOCAL, BUILD
    if args.command not in ('prepare', 'play') or args.content.suffix.lower() != '.iso':
        if args.flash0:
            raise ValueError('--flash0 requires prepare or play with an ISO')
        return
    if args.umd or args.vsh_set or args.prx or args.guest or args.start_vsh or args.prepare_missing:
        raise ValueError('Use one ISO and the original menu for disc sessions')
    if args.model == 'psp-go':
        raise ValueError(NO_DRIVE)
    launcher = LOCAL / 'launcher'
    settings = launcher / 'settings.json'
    configured = read_json(settings).get('xmbFlash') if settings.is_file() else None
    if args.flash0 or configured:
        flash = Path(args.flash0 or configured).resolve(strict=True)
    else:
        library = launcher / 'library.json'
        entries = read_json(library).get('entries', []) if library.is_file() else []
        updates = {e['sha256'] for e in entries if e.get('role') == 'system-update'
                   and e.get('headerTitle') == '6.61' and re.fullmatch('[0-9a-f]{64}', e.get('sha256', ''))}
        profiles = {LOCAL, *(p.parent.parent for p in LOCAL.glob('*/build/prx-abi.txt'))}
        candidates = {p / 'firmware' / h / 'F0' for h in updates for p in profiles}
        matches = [p for p in candidates if p.is_dir() and p.resolve() == p and args.model in flash_models(p) and
                   (p/'vsh/module/vshmain.prx').is_file() and (p/'kd/registry.prx').is_file() and (p.parent/'F1').is_dir()]
        packages = [Path(e['path']) for e in entries if e.get('sha256') in updates and e.get('status') == 'ready'
                    and Path(e.get('path', '')).is_file()]
        if len(matches) != 1 and not packages:
            raise ValueError('Add your PSP 6.61 update (EBOOT.PBP) in Console, or pass it or a flash0 folder with --flash0')
        flash = matches[0] if len(matches) == 1 else packages[0]
    flash = system_flash(flash)
    if not (flash / 'vsh/module/vshmain.prx').is_file() or not (flash / 'kd/registry.prx').is_file():
        raise ValueError('Invalid PSP flash0')
    if not (flash.parent / 'F1').is_dir():
        raise ValueError('This flash0 folder has no flash1 (F1) beside it; use the 6.61 update file instead')
    # Only a direct child of the active data root may supply a profile build.
    if flash.is_relative_to(LOCAL):
        parts = flash.relative_to(LOCAL).parts
        if len(parts) == 4 and parts[1] == 'firmware' and parts[3] == 'F0':
            profile = LOCAL / parts[0]
            if (profile / 'build/prx-abi.txt').is_file():
                LOCAL, BUILD = profile, profile / 'build'
    args.umd, args.content = args.content, flash
    args.vsh_set = True
    args.start_vsh = args.command == 'play'
    args.command = 'check-prx' if args.start_vsh else 'prepare-prx'
    if args.start_vsh:
        if args.seconds is None:
            args.seconds = 0
        if not args.seconds and not args.input_file:
            args.console_state = True


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--version', action='version', version='psp-native ' + VERSION)
    parser.add_argument('command', choices=['identify', 'import', 'install-firmware', 'prepare', 'prepare-prx', 'check-prx', 'play', 'tools'])
    parser.add_argument('--prepare-missing', action='store_true',
                        help='check-prx --vsh-set --start-vsh: prepare missing modules before boot')
    lifecycle = parser.add_mutually_exclusive_group()
    parser.add_argument('--guest', type=Path, help='check-prx: map the ELF of a prepared game without starting it')
    lifecycle.add_argument('--start-prxs', action='store_true', help='check-prx: start in the supplied order')
    lifecycle.add_argument('--start-vsh', action='store_true', help='check-prx: start original flash modules in VSH context with disposable storage')
    lifecycle.add_argument('--cycle-prxs', action='store_true', help='check-prx: start then stop in reverse order')
    lifecycle.add_argument('--savedata-catalog', type=Path,
                           help='check-prx: probe original LISTLOAD initialization with utility.prx first')
    parser.add_argument('--savedata-roundtrip', action='store_true',
                        help='check-prx: verify original LISTSAVE then LISTLOAD on the same temporary stick')
    parser.add_argument('--console-state', action='store_true',
                        help='check-prx --start-vsh: keep flash1 and ms0 in the persistent console state instead of disposable storage')
    parser.add_argument('--umd', type=Path,
                        help='check-prx --start-vsh: insert this original game ISO in the UMD drive')
    parser.add_argument('--console-region', choices=sorted(CONSOLE_REGIONS),
                        help='region of a new logical console without an original IdStorage (default us); fixed once created')
    parser.add_argument('--import-idstorage', type=Path, metavar='DIR',
                        help='check-prx --start-vsh --console-state: import your own PSP\'s IdStorage leaves (one 512-byte file per key) into the console')
    parser.add_argument('--decrypted-index', type=Path,
                        help='prepare-prx --vsh-set: import index_<model>.dat decrypted elsewhere, checked against the flash container')
    parser.add_argument('--vsh-set', action='store_true',
                        help='prepare-prx/check-prx: CONTENT is the 6.61 update (EBOOT.PBP) or an extracted flash0; use the VSH module set')
    parser.add_argument('--prx', nargs=2, action='append', default=[], metavar=('BASE', 'PATH'),
                        help='additional image to validate together with prepare-prx')
    parser.add_argument('content', type=Path, nargs='?', help='ISO, PBP, ELF or PRX file; none for tools')
    parser.add_argument('--optimization', choices=['auto', 'release', 'diagnostic'], default='auto',
                        help='auto prefers verified Release code and uses diagnostic AOT for a cold build')
    parser.add_argument('--load-base', type=lambda v: int(v, 0), default=DEFAULT_LOAD_BASE)
    parser.add_argument('--jobs', type=int, default=None,
                        help='parallel compiler processes (default: one per logical CPU within free memory)')
    parser.add_argument('--model', choices=list(MODELS), default='psp-1000', help='console hardware profile')
    parser.add_argument('--ge', choices=['thread', 'sync'], default='thread', help='GE beside the guest (A6) or synchronous (diagnosis)')
    parser.add_argument('--lanes', default='auto', help='software raster lanes 1-8, or auto')
    parser.add_argument('--raster-memory', choices=['direct', 'checked'], default='direct')
    parser.add_argument('--volume', type=int, help='playback volume 0-100')
    parser.add_argument('--scale', type=int, help='window scale 1-4')
    parser.add_argument('--keymap', default='', help='Name=VK[,Name=VK...] (see src/host_keyboard.hpp)')
    parser.add_argument('--seconds', type=int, help='session limit 0-3600 seconds, 0 is unlimited. Default 20 for --start-vsh, 0 for play')
    parser.add_argument('--captures', action='store_true', help='keep periodic frame captures (diagnostics)')
    parser.add_argument('--input-file', type=Path, help='timed controller automation file (docs/testing.md)')
    parser.add_argument('--flash0', type=Path, help='prepare/play ISO: PSP 6.61 update (EBOOT.PBP) or extracted flash0 directory')
    args = parser.parse_args()
    if (args.command == 'tools') != (args.content is None):
        parser.error('tools takes no file; every other command needs one')
    if args.command == 'tools':
        prepare_tools()
        return 0
    route_disc(args)
    if not args.start_vsh:
        if args.seconds is None:
            args.seconds = 0
        if args.volume is None:
            args.volume = 100
        if args.scale is None:
            args.scale = 2
    if args.vsh_set:
        if args.command not in ('prepare-prx', 'check-prx') or args.prx or not args.content.exists():
            raise ValueError('--vsh-set needs prepare-prx or check-prx with the 6.61 update or a flash0 directory and no --prx')
        flash = args.vsh_flash = system_flash(args.content)
        if (models := flash_models(flash)) and args.model not in models:
            raise ValueError(f"This system software is for {', '.join(models)}, not {args.model}: "
                             'the PSP Go has its own 6.61 update')
        if args.decrypted_index:
            if args.command != 'prepare-prx':
                raise ValueError('--decrypted-index needs prepare-prx')
            import_index(flash, args.decrypted_index, args.model)
        (args.load_base, first), *others = vsh_modules(args.model)
        args.content = flash / first
        args.prx = [(hex(b), str(flash / path)) for b, path in others]
    base = args.load_base
    minimum, limit = (0x08000000, 0x0C000000) if args.command in ('prepare-prx', 'check-prx') else (0x08800000, 0x0A000000)
    if base & 3 or not minimum <= base < limit:
        raise ValueError('Invalid user-module load base')
    if args.jobs is None:
        args.jobs = default_jobs(memory=available_memory())
    if (not 1 <= args.jobs <= 64 or args.volume is not None and not 0 <= args.volume <= 100
            or args.scale is not None and not 1 <= args.scale <= 4
            or args.seconds is not None and not 0 <= args.seconds <= 3600):
        raise ValueError('Invalid --jobs, --volume, --scale or --seconds value')
    if args.lanes != 'auto' and (not args.lanes.isdigit() or not 1 <= int(args.lanes) <= 8):
        raise ValueError('--lanes must be from 1 to 8, or auto')
    if args.keymap and not re.fullmatch(r'[A-Za-z]+=\d{1,3}(,[A-Za-z]+=\d{1,3})*', args.keymap):
        raise ValueError('Invalid --keymap')
    if args.savedata_roundtrip and not args.savedata_catalog:
        raise ValueError('--savedata-roundtrip requires --savedata-catalog')
    if args.savedata_catalog and not args.guest:
        raise ValueError('--savedata-catalog requires --guest')
    if args.start_vsh and args.guest:
        raise ValueError('Direct VSH startup cannot map a game')
    if args.decrypted_index and not args.vsh_set:
        raise ValueError('--decrypted-index requires --vsh-set')
    if args.console_state and not args.start_vsh:
        raise ValueError('--console-state requires --start-vsh')
    if args.import_idstorage and not args.console_state:
        raise ValueError('--import-idstorage requires --start-vsh --console-state')
    if args.console_region and not args.start_vsh:
        raise ValueError('--console-region requires --start-vsh')
    if args.umd and args.model == 'psp-go':
        raise ValueError(NO_DRIVE)
    if args.umd and not ((args.start_vsh or (args.command == 'prepare-prx' and args.vsh_set))
                         and args.umd.is_file() and args.umd.suffix.lower() == '.iso'):
        raise ValueError('--umd requires --start-vsh (or prepare-prx --vsh-set) and an ISO file')
    if (args.start_prxs or args.cycle_prxs or args.start_vsh or args.guest) and args.command != 'check-prx':
        raise ValueError('PRX lifecycle checks require check-prx')
    if args.prepare_missing:
        if not (args.command == 'check-prx' and args.vsh_set and args.start_vsh):
            raise ValueError('--prepare-missing requires check-prx --vsh-set --start-vsh')
        start_prepared_vsh(args)
        return 0
    if args.command in ('prepare-prx', 'check-prx'):
        prepare_prxs(args)
        return 0
    if args.prx:
        raise ValueError('--prx requires prepare-prx or check-prx')
    if args.command == 'identify':
        print(json.dumps(identify(args.content), indent=2))
        return 0
    if args.command == 'install-firmware':
        install_firmware(args.content)
        return 0
    if args.command == 'import':
        import_content(args.content)
        return 0
    if args.command == 'prepare':
        prepare(args)
        return 0
    return play(args)


if __name__ == '__main__':
    if os.name != 'nt':
        signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))  # a cancelled job still removes its partial files
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as error:
        # The program already printed its reason and run() its command line; repeating 90 arguments hides both.
        name = Path(error.cmd[0] if isinstance(error.cmd, list) else error.cmd).stem
        print(f'Blocked: {name} stopped with code {error.returncode}. The reason is above', file=sys.stderr, flush=True)
        sys.exit(1)
    except (ValueError, OSError, subprocess.SubprocessError, KeyError) as error:
        print('Blocked:', error, file=sys.stderr, flush=True)
        sys.exit(1)
