"""Release contracts without games, firmware or network: the version computed from Conventional
Commits, version/channel ordering, the exported PSPRecomp cone check and the package verifier's refusals."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import package  # noqa: E402
import update  # noqa: E402
from verify_package import verify, verify_psprecomp_export, verify_achievements, achievement_files  # noqa: E402


def expect_error(function, text):
    try:
        function()
    except ValueError as error:
        assert text in str(error), error
    else:
        raise AssertionError('expected refusal: ' + text)


def versions():
    # Every consumer computes the version or reads the VERSION that CI or a package wrote; none keeps a number.
    tracked = subprocess.run(['git', '-C', str(ROOT), 'ls-files', 'VERSION'], capture_output=True, text=True, check=True)
    assert not tracked.stdout, 'VERSION is written by CI and packages, never tracked'
    root_cmake = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
    for cmake in (root_cmake, (ROOT / 'launcher/CMakeLists.txt').read_text(encoding='utf-8')):
        assert 'scripts/compute_version.py" --current' in cmake
    assert 'VERSION = current_version()' in (ROOT / 'scripts/psp.py').read_text(encoding='utf-8')
    assert not re.search(r'project\([^)]*VERSION [0-9]', root_cmake)
    # Each release title is the first line of its English notes.
    for notes in sorted((ROOT / 'docs/releases').glob('*.md')):
        version = notes.name.removesuffix('.md')
        if version.endswith('.pt-BR'):
            continue
        assert update.parse(version) and update.parse(version)[3] >= 0, f'{notes.name} names no release version'
        assert notes.with_name(version + '.pt-BR.md').is_file(), 'missing Portuguese release notes: ' + version
        channel = {'preview': 'Technical Preview', 'alpha': 'Alpha Release', 'beta': 'Beta Release',
                   'rc': 'Release Candidate'}.get(version.partition('-')[2].split('.')[0], 'Stable Release')
        assert notes.read_text(encoding='utf-8').splitlines()[0] == f'# psp-native v{version} — {channel}', notes
    order = ['0.1.0-preview.1', '0.1.0-preview.2', '0.1.0-alpha.1', '0.1.0-beta.1', '0.1.0-rc.1', '0.1.0', '0.1.1-preview.1', '0.2.0']
    assert sorted(order, key=update.parse) == order
    assert [update.channel(v) for v in ('1.0.0-preview.1', '1.0.0-alpha.3', '1.0.0-rc.2', '1.0.0')] == ['preview', 'alpha', 'beta', 'stable']
    assert update.parse('v1.2') is None and update.parse('1.0.0-dev.1') is None
    assert update.parse('0.2.0-ci.7') < update.parse('0.2.0-preview.1') and update.parse('0.2.0-dev') < update.parse('0.2.0')
    assert update.channel('0.2.0-dev') == update.channel('0.2.0-ci.7') == 'preview'
    releases = [dict(tag_name='v0.1.0-preview.2', html_url='p'), dict(tag_name='v0.1.0-alpha.1', html_url='a'),
                dict(tag_name='v0.2.0', draft=True), dict(tag_name='nightly'), dict(tag_name='v0.0.9', html_url='s')]
    assert update.newest(releases, '0.1.0-preview.1', 'preview')[0]['version'] == '0.1.0-alpha.1'
    assert update.newest(releases[:1], '0.1.0-preview.1', 'preview') == (
        dict(version='0.1.0-preview.2', channel='preview', url='p', published_at=''), True)
    assert update.newest(releases, '0.1.0-preview.1', 'beta')[0]['version'] == '0.0.9', 'previews and alphas are not beta'
    latest, available = update.newest(releases, '0.1.0-preview.1', 'stable')
    assert latest['version'] == '0.0.9' and not available, 'an older stable is not an update'


def computed_version():
    """x360-native's rules on a synthetic history, the baseline a published release would
    continue from, and the version a checkout or a package builds."""
    import compute_version
    with tempfile.TemporaryDirectory() as directory:
        repo = Path(directory)

        def git(*args):
            return subprocess.run(['git', '-C', str(repo), '-c', 'user.name=test', '-c', 'user.email=test@example.invalid',
                                   '-c', 'commit.gpgsign=false', *args], check=True, capture_output=True, text=True).stdout.strip()

        def commit(message, expected, baseline=None):
            git('commit', '-q', '--allow-empty', '-m', message)
            version = compute_version.compute(repo, baseline=baseline)
            assert version == expected, f'after {message.splitlines()[0]!r}: expected {expected}, got {version}'

        git('init', '-q')
        for message, expected in [
                ('chore: initial layout', '0.0.0'), ('feat(core): first feature', '0.1.0'), ('fix: repair', '0.1.1'),
                ('perf(launch): faster', '0.1.2'), ('docs: notes', '0.1.2'), ('Update readme', '0.1.2'),
                ('fix:missing space is not conventional', '0.1.2'), ('Feat: wrong case is not conventional', '0.1.2'),
                ('feat: second feature', '0.2.0'), ('fix(ui): after feature', '0.2.1'),
                ('feat(api)!: breaking while major is zero', '0.3.0'),
                ('refactor: footer breaking\n\nBREAKING CHANGE: changed contract', '0.4.0'),
                ('chore: stabilize\n\nRelease-As: 1.0.0', '1.0.0'), ('fix: after stable', '1.0.1'),
                ('feat!: breaking after stable', '2.0.0'), ('test: footer mention\n\nmentions BREAKING CHANGE: inline only', '2.0.0')]:
            commit(message, expected)
        git('checkout', '-q', '-b', 'side')
        commit('feat: on side branch', '2.1.0')
        git('checkout', '-q', '-')
        commit('fix: on main', '2.0.1')
        git('merge', '-q', '--no-ff', 'side', '-m', "Merge branch 'side'")
        assert compute_version.compute(repo, baseline=None) in ('2.1.1', '2.1.0'), 'a merge replays both parents once'
        # A release published before the computation is the baseline: its commit keeps that version.
        baseline = (git('rev-parse', 'HEAD'), (0, 1, 0))
        assert compute_version.compute(repo, baseline=baseline) == '0.1.0'
        commit('fix: after the published release', '0.1.1', baseline)
        commit('feat: next feature', '0.2.0', baseline)
        expect_error(lambda: compute_version.compute(repo, 'HEAD~3', baseline), 'does not descend from the baseline')
        git('commit', '-q', '--allow-empty', '-m', 'chore: go back\n\nRelease-As: 0.1.5')
        expect_error(lambda: compute_version.compute(repo, baseline=baseline), 'does not advance')
        # A checkout builds the computed version marked -dev (0.0.0-dev without a readable history, as
        # x360-native does); CI and packages build the VERSION they wrote.
        assert compute_version.current(repo) == '0.0.0-dev', 'the refused Release-As leaves no computed version'
        git('reset', '-q', '--hard', 'HEAD~1')
        assert compute_version.current(repo) == compute_version.compute(repo) + '-dev' == '2.2.0-dev'
        (repo / 'VERSION').write_text('9.9.9-ci.1\n', encoding='utf-8')
        assert compute_version.current(repo) == '9.9.9-ci.1'
        (repo / 'VERSION').unlink()
        assert compute_version.current(repo / 'missing') == '0.0.0-dev'
    # Nothing was published before the computation, so the whole history replays from 0.0.0, as
    # x360-native's compute-version.ps1 computes it (0.12.1 at the commit below).
    assert compute_version.BASELINE is None
    assert compute_version.compute(ROOT, '2d2a43024fa85e3b61574387eedfd30b2702478f') == '0.12.1'
    assert update.parse(compute_version.compute(ROOT))


def psprecomp_cone():
    with tempfile.TemporaryDirectory() as directory:
        sdk = Path(directory) / 'external/psprecomp'
        (sdk / 'src').mkdir(parents=True)
        (sdk / 'src/a.cpp').write_bytes(b'int a;\n')
        revision = '0' * 40
        record = dict(revision=revision, files={'src/a.cpp': hashlib.sha256(b'int a;\n').hexdigest()})
        (sdk.parent / 'psprecomp-source.json').write_text(json.dumps(record))
        verify_psprecomp_export(sdk, revision)
        expect_error(lambda: verify_psprecomp_export(sdk, '1' * 40), 'revision mismatch')
        (sdk / 'src/a.cpp').write_bytes(b'int b;\n')
        expect_error(lambda: verify_psprecomp_export(sdk, revision), 'differs from the export record')
        (sdk / 'src/a.cpp').write_bytes(b'int a;\n')
        (sdk / 'profiles/vcs').mkdir(parents=True)
        (sdk / 'profiles/vcs/title.cpp').write_bytes(b'')
        expect_error(lambda: verify_psprecomp_export(sdk, revision), 'title-profile')


def achievement_packages():
    for target, archive, binary, markers in (
            ('linux-x64', 'libNativeAchievements.a', 'psp-native',
             b'secret_password_lookup_sync libcurl.so.4 secret_password_store_sync'),
            ('macos-arm64', 'libNativeAchievements.a', 'psp-native.app/Contents/MacOS/psp-native',
             b'SecItemCopyMatching curl_easy_perform SecItemAdd'),
            ('windows-arm64', 'NativeAchievements.lib', 'psp-native.exe', b'CredReadW WinHttpOpen CredWriteW')):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in achievement_files(target):
                path = root / 'tools/achievements' / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'fixture')
            app = root / binary
            app.parent.mkdir(parents=True, exist_ok=True)
            app.write_bytes(markers)
            library = root / 'tools/achievements/lib' / archive
            expect_error(lambda: verify_achievements(root, target), 'invalid RetroAchievements archive')
            library.write_bytes(b'!<arch>\n')
            expect_error(lambda: verify_achievements(root, target), 'missing RetroAchievements host services')
            app.write_bytes(markers + 'AchievementAccount'.encode('utf-16le'))
            verify_achievements(root, target)
            library.unlink()
            expect_error(lambda: verify_achievements(root, target), 'missing RetroAchievements component')


def cmake_distribution():
    lock = json.loads((ROOT / 'release-tools.lock.json').read_text(encoding='utf-8'))
    pins = [lock[target]['cmake'] for target in package.PLATFORMS]
    assert len({pin['version'] for pin in pins}) == 1
    assert all('/v' + pin['version'] + '/cmake-' + pin['version'] + '-' in pin['url'] for pin in pins)
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        archive = root / 'cmake.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr('cmake/bin/cmake.exe', b'fixture')
            z.writestr('cmake/bin/ctest.exe', b'fixture')
            z.writestr('cmake/share/cmake-4.5/Modules/CMake.cmake', b'fixture')
        pin = dict(version='4.5.2', url='https://example.invalid/cmake.zip', sha256=package.sha(archive))
        package.stage_cmake(root, pin, root)
        assert (root / 'tools/cmake/share/cmake-4.5/Modules/CMake.cmake').read_bytes() == b'fixture'
        assert not (root / 'tools/cmake/bin/ctest.exe').exists()
        expect_error(lambda: package.stage_cmake(root / 'bad', dict(pin, version='4.6.0'), root), 'incomplete CMake')
        archive.write_bytes(b'corrupt')
        expect_error(lambda: package.stage_cmake(root, pin, root), 'hash mismatch')


def qt_bootstrap():
    with tempfile.TemporaryDirectory() as directory:
        cache = Path(directory)
        kit = json.loads((ROOT / 'scripts/qt.lock.json').read_bytes())['kits']['windows-x64']
        # Keep the negative control offline on every host, including those with no extractor.
        archive = cache / next(iter(kit.values()))['url'].rsplit('/', 1)[1]
        archive.write_bytes(b'invalid')
        run = subprocess.run([sys.executable, str(ROOT / 'scripts/bootstrap_qt.py'), 'windows-x64',
                              '--root', str(cache / 'qt'), '--cache', str(cache), '--offline'],
                             capture_output=True, text=True)
        assert run.returncode and 'SHA-256 mismatch' in run.stderr, run
        assert not (cache / 'qt/windows-x64').exists()


def package_verifier():
    achievement_packages()
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        version = '0.1.0-preview.1'
        files = {'VERSION': version + '\n', 'LICENSE': 'BSD', 'THIRD_PARTY_NOTICES.md': '', 'README.md': '',
                 'README.pt-BR.md': '', 'CMakeLists.txt': '', 'deps.lock.json': '{}', 'scripts/psp.py': '',
                 'scripts/update.py': '', 'launcher/probe.py': '', 'licenses/PSPRecomp-MIT.txt': 'MIT',
                 'licenses/ATRAC-LGPL-2.1.txt': 'LGPL', 'third_party/atrac/atrac.cpp': '',
                 'third_party/minimp3/minimp3.h': '', 'third_party/minimp3/LICENSE': 'CC0', 'third_party/aacdec/LICENSE': 'Apache',
                 'external/psprecomp/LICENSE': 'MIT', 'external/psprecomp-source.json': '{}'}
        files['scripts/qt.lock.json'] = (ROOT / 'scripts/qt.lock.json').read_text()
        qt_version = json.loads(files['scripts/qt.lock.json'])['version']
        files['release-tools.lock.json'] = (ROOT / 'release-tools.lock.json').read_text(encoding='utf-8')
        sources = json.loads(files['release-tools.lock.json'])['qt_sources']
        files['licenses/Qt/SOURCES.txt'] = ''.join(f"{p['url']}\n  sha256 {p['sha256']}\n" for p in sources.values())
        for module in sources:
            files[f'licenses/Qt/{module}/LGPL-3.0-only.txt'] = 'license'
        for name, text in files.items():
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).write_text(text, encoding='utf-8', newline='\n')

        def seal(platform='linux-x64', qt=qt_version):
            manifest = dict(format=1, version=version, qt_version=qt, platform=platform,
                            files={p.relative_to(root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                                   for p in root.rglob('*') if p.is_file() and p.name != 'package-manifest.json'
                                   and '__pycache__' not in p.parts})
            (root / 'package-manifest.json').write_text(json.dumps(manifest))
        seal(qt='0.0.0')
        expect_error(lambda: verify(root), 'Qt version differs from the lock')
        pins = root / 'release-tools.lock.json'
        pins.write_text('{"qt_sources": {}}')
        seal()
        expect_error(lambda: verify(root), 'Qt sources differ from the kit modules')
        pins.write_text(files['release-tools.lock.json'], encoding='utf-8')
        notice = root / 'licenses/Qt/SOURCES.txt'
        notice.write_text('')
        seal()
        expect_error(lambda: verify(root), 'mismatched Qt source notice')
        notice.write_text(files['licenses/Qt/SOURCES.txt'], encoding='utf-8')
        seal('windows-x64')
        expect_error(lambda: verify(root), 'missing RetroAchievements')
        seal()
        verify(root)
        (root / 'scripts/__pycache__').mkdir()
        (root / 'scripts/__pycache__/psp.pyc').write_bytes(b'')
        verify(root)  # bytecode caches are not package content
        (root / 'LICENSE').write_text('changed')
        expect_error(lambda: verify(root), 'package file changed')
        (root / 'LICENSE').write_text('BSD')
        for name in ('LEGO Batman.iso', 'Game.cso', 'EBOOT.PBP', 'BOOT.BIN', 'module.elf', 'PARAM.SFO', 'unit_0001.obj',
                     'module.lib', 'content/games/notes.txt', 'state/psp-1000/ms0/x.txt', 'prepared/x/report.json',
                     'sessions/x/log.txt', 'tools/aot/generated_0.cpp', 'captures/frame.txt'):
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).write_bytes(b'')
            seal()
            expect_error(lambda: verify(root), 'user content')
            (root / name).unlink()
        (root / 'psp-native.exe').write_bytes(b'not a binary')
        seal('windows-x64')
        expect_error(lambda: verify(root), 'Invalid Windows binary')
        (root / 'psp-native.exe').unlink()
        seal()
        (root / 'extra.txt').write_text('')
        expect_error(lambda: verify(root), 'differ from the manifest')


if __name__ == '__main__':
    versions()
    computed_version()
    psprecomp_cone()
    cmake_distribution()
    qt_bootstrap()
    package_verifier()
    print('PASS: computed version, channels, exported PSPRecomp cone, Qt lock and package verification')
