"""Select the project's private CMake. Installed packages always work offline."""
import argparse
import json
import os
from pathlib import Path
import platform
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def ensure_cmake(root=ROOT, cache=None):
    system = {'Windows': 'windows', 'Linux': 'linux', 'Darwin': 'macos'}[platform.system()]
    machine = platform.machine().lower()
    arch = {'amd64': 'x64', 'x86_64': 'x64', 'arm64': 'arm64', 'aarch64': 'arm64'}[machine]
    host = f'{system}-{arch}'
    pin = json.loads((root / 'release-tools.lock.json').read_text(encoding='utf-8'))[host]['cmake']
    version = pin['version']
    suffix = '.exe' if os.name == 'nt' else ''
    folder = root / 'tools/cmake'
    if not (root / 'package-manifest.json').exists():
        # Development builds use the same verified archive as packaging, plus CTest.
        from package import stage_cmake, sha
        folder = root / '.local/toolchains' / f'cmake-{version}-{host}'
        receipt = folder / 'receipt.json'
        if not folder.exists():
            folder.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=folder.parent) as scratch:
                stage = Path(scratch)
                stage_cmake(stage, pin, cache or root / '.local/release-cache', development=True)
                tools = stage / 'tools/cmake'
                checks = {name: sha(tools / 'bin' / (name + suffix)) for name in ('cmake', 'ctest')}
                (tools / 'receipt.json').write_text(json.dumps(dict(archive=pin['sha256'], files=checks)), encoding='utf-8')
                tools.rename(folder)
        record = json.loads(receipt.read_text(encoding='utf-8'))
        if record['archive'] != pin['sha256'] or any(
                sha(folder / 'bin' / (name + suffix)) != record['files'][name] for name in ('cmake', 'ctest')):
            raise ValueError(f'CMake cache hash mismatch in {folder}')
    cmake = folder / 'bin' / ('cmake' + suffix)
    modules = folder / 'share' / ('cmake-' + version.rpartition('.')[0]) / 'Modules'
    if not cmake.is_file() or not (modules / 'CMake.cmake').is_file():
        raise ValueError(f'Incomplete CMake {version} in {folder}')
    banner = subprocess.check_output([cmake, '--version'], text=True)
    if banner.splitlines()[0] != 'cmake version ' + version:
        raise ValueError(f'Expected CMake {version} in {folder}')
    return cmake


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--github-path', action='store_true')
    parser.add_argument('--cache', type=Path)
    options = parser.parse_args()
    directory = ensure_cmake(cache=options.cache).parent
    if options.github_path:
        with open(os.environ['GITHUB_PATH'], 'a', encoding='utf-8') as output:
            print(directory, file=output)
    print(directory)
