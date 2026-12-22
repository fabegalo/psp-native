"""A release package used as a clean installation: outside the source tree, with its own
tools, a private data folder and only owned test inputs (no game, firmware or key).

Verifies the package, imports and prepares an owned PSP module with the packaged CLI
(analysis, offline Allegrex/VFPU AOT and native compilation with the user's Microsoft C++
compiler, or Clang elsewhere), runs a session, prepares again to check the native library
and session are reused, checks refusals of invalid content and the offline update logic,
optionally drives the packaged launcher offscreen, and verifies the package again to prove
nothing was written inside it.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'tests'))
from verify_package import verify  # noqa: E402
from owned_module import owned_module  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('package', type=Path)
    parser.add_argument('--work', type=Path, help='work folder (default: a new temporary folder)')
    parser.add_argument('--launcher', action='store_true', help='also drive the packaged launcher offscreen')
    args = parser.parse_args()
    package = args.package.resolve()
    if package.is_relative_to(ROOT):
        parser.error('use a package installed outside the source tree')
    manifest = verify(package)
    if args.work:
        args.work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix='psp-package-', dir=args.work))
    data = work / 'data'
    python = package / 'tools/python/python.exe'
    python = [str(python)] if python.exists() else [sys.executable]
    env = dict(os.environ, PSP_NATIVE_DATA_DIR=str(data), PYTHONDONTWRITEBYTECODE='1', PYTHONUTF8='1')
    env.pop('PSP_NATIVE_CONTENT_TOOL', None)
    env['PATH'] = os.pathsep.join([str(package / 'tools/cmake/bin'), str(package / 'tools'), env.get('PATH', '')])
    cli = [*python, str(package / 'scripts/psp.py')]

    def run(*arguments, timeout=3600, code=0):
        result = subprocess.run([*cli, *arguments], cwd=work, env=env, capture_output=True, text=True, timeout=timeout)
        with (work / 'log.txt').open('a', encoding='utf-8') as log:
            log.write(result.stdout + result.stderr)
        if result.returncode != code:
            raise AssertionError(f'{arguments[0]} exited {result.returncode}, expected {code}: {(result.stdout + result.stderr)[-2000:]}')
        return result

    version = 'psp-native ' + manifest['version']
    assert run('--version').stdout.strip() == version
    exe = '.exe' if os.name == 'nt' else ''
    content_tool = subprocess.run([str(package / 'bin' / ('psp-content' + exe)), '--version'], capture_output=True, text=True, timeout=60)
    assert content_tool.stdout.strip() == 'psp-content ' + manifest['version'], content_tool
    content = work / 'content'
    content.mkdir()
    module = content / 'owned.elf'
    module.write_bytes(owned_module())
    assert json.loads(run('identify', str(module)).stdout)['status'] == 'ready'
    run('import', str(module))
    sessions = None
    if manifest['interactive_host']:
        output = run('prepare', str(module)).stdout
        prepared = Path(next(line for line in output.splitlines() if line.startswith('Prepared:')).split(':', 1)[1].strip())
        assert prepared.is_relative_to(data), 'preparation must live in the data folder'
        binary = next((data / 'sessions').glob('*/psp-session' + exe))
        if os.name == 'nt':
            linked = binary.read_bytes()
            assert b'CredReadW' in linked and b'WinHttpOpen' in linked, 'session missing achievements'
            for notice in ('LICENSE-rcheevos.txt', 'LICENSE-native-achievements.txt'):
                assert (binary.parent / notice).read_bytes() == (package / 'tools/achievements' / notice).read_bytes()
        else:
            assert list(binary.parent.glob('libSDL3.*')), 'session missing its SDL 3 library'
        native = subprocess.run([str(binary), '--version'], capture_output=True, text=True, timeout=60)
        assert native.stdout.strip() == version, native
        stamp = binary.stat().st_mtime_ns
        again = run('prepare', str(module)).stdout
        assert 'Reusing verified AOT library' in again and binary.stat().st_mtime_ns == stamp, 'an unchanged preparation rebuilt'
        # The owned module's only thread returns: the session must start and close normally.
        sessions = run('play', str(module), '--seconds', '60', timeout=900).stdout.strip().splitlines()[-1]
        assert sessions.startswith('Session ended:'), sessions
    # Invalid content stops with an explanation and changes nothing.
    (content / 'Blank.iso').write_bytes(bytes(64 * 1024))
    assert 'Blocked:' in run('import', str(content / 'Blank.iso'), code=1).stderr
    (content / 'Text.elf').write_text('not a module', encoding='ascii')
    assert 'Blocked:' in run('import', str(content / 'Text.elf'), code=1).stderr
    releases = work / 'releases.json'
    releases.write_text(json.dumps([{'tag_name': 'v9.0.0', 'html_url': 'https://example.invalid/v9'},
                                    {'tag_name': 'v9.1.0-preview.1'}]), encoding='utf-8')
    for channel, expected in [('stable', '9.0.0'), ('preview', '9.1.0-preview.1')]:
        result = subprocess.run([*python, str(package / 'scripts/update.py'), '--channel', channel, '--releases-json', str(releases)],
                                env=env, capture_output=True, text=True, check=True)
        answer = json.loads(result.stdout)
        assert answer['latest']['version'] == expected and answer['update_available'], answer
    if args.launcher:
        executable = next(p for p in [package / 'psp-native.exe', package / 'psp-native',
                                      package / 'psp-native.app/Contents/MacOS/psp-native'] if p.exists())
        subprocess.run([sys.executable, str(ROOT / 'launcher/tests/make_fixtures.py'), str(work / 'launcher-test')], check=True)
        gui = dict(env, QT_QPA_PLATFORM='offscreen', QT_QUICK_BACKEND='software', PSP_NATIVE_DATA_DIR=str(work / 'launcher-cli'))
        if sys.platform == 'win32':
            gui['QT_QPA_FONTDIR'] = os.path.join(os.environ.get('WINDIR', r'C:\Windows'), 'Fonts')
        for imported in (True, False):
            command = [str(executable), '--automate', '--data-dir', str(work / 'launcher'), '--expect-entries', '5', '--expect-ready', '1']
            if imported:
                command += ['--import', str(work / 'launcher-test/content')]
            result = subprocess.run(command, env=gui, capture_output=True, text=True, timeout=300)
            output = result.stdout + result.stderr
            with (work / 'log.txt').open('a', encoding='utf-8') as log:
                log.write(output)
            assert result.returncode == 0 and 'automation: passed' in output and 'automation: FAIL' not in output, output[-3000:]
    verify(package)  # the package folder stayed read-only in use
    print(json.dumps(dict(package=str(package), version=manifest['version'], platform=manifest['platform'],
                          work=str(work), session=sessions), indent=1))
    shutil.rmtree(data / 'build', ignore_errors=True)  # keep the bounded logs, not the large build


if __name__ == '__main__':
    main()
