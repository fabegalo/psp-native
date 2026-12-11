"""Release contracts without games, firmware or network: the single version source,
version/channel ordering, the exported PSPRecomp cone check and the package verifier's refusals."""
import hashlib
import json
from pathlib import Path
import re
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import update  # noqa: E402
from verify_package import verify, verify_psprecomp_export  # noqa: E402


def expect_error(function, text):
    try:
        function()
    except ValueError as error:
        assert text in str(error), error
    else:
        raise AssertionError('expected refusal: ' + text)


def versions():
    version = (ROOT / 'VERSION').read_text(encoding='utf-8').strip()
    assert update.parse(version), 'VERSION must be MAJOR.MINOR.PATCH[-preview|alpha|beta|rc.N]'
    # Every consumer reads VERSION; none keeps its own number.
    root_cmake = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
    assert 'file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" PSP_NATIVE_VERSION' in root_cmake
    assert '/../VERSION" PSP_NATIVE_VERSION' in (ROOT / 'launcher/CMakeLists.txt').read_text(encoding='utf-8')
    assert "VERSION = (ROOT / 'VERSION')" in (ROOT / 'scripts/psp.py').read_text(encoding='utf-8')
    assert not re.search(r'project\([^)]*VERSION [0-9]', root_cmake)
    order = ['0.1.0-preview.1', '0.1.0-preview.2', '0.1.0-alpha.1', '0.1.0-beta.1', '0.1.0-rc.1', '0.1.0', '0.1.1-preview.1', '0.2.0']
    assert sorted(order, key=update.parse) == order
    assert [update.channel(v) for v in ('1.0.0-preview.1', '1.0.0-alpha.3', '1.0.0-rc.2', '1.0.0')] == ['preview', 'alpha', 'beta', 'stable']
    assert update.parse('v1.2') is None and update.parse('1.0.0-dev.1') is None
    releases = [dict(tag_name='v0.1.0-preview.2', html_url='p'), dict(tag_name='v0.1.0-alpha.1', html_url='a'),
                dict(tag_name='v0.2.0', draft=True), dict(tag_name='nightly'), dict(tag_name='v0.0.9', html_url='s')]
    assert update.newest(releases, '0.1.0-preview.1', 'preview')[0]['version'] == '0.1.0-alpha.1'
    assert update.newest(releases[:1], '0.1.0-preview.1', 'preview') == (
        dict(version='0.1.0-preview.2', channel='preview', url='p', published_at=''), True)
    assert update.newest(releases, '0.1.0-preview.1', 'beta')[0]['version'] == '0.0.9', 'previews and alphas are not beta'
    latest, available = update.newest(releases, '0.1.0-preview.1', 'stable')
    assert latest['version'] == '0.0.9' and not available, 'an older stable is not an update'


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


def package_verifier():
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        version = (ROOT / 'VERSION').read_text(encoding='utf-8').strip()
        files = {'VERSION': version + '\n', 'LICENSE': 'BSD', 'THIRD_PARTY_NOTICES.md': '', 'README.md': '',
                 'README.pt-BR.md': '', 'CMakeLists.txt': '', 'deps.lock.json': '{}', 'scripts/psp.py': '',
                 'scripts/update.py': '', 'launcher/probe.py': '', 'licenses/PSPRecomp-MIT.txt': 'MIT',
                 'licenses/ATRAC-LGPL-2.1.txt': 'LGPL', 'third_party/atrac/atrac.cpp': '',
                 'external/psprecomp/LICENSE': 'MIT', 'external/psprecomp-source.json': '{}'}
        for name, text in files.items():
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).write_text(text, encoding='utf-8', newline='\n')

        def seal():
            manifest = dict(format=1, version=version, platform='windows-x64',
                            files={p.relative_to(root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                                   for p in root.rglob('*') if p.is_file() and p.name != 'package-manifest.json'
                                   and '__pycache__' not in p.parts})
            (root / 'package-manifest.json').write_text(json.dumps(manifest))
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
        seal()
        expect_error(lambda: verify(root), 'Invalid Windows binary')
        (root / 'psp-native.exe').unlink()
        seal()
        (root / 'extra.txt').write_text('')
        expect_error(lambda: verify(root), 'differ from the manifest')


if __name__ == '__main__':
    versions()
    psprecomp_cone()
    package_verifier()
    print('PASS: single version, channels, exported PSPRecomp cone and package verification')
