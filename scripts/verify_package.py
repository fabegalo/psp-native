"""Verify a staged or extracted release package against its package-manifest.json.

Checks the exact file set and SHA-256 of every file, confined links, executable
architectures, the version, the exported PSPRecomp cone, and that no game, firmware,
key, save, capture, cache or AOT translation of a game is present. Python bytecode
caches are ignored.
"""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import struct
import sys

LAUNCHER = 'psp-native'
# Platforms whose sessions ran original software (docs/testing.md); no other inherits it. The release
# manifest records it; publishing needs the complete CI qualification of each platform's package.
EXECUTION_VALIDATED = {'windows-x64', 'linux-x64'}
MACHINES = {'windows-x64': ('pe', 0x8664), 'windows-arm64': ('pe', 0xaa64),
            'linux-x64': ('elf', 62), 'linux-arm64': ('elf', 183),
            'macos-x64': ('macho', 0x01000007), 'macos-arm64': ('macho', 0x0100000c)}
# Disc images, executables and update packages of the PSP, save and capture formats, and
# folders that only hold local user data or generated translations.
FORBIDDEN_SUFFIXES = {'.iso', '.cso', '.zso', '.dax', '.pbp', '.elf', '.prx', '.psar', '.sfo', '.at3', '.pmf',
                      '.bin', '.ppm', '.wav', '.obj', '.lib', '.pdb', '.profdata', '.profraw', '.zst'}
FORBIDDEN_PARTS = {'.local', 'content', '.git', 'aot', 'generated', 'prepared', 'sessions', 'catalog', 'state',
                   'captures', 'ms0', 'savedata', 'runs', 'automation', 'profiles', 'games', 'firmware', 'homebrew'}
REQUIRED = ['VERSION', 'LICENSE', 'THIRD_PARTY_NOTICES.md', 'README.md', 'README.pt-BR.md', 'CMakeLists.txt',
            'deps.lock.json', 'scripts/psp.py', 'scripts/update.py', 'launcher/probe.py',
            'licenses/PSPRecomp-MIT.txt', 'licenses/ATRAC-LGPL-2.1.txt', 'third_party/atrac/atrac.cpp',
            'third_party/minimp3/minimp3.h', 'third_party/minimp3/LICENSE',
            'third_party/aacdec/LICENSE',
            'external/psprecomp/LICENSE', 'external/psprecomp-source.json']


def achievement_archive(target):
    return 'lib/NativeAchievements.lib' if target.startswith('windows-') else 'lib/libNativeAchievements.a'


def achievement_files(target):
    return ('native_achievements.hpp', 'NativeAchievementsConfig.cmake',
            'cmake/NativeAchievementsTargets.cmake', 'cmake/NativeAchievementsTargets-release.cmake',
            achievement_archive(target), 'LICENSE-rcheevos.txt', 'LICENSE-native-achievements.txt')


def verify_achievement_host(path, target, *, launcher=False):
    linked = path.read_bytes()
    if target.startswith('windows-'):
        markers = (b'CredReadW', b'WinHttpOpen')
        write = b'CredWriteW'
    elif target.startswith('macos-'):
        markers = (b'SecItemCopyMatching', b'curl_easy_perform')
        write = b'SecItemAdd'
    else:
        markers = (b'secret_password_lookup_sync', b'libcurl.so.4')
        write = b'secret_password_store_sync'
    if launcher:
        markers += (write, 'AchievementAccount'.encode('utf-16le'))
    if any(marker not in linked for marker in markers):
        raise ValueError(path.name + ' missing RetroAchievements host services')


def verify_achievements(root, target):
    for name in achievement_files(target):
        path = root / 'tools/achievements' / name
        if not path.is_file() or path.is_symlink() or not path.stat().st_size:
            raise ValueError('missing RetroAchievements component: ' + name)
    with (root / 'tools/achievements' / achievement_archive(target)).open('rb') as archive:
        if archive.read(8) != b'!<arch>\n':
            raise ValueError('invalid RetroAchievements archive')
    binary = {'windows': LAUNCHER + '.exe', 'linux': LAUNCHER,
              'macos': LAUNCHER + '.app/Contents/MacOS/' + LAUNCHER}[target.split('-')[0]]
    verify_achievement_host(root / binary, target, launcher=True)


def verify_psprecomp_export(sdk, revision):
    """An exported PSPRecomp cone holds exactly the recorded files, byte for byte, without profiles."""
    sdk = Path(sdk)
    manifest = json.loads((sdk.parent / 'psprecomp-source.json').read_text(encoding='utf-8'))
    if manifest['revision'] != revision:
        raise ValueError('PSPRecomp revision mismatch')
    present = {p.relative_to(sdk).as_posix() for p in sdk.rglob('*')
               if p.is_file() and '__pycache__' not in p.relative_to(sdk).parts}
    if present != set(manifest['files']) or any(name.startswith('profiles/') for name in present):
        raise ValueError('PSPRecomp export contains added, missing or title-profile files')
    for name, digest in manifest['files'].items():
        with (sdk / name).open('rb') as stream:
            if hashlib.file_digest(stream, 'sha256').hexdigest() != digest:
                raise ValueError('PSPRecomp file differs from the export record: ' + name)


def check_binary(path, name, target):
    kind, machine = MACHINES[target]
    with path.open('rb') as stream:
        header = stream.read(64)
        if header[:2] == b'MZ' and len(header) == 64:
            stream.seek(struct.unpack_from('<I', header, 60)[0])
            pe = stream.read(6)
            if kind != 'pe' or pe[:4] != b'PE\0\0' or struct.unpack_from('<H', pe, 4)[0] != machine:
                raise ValueError('Windows binary for another architecture: ' + name)
        elif header[:4] == b'\x7fELF':
            if kind != 'elf' or struct.unpack_from('<H', header, 18)[0] != machine:
                raise ValueError('ELF binary for another platform: ' + name)
        elif header[:4] == b'\xcf\xfa\xed\xfe':
            if kind != 'macho' or struct.unpack_from('<I', header, 4)[0] != machine:
                raise ValueError('Mach-O binary for another platform: ' + name)
        elif header[:4] == b'\xca\xfe\xba\xbe' and kind == 'macho':
            count = struct.unpack_from('>I', header, 4)[0]
            stream.seek(8)
            entries = stream.read(min(count, 16) * 20)
            if machine not in {struct.unpack_from('>I', entries, i * 20)[0] for i in range(len(entries) // 20)}:
                raise ValueError('Universal Mach-O without this platform: ' + name)
        elif kind == 'pe' and path.suffix.lower() in {'.exe', '.dll', '.pyd'}:
            raise ValueError('Invalid Windows binary: ' + name)


def verify_qt(root, manifest):
    pins = json.loads((root / 'release-tools.lock.json').read_bytes())
    lock = json.loads((root / 'scripts/qt.lock.json').read_bytes())
    qt_version = lock['version']
    if manifest.get('qt_version') != qt_version:
        raise ValueError('Qt version differs from the lock')
    target = manifest['platform']
    kit = lock['kits']['macos' if target.startswith('macos-') else target]
    if set(pins['qt_sources']) != set(kit) - {'icu'}:
        raise ValueError('Qt sources differ from the kit modules')
    sources = (root / 'licenses/Qt/SOURCES.txt').read_text(encoding='utf-8')
    for module, entry in pins['qt_sources'].items():
        if (not entry['url'].endswith(f'/{module}-everywhere-src-{qt_version}.tar.xz')
                or f"{entry['url']}\n  sha256 {entry['sha256']}" not in sources
                or not (root / 'licenses/Qt' / module / 'LGPL-3.0-only.txt').is_file()):
            raise ValueError('missing or mismatched Qt source notice or license: ' + module)


def verify(root):
    root = Path(root).resolve()
    manifest = json.loads((root / 'package-manifest.json').read_text(encoding='utf-8'))
    if manifest.get('format') != 1 or manifest.get('platform') not in MACHINES:
        raise ValueError('unsupported package format or platform')
    if (root / 'VERSION').read_text(encoding='utf-8').strip() != manifest['version']:
        raise ValueError('VERSION differs from the package manifest')
    links = manifest.get('links', {})
    expected = set(manifest['files']) | set(links)
    actual = {p.relative_to(root).as_posix() for p in root.rglob('*')
              if (p.is_file() or p.is_symlink()) and '__pycache__' not in p.relative_to(root).parts}
    actual.discard('package-manifest.json')
    if actual != expected:
        raise ValueError('package files differ from the manifest: ' + ', '.join(sorted(actual ^ expected)[:10]))
    for name in REQUIRED:
        if name not in expected:
            raise ValueError('required package file missing: ' + name)
    for name in sorted(expected):
        relative = PurePosixPath(name)
        path = root / name
        if relative.is_absolute() or '..' in relative.parts or not path.resolve().is_relative_to(root):
            raise ValueError('unsafe package path: ' + name)
        lowered = {part.lower() for part in relative.parts[:-1]} | {relative.name.lower()}
        sdk_library = manifest['platform'].startswith('windows-') and name == 'tools/achievements/lib/NativeAchievements.lib'
        if (relative.suffix.lower() in FORBIDDEN_SUFFIXES and not sdk_library) or lowered & FORBIDDEN_PARTS:
            raise ValueError('user content or local data in the package: ' + name)
        if name in links:
            if Path(links[name]).is_absolute() or not path.is_symlink() or str(path.readlink()) != links[name]:
                raise ValueError('package link missing or changed: ' + name)
            continue
        with path.open('rb') as stream:
            if hashlib.file_digest(stream, 'sha256').hexdigest() != manifest['files'][name]:
                raise ValueError('package file changed: ' + name)
        check_binary(path, name, manifest['platform'])
    windows = manifest['platform'].startswith('windows-')
    verify_qt(root, manifest)
    if windows or manifest.get('interactive_host'):
        verify_achievements(root, manifest['platform'])
    if manifest.get('interactive_host'):
        version = manifest['bundled_tools']['cmake']
        required = {'scripts/cmake_tool.py', 'release-tools.lock.json',
                    'tools/cmake/bin/cmake' + ('.exe' if windows else ''),
                    'tools/cmake/share/cmake-' + version.rpartition('.')[0] + '/Modules/CMake.cmake'}
        if not required <= expected:
            raise ValueError('missing the bundled CMake executable or modules')
        pins = json.loads((root / 'release-tools.lock.json').read_text(encoding='utf-8'))
        if version != pins[manifest['platform']]['cmake']['version']:
            raise ValueError('bundled CMake version differs from release-tools.lock.json')
    if not windows and manifest.get('interactive_host') and not {'tools/python/bin/python3', 'tools/cmake/bin/cmake', 'tools/ninja', 'scripts/toolset.py'} <= expected:
        raise ValueError('missing the bundled Python, CMake or Ninja')
    if not windows and manifest.get('interactive_host') and not {'sdl3/include/SDL3/SDL.h', 'sdl3/lib/cmake/SDL3/SDL3Config.cmake',
                                                   'licenses/SDL3/LICENSE.txt'} <= expected:
        raise ValueError('missing SDL 3 for the session window')
    if 'psprecomp_revision' in manifest:
        verify_psprecomp_export(root / 'external/psprecomp', manifest['psprecomp_revision'])
    return manifest


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('package', type=Path)
    try:
        result = verify(parser.parse_args().package)
    except (OSError, ValueError, KeyError) as error:
        print('verify-package: ' + str(error), file=sys.stderr)
        sys.exit(1)
    print(f"verified {len(result['files'])} files: psp-native {result['version']} ({result['platform']})")
