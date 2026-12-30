"""Offline preparation refuses malformed/untrusted inputs without proprietary fixtures."""
import contextlib
import errno
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import psp


class Containers(unittest.TestCase):
    def test_packaged_achievements_follow_the_installed_location(self):
        with tempfile.TemporaryDirectory() as temp, patch.object(psp, 'ROOT', Path(temp)):
            (psp.ROOT / 'package-manifest.json').write_text('{}')
            sdk = psp.ROOT / 'tools/achievements'
            with self.assertRaisesRegex(ValueError, 'Missing RetroAchievements'):
                psp.package_achievement_args()
            archive = sdk / psp.ACHIEVEMENTS_ARCHIVE
            archive.parent.mkdir(parents=True)
            archive.write_bytes(b'fixture')
            self.assertEqual(psp.package_achievement_args(), [
                '-DNativeAchievements_DIR=' + sdk.as_posix(),
                '-DCMAKE_PROJECT_psp_native_INCLUDE=' + (psp.ROOT / 'scripts/achievements.cmake').as_posix()])

    def test_achievements_only_affect_direct_session_identity(self):
        with tempfile.TemporaryDirectory() as temp, patch.object(psp, 'BUILD', Path(temp)):
            sdk = Path(temp) / 'optional sdk'
            cache = psp.BUILD / 'CMakeCache.txt'
            self.assertIsNone(psp.achievements_sdk())
            config = f'NativeAchievements_DIR:PATH={sdk}\n'
            cache.write_text(config, encoding='utf8')
            self.assertIsNone(psp.achievements_sdk())
            config += f'CMAKE_PROJECT_psp_native_INCLUDE:FILEPATH={psp.ROOT}/scripts/achievements.cmake\n'
            cache.write_text(config, encoding='utf8')
            self.assertEqual(psp.achievements_sdk(), sdk)
            with self.assertRaises(FileNotFoundError):
                psp.achievements_inputs(sdk)
            for name in ('native_achievements.hpp', psp.ACHIEVEMENTS_ARCHIVE, 'LICENSE-rcheevos.txt', 'LICENSE-native-achievements.txt',
                         'NativeAchievementsConfig.cmake', 'cmake/NativeAchievementsTargets.cmake',
                         'cmake/NativeAchievementsTargets-release.cmake'):
                path = sdk / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'fixture')
            before = psp.achievements_inputs(sdk)
            (sdk / psp.ACHIEVEMENTS_ARCHIVE).write_bytes(b'new')
            self.assertNotEqual(before, psp.achievements_inputs(sdk))
            cache.write_text('', encoding='utf8')
            self.assertIsNone(psp.achievements_sdk())

    def test_reader_registration_is_local_pinned_and_independent_of_discs(self):
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp).resolve() / 'user'
            tools = user / 'tools'
            reader = tools / 'pgd-test/pgd-reader.exe'
            reader.parent.mkdir(parents=True)
            reader.write_bytes(b'non-executable fixture')
            pin = psp.sha_file(reader)
            config = tools / 'pgd-reader.json'
            with patch.object(psp, 'user_data', return_value=user), patch.object(psp, 'LOCAL', user / 'profile'):
                env = {}
                psp.authenticated_reader(env)
                self.assertEqual(env, {})
                for folder in ('../pgd-test', str(reader.parent), 'pgd-test/..', 'pgd-missing'):
                    psp.write_json(config, dict(folder=folder, sha256=pin))
                    psp.authenticated_reader(env)
                    self.assertEqual(env, {})
                config.write_text('broken')
                psp.authenticated_reader(env)
                self.assertEqual(env, {})
                psp.write_json(config, dict(folder=reader.parent.name, sha256=pin))
                override = {'PSP_NATIVE_PGD_TOOL': 'explicit'}
                psp.authenticated_reader(override)
                self.assertEqual(override, {'PSP_NATIVE_PGD_TOOL': 'explicit'})
                psp.authenticated_reader(env)
                self.assertEqual(env, dict(PSP_NATIVE_PGD_TOOL=str(reader), PSP_NATIVE_PGD_SHA256=pin))
                reader.write_bytes(b'changed')
                env.clear()
                psp.authenticated_reader(env)
                self.assertEqual(env, {})

    def test_savedata_reference_registration_is_separate_and_pinned(self):
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp).resolve() / 'user'
            tools = user / 'tools'
            tool = tools / 'savedata-test/savedata-kirk.exe'
            tool.parent.mkdir(parents=True)
            tool.write_bytes(b'non-executable fixture')
            pin = psp.sha_file(tool)
            with patch.object(psp, 'user_data', return_value=user), patch.object(psp, 'LOCAL', user / 'profile'):
                env = {}
                # The PGD registration names neither this folder nor this executable.
                psp.write_json(tools / 'pgd-reader.json', dict(folder='savedata-test', sha256=pin))
                psp.authenticated_reader(env)
                psp.savedata_reference(env)
                self.assertEqual(env, {})
                for folder in ('pgd-test', '../savedata-test', 'savedata-missing'):
                    psp.write_json(tools / 'savedata-kirk.json', dict(folder=folder, sha256=pin))
                    psp.savedata_reference(env)
                    self.assertEqual(env, {})
                psp.write_json(tools / 'savedata-kirk.json', dict(folder='savedata-test', sha256=pin))
                psp.savedata_reference(env)
                self.assertEqual(env, dict(PSP_NATIVE_SAVEDATA_TOOL=str(tool), PSP_NATIVE_SAVEDATA_SHA256=pin))
                tool.write_bytes(b'changed')
                env.clear()
                psp.savedata_reference(env)
                self.assertEqual(env, {})

    def test_decryption_tool_registration_is_local_and_pinned(self):
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp).resolve() / 'user'
            tools = user / 'tools'
            tool = tools / ('pspdecrypt-test/pspdecrypt' + psp.EXE)
            tool.parent.mkdir(parents=True)
            tool.write_bytes(b'non-executable fixture')
            pin = psp.sha_file(tool)
            config = tools / 'pspdecrypt.json'
            host = os.name
            with patch.object(psp, 'user_data', return_value=user), patch.object(psp, 'DECRYPT_TOOL_SHA256', pin), \
                    patch.object(psp.os, 'name', 'nt'), patch.dict(os.environ, {}, clear=False):
                os.environ.pop('PSP_NATIVE_DECRYPT_TOOL', None)
                self.assertIsNone(psp.decryption_tool())
                for folder in ('../pspdecrypt-test', str(tool.parent), 'pspdecrypt-test/..', 'pspdecrypt-missing', 'pgd-test'):
                    psp.write_json(config, dict(folder=folder, sha256=pin))
                    self.assertIsNone(psp.decryption_tool())
                psp.write_json(config, dict(folder=tool.parent.name, sha256='0' * 64))
                self.assertIsNone(psp.decryption_tool())
                config.write_text('broken')
                self.assertIsNone(psp.decryption_tool())
                psp.write_json(config, dict(folder=tool.parent.name, sha256=pin))
                self.assertEqual(psp.decryption_tool(), tool)
                # An explicit setting takes precedence, even when it is wrong, on every host; a host whose
                # os.name is patched to 'nt' cannot construct a new Path.
                with patch.object(psp.os, 'name', host), \
                        patch.dict(os.environ, PSP_NATIVE_DECRYPT_TOOL=str(tools / 'missing.exe')):
                    with self.assertRaisesRegex(ValueError, 'verified pspdecrypt'):
                        psp.decryption_tool()
                tool.write_bytes(b'changed')
                self.assertIsNone(psp.decryption_tool())

    def test_decryption_tool_installs_only_the_pinned_executable(self):
        import zipfile
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp).resolve() / 'user'
            archive = Path(tmp) / 'tool.zip'

            def pack(**members):
                with zipfile.ZipFile(archive, 'w') as out:
                    for name, data in members.items():
                        out.writestr(name.replace('_', '/') + '.exe', data)
            pin = hashlib.sha256(b'pinned').hexdigest()
            with patch.object(psp, 'user_data', return_value=user), patch.object(psp, 'DECRYPT_TOOL_SHA256', pin), \
                    patch.dict(os.environ, {}, clear=False):
                os.environ.pop('PSP_NATIVE_DECRYPT_TOOL', None)
                if os.name != 'nt':
                    return  # other hosts build it from source (the next test)
                for members in (dict(pspdecrypt=b'other'), dict(other=b'pinned'),
                                dict(a_pspdecrypt=b'pinned', b_pspdecrypt=b'pinned')):
                    pack(**members)
                    with self.assertRaisesRegex(ValueError, 'Could not install'):
                        psp.install_decryption_tool(archive)
                    self.assertIsNone(psp.decryption_tool())
                archive.write_bytes(b'not a zip')
                with self.assertRaisesRegex(ValueError, 'Could not install'):
                    psp.install_decryption_tool(archive)
                pack(release_pspdecrypt=b'pinned')
                tool = psp.install_decryption_tool(archive)
                self.assertEqual(tool.read_bytes(), b'pinned')
                self.assertEqual(psp.require_decryption_tool(), tool)
                self.assertEqual(sorted(p.name for p in (user / 'tools').iterdir()), ['pspdecrypt-1.0', 'pspdecrypt.json'])

    @unittest.skipIf(os.name == 'nt', 'Windows installs the pinned executable')
    def test_decryption_tool_builds_only_the_pinned_source(self):
        import tarfile
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp).resolve() / 'user'
            archive = Path(tmp) / 'source.tar.gz'
            files = {'LICENSE.TXT': b'license', 'main.cpp': b'extern "C" int value(); int main() { return value(); }',
                     'lib/value.c': b'int value(void) { return 0; }'}

            def pack(members):
                with tarfile.open(archive, 'w:gz') as out:
                    for name, data in members.items():
                        info = tarfile.TarInfo('pspdecrypt-commit/' + name)
                        info.size = len(data)
                        out.addfile(info, io.BytesIO(data))
            listing = ''.join(f'{hashlib.sha256(files[n]).hexdigest()}  {n}\n' for n in sorted(files))
            pin = dict(url='unused', tree_sha256=hashlib.sha256(listing.encode()).hexdigest())
            real = subprocess.run

            def compiler(command, **kwargs):
                return real([a for a in command if a not in ('-lz', '-lcrypto')], **kwargs)
            with patch.object(psp, 'user_data', return_value=user), patch.object(psp, 'decryption_source', return_value=pin), \
                    patch.object(psp.subprocess, 'run', side_effect=compiler), patch.dict(os.environ, {}, clear=False):
                os.environ.pop('PSP_NATIVE_DECRYPT_TOOL', None)
                for members in (dict(files, **{'main.cpp': b'changed'}), dict(files, **{'added.h': b''})):
                    pack(members)
                    with self.assertRaisesRegex(ValueError, 'SHA-256 mismatch'):
                        psp.install_decryption_tool(archive)
                pack(dict(files, **{'Makefile': b'unused'}))
                tool = psp.install_decryption_tool(archive)
                self.assertEqual(real([tool]).returncode, 0)
                self.assertEqual(psp.require_decryption_tool(), tool)
                self.assertEqual(sorted(p.name for p in (user / 'tools').iterdir()), ['pspdecrypt-1.0', 'pspdecrypt.json'])
                # A registration made from another source, or an altered executable, is not used.
                with patch.object(psp, 'decryption_source', return_value=dict(pin, tree_sha256='0' * 64)):
                    self.assertIsNone(psp.decryption_tool())
                tool.write_bytes(b'changed')
                self.assertIsNone(psp.decryption_tool())

    def test_update_package_installs_one_verified_flash(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            root = Path(tmp).resolve()
            package = root / 'EBOOT.PBP'
            package.write_bytes(b'synthetic update')
            sfo = dict(UPDATER_VER='6.61', BOOTABLE=1)
            inventory = dict(container='pbp', entries=[dict(path='PARAM.SFO', offset=0, size=4), dict(path='DATA.PSAR')])
            missing = []

            def extract(args, **kwargs):
                self.assertEqual(args[1:], ['-A', '-O', 'out', 'update.pbp'])
                flash = Path(kwargs['cwd']) / 'out/F0'
                models = ('psp-go',) if sfo['BOOTABLE'] == 2 else ('psp-1000', 'psp-2000', 'psp-3000', 'psp-street')
                for relative in ({path for model in models
                                  for _, path in psp.vsh_modules(model) + psp.GAME_SAVEDATA_661_01G}
                                 | {f'vsh/etc/index_{psp.MODELS[model]}.dat' for model in models}) - set(missing):
                    (flash / relative).parent.mkdir(parents=True, exist_ok=True)
                    (flash / relative).write_bytes(b'\x7fELF' + relative.encode())
                (flash.parent / 'F1/registry').mkdir(parents=True)
                return subprocess.CompletedProcess(args, 0)

            with patch.object(psp, 'LOCAL', root / 'data'), patch.object(psp, 'inspect', return_value=inventory), \
                    patch.object(psp, 'read_range', return_value=b''), patch.object(psp, 'parse_sfo', return_value=sfo), \
                    patch.object(psp, 'decryption_tool', return_value=package), \
                    patch.object(psp, 'vsh_index', return_value=('container', 'text', 'basis')), \
                    patch.object(psp.subprocess, 'run', side_effect=extract) as tool:
                self.assertEqual(psp.identify(package)['status'], 'ready')
                with patch.dict(sfo, UPDATER_VER='6.60'), self.assertRaisesRegex(ValueError, '6.60 is not supported'):
                    psp.install_firmware(package)
                tool.assert_not_called()
                missing.append('kd/registry.prx')
                with self.assertRaisesRegex(ValueError, 'kd/registry.prx'):
                    psp.install_firmware(package)
                self.assertEqual(list((root / 'data/firmware').iterdir()), [])
                missing.clear()
                flash = psp.system_flash(package)
                self.assertEqual(flash, root / 'data/firmware' / psp.sha_file(package) / 'F0')
                # A new console seeds its flash1 from the package's empty folders.
                self.assertTrue((flash.parent / 'F1/registry').is_dir())
                calls = tool.call_count
                self.assertEqual(psp.install_firmware(package), flash)
                self.assertEqual(tool.call_count, calls)
                # An altered installation is kept aside and installed again.
                (flash / 'kd/registry.prx').write_bytes(b'altered')
                self.assertEqual(psp.install_firmware(package), flash)
                self.assertEqual(tool.call_count, calls + 1)
                self.assertTrue((flash / 'kd/registry.prx').read_bytes().startswith(b'\x7fELF'))
                self.assertEqual(len(list((root / 'data/firmware').iterdir())), 2)
                (flash.parent / 'F1/registry').rmdir()
                psp.install_firmware(package)
                self.assertTrue((flash.parent / 'F1/registry').is_dir())
                with self.assertRaisesRegex(ValueError, 'not a game'):
                    psp.import_content(package)
                self.assertEqual(psp.system_flash(flash), flash)
                self.assertEqual(package.read_bytes(), b'synthetic update')
                # The PSP Go has a package of its own; neither system starts on the other's consoles.
                self.assertEqual(psp.flash_models(flash), ['psp-1000', 'psp-2000', 'psp-3000', 'psp-street'])
                go = root / 'go.PBP'
                go.write_bytes(b'synthetic Go update')
                with patch.dict(sfo, BOOTABLE=2):
                    own = psp.install_firmware(go)
                self.assertEqual(psp.flash_models(own), ['psp-go'])
                for system, model in ((flash, 'psp-go'), (own, 'psp-3000')):
                    with patch.object(sys, 'argv', ['psp.py', 'prepare-prx', str(system), '--vsh-set', '--model', model]), \
                            self.assertRaisesRegex(ValueError, 'This system software is for'):
                        psp.main()

    def test_iso_commands_share_vsh_and_never_fall_through_to_direct(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(psp, 'LOCAL', Path(tmp)), \
                patch.object(psp, 'play') as direct, patch.object(psp, 'prepare') as standalone, \
                patch.object(psp, 'prepare_prxs') as vsh:
            root = Path(tmp)
            iso = root / 'test.ISO'
            iso.touch()
            with patch.object(sys, 'argv', ['psp.py', 'play', str(iso)]), self.assertRaisesRegex(ValueError, 'flash0'):
                psp.main()
            flash = root / 'test flash'
            for rel in ('vsh/module/vshmain.prx', 'kd/registry.prx'):
                (flash / rel).parent.mkdir(parents=True, exist_ok=True)
                (flash / rel).touch()
            with patch.object(sys, 'argv', ['psp.py', 'play', str(iso), '--flash0', str(flash)]), \
                    self.assertRaisesRegex(ValueError, 'flash1'):
                psp.main()
            (root / 'F1').mkdir()
            for mode in ('prepare', 'play'):
                with patch.object(sys, 'argv', ['psp.py', mode, str(iso), '--flash0', str(flash)]):
                    self.assertEqual(psp.main(), 0)
                args = vsh.call_args.args[0]
                self.assertEqual(args.umd, iso)
                self.assertEqual(args.vsh_flash, flash.resolve())
                self.assertEqual(args.start_vsh, mode == 'play')
                self.assertEqual(args.console_state, mode == 'play')
                self.assertFalse(args.prepare_missing)
            # The PSP Go has no drive for the disc.
            for request in (['play', str(iso), '--flash0', str(flash)],
                            ['prepare-prx', str(flash), '--vsh-set', '--umd', str(iso)]):
                with patch.object(sys, 'argv', ['psp.py', *request, '--model', 'psp-go']), \
                        self.assertRaisesRegex(ValueError, 'no UMD drive'):
                    psp.main()
            direct.assert_not_called()
            standalone.assert_not_called()

    def test_llvm_install_keeps_only_verified_preparation_tools(self):
        import tarfile
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp).resolve()
            top = 'clang+llvm-23.1.7-x86_64-pc-windows-msvc/'
            members = {'bin/clang-cl.exe': b'clang', 'bin/lld-link.exe': b'lld', 'bin/llvm-lib.exe': b'lib',
                       'bin/clang-tidy.exe': b'unused', 'lib/clang/23/include/stdint.h': b'header',
                       'lib/clang/23/lib/windows/clang_rt.builtins-x86_64.lib': b'builtins',
                       'lib/clang/23/lib/windows/clang_rt.asan-x86_64.lib': b'unused', '../escape.exe': b'no'}
            archive = tmp / 'llvm.tar.xz'
            with tarfile.open(archive, 'w:xz') as out:
                for name, data in members.items():
                    info = tarfile.TarInfo(top + name)
                    info.size = len(data)
                    out.addfile(info, io.BytesIO(data))
            pin = dict(version='23.1.7', url='https://invalid.example/llvm.tar.xz', sha256=psp.sha_file(archive))
            user = tmp / 'user'
            target = user / 'tools' / ('llvm-23.1.7-' + psp.HOST.split('-')[1])
            with self.assertRaisesRegex(ValueError, 'SHA-256 mismatch'):
                psp.install_llvm(dict(pin, sha256='0' * 64), target, archive)
            self.assertFalse(target.exists())
            psp.install_llvm(pin, target, archive)
            installed = sorted(p.relative_to(target).as_posix() for p in target.rglob('*') if p.is_file())
            self.assertEqual(installed, ['bin/clang-cl.exe', 'bin/lld-link.exe', 'bin/llvm-lib.exe',
                                         'lib/clang/23/include/stdint.h',
                                         'lib/clang/23/lib/windows/clang_rt.builtins-x86_64.lib', 'llvm.json'])
            self.assertEqual(list(tmp.glob('*.partial')) + list(user.glob('tools/*.partial')), [])
            env = {k: v for k, v in os.environ.items() if k != 'PSP_NATIVE_LLVM_DIR'}
            with patch.object(psp, 'user_data', return_value=user), patch.object(psp, 'llvm_pin', return_value=pin), \
                    patch.dict(os.environ, env, clear=True):
                self.assertEqual(psp.llvm_toolchain(), target / 'bin')
                (target / 'bin/lld-link.exe').write_bytes(b'altered')
                with self.assertRaisesRegex(ValueError, 'not installed'):
                    psp.llvm_toolchain(install=False)
                real_install = psp.install_llvm
                with patch.object(psp, 'install_llvm', side_effect=lambda p, t: real_install(p, t, archive)) as install:
                    self.assertEqual(psp.llvm_toolchain(), target / 'bin')
                    install.assert_called_once()
                self.assertEqual((target / 'bin/lld-link.exe').read_bytes(), b'lld')
                # An explicit folder must hold the pinned release.
                with patch.dict(os.environ, PSP_NATIVE_LLVM_DIR=str(tmp / 'missing')):
                    with self.assertRaisesRegex(ValueError, 'must hold LLVM 23.1.7'):
                        psp.llvm_toolchain()

    @unittest.skipIf(os.name == 'nt', 'the private compiler exists only on Linux')
    def test_private_compiler_packages_stay_inside_their_root(self):
        import tarfile
        import toolset

        def deb(*members):
            data = io.BytesIO()
            with tarfile.open(fileobj=data, mode='w:gz') as out:
                for name, content, link in members:
                    info = tarfile.TarInfo(name)
                    info.mode = 0o755
                    if link:
                        info.type, info.linkname = tarfile.SYMTYPE, link
                    info.size = len(content)
                    out.addfile(info, io.BytesIO(content))
            parts = b''.join(f'{n:<16}{"0":<12}{"0":<6}{"0":<6}{"100644":<8}{len(d):<10}`\n'.encode() + d + b'\n' * (len(d) & 1)
                             for n, d in (('debian-binary', b'2.0\n'), ('data.tar.gz', data.getvalue())))
            return b'!<arch>\n' + parts
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve() / 'root'
            toolset.unpack_deb(deb(('./lib/x/libz.so.1', b'zlib', ''), ('./usr/lib/x/libz.so', b'', '/lib/x/libz.so.1'),
                                   ('./usr/share/doc/z/copyright', b'license', ''), ('./usr/share/doc/z/other', b'', ''),
                                   ('./etc/conf', b'', '')), root)
            self.assertEqual(sorted(p.relative_to(root).as_posix() for p in root.rglob('*') if not p.is_dir()),
                             ['usr/lib/x/libz.so', 'usr/lib/x/libz.so.1', 'usr/share/doc/z/copyright'])
            self.assertEqual((root / 'usr/lib/x/libz.so').read_bytes(), b'zlib')
            for name, link in (('./usr/lib/../../../out', ''), ('./usr/lib/out', '../../../out')):
                with self.assertRaisesRegex(ValueError, 'unsafe package'):
                    toolset.unpack_deb(deb((name, b'', link)), root)
            # A command runs its own program with its own libraries, from wherever the folder is.
            program = root / 'host/usr/bin/triplet-ar'
            program.parent.mkdir(parents=True)
            program.write_text('#!/bin/sh\necho "$LD_LIBRARY_PATH" "$@"\n')
            program.chmod(0o755)
            toolset.write_commands(root, '18', 'triplet')
            moved = root.rename(root.with_name('moved'))
            shown = subprocess.run([moved / 'bin/ar', 'a b', 'c'], capture_output=True, text=True, check=True).stdout
            self.assertEqual(shown, f'{moved}/bin/../host/usr/lib/triplet a b c\n')
            # A changed file or another pinned set is not used.
            pin = dict(folder='moved', version=1)
            (moved / 'toolset.json').write_text(json.dumps(dict(pin=pin, files=toolset.record_files(moved))))
            self.assertTrue(toolset.installed(pin, moved))
            self.assertFalse(toolset.installed(dict(pin, version=2), moved))
            (moved / 'bin/ar').write_text('changed')
            self.assertFalse(toolset.installed(pin, moved))

    def test_default_jobs_follow_cpus_within_free_memory(self):
        gib = 1 << 30
        self.assertEqual(psp.default_jobs(16, 25 * gib), 15)   # (25 - 2) / 1.5 GiB
        self.assertEqual(psp.default_jobs(16, 40 * gib), 16)   # one per logical CPU
        self.assertEqual(psp.default_jobs(8, 5 * gib), 2)      # memory bounds the workers
        self.assertEqual(psp.default_jobs(16, gib), 1)         # at least one
        self.assertEqual(psp.default_jobs(128, 512 * gib), 64)  # the --jobs limit
        self.assertEqual(psp.default_jobs(16, None), 4)        # no memory reading: the former default
        self.assertEqual(psp.default_jobs(2, None), 1)
        memory = psp.available_memory()
        self.assertTrue(memory is None or memory > 0)

    def test_direct_session_defaults(self):
        with patch.object(sys, 'argv', ['psp.py', 'play', 'homebrew.elf']), \
                patch.object(psp, 'play', side_effect=psp.session_environment), \
                patch.dict(os.environ, PSP_NATIVE_SESSION_SECONDS='5', PSP_NATIVE_CAPTURE_DIR='old'):
            env = psp.main()
        self.assertEqual(env['PSP_NATIVE_SESSION_SECONDS'], '0')
        self.assertEqual(env['PSP_NATIVE_VOLUME'], '100')
        self.assertEqual(env['PSP_NATIVE_WINDOW_SCALE'], '2')
        self.assertEqual(env['PSP_NATIVE_CAPTURE_DIR'], 'none')

    def test_vsh_session_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / 'vshmain.prx'
            source.write_bytes(b'\x7fELF' + bytes(12) + b'\xa0\xff')
            generator = root / 'external/psprecomp' / ('psp_recomp' + psp.EXE)
            generator.parent.mkdir(parents=True)
            generator.write_bytes(b'fixture')
            (root / 'prx-abi.txt').write_text('a'*64 + '||.dll')
            inherited = dict(PSP_NATIVE_VSH_SECONDS='18', PSP_NATIVE_INPUT_FILE='old',
                             PSP_NATIVE_VOLUME='40', PSP_NATIVE_WINDOW_SCALE='3', PSP_NATIVE_CAPTURE_DIR='old')
            with patch.object(psp, 'LOCAL', root), patch.object(psp, 'BUILD', root), \
                    patch.object(psp, 'verified_prx', return_value=(root/'test.dll', 'a'*64)), \
                    patch.dict(os.environ, inherited), patch.object(psp, 'run') as run:
                command = ['psp.py', 'check-prx', str(source), '--start-vsh']
                with patch.object(sys, 'argv', command):
                    self.assertEqual(psp.main(), 0)
                for key, value in inherited.items():
                    self.assertEqual(run.call_args.kwargs['env'][key], value)
                with patch.object(sys, 'argv', command + ['--seconds', '95', '--input-file', 'pad.txt',
                                                          '--volume', '0', '--scale', '1', '--captures', '--keymap', 'Cross=90']):
                    self.assertEqual(psp.main(), 0)
                env = run.call_args.kwargs['env']
                self.assertEqual(env['PSP_NATIVE_VSH_SECONDS'], '95')
                self.assertEqual(env['PSP_NATIVE_INPUT_FILE'], str(Path('pad.txt').resolve()))
                self.assertEqual(env['PSP_NATIVE_VOLUME'], '0')
                self.assertEqual(env['PSP_NATIVE_WINDOW_SCALE'], '1')
                self.assertEqual(env['PSP_NATIVE_CAPTURE_DIR'], str(root/'captures'))
                self.assertEqual(env['PSP_NATIVE_KEYMAP'], 'Cross=90')
                # Interactive launch must override any inherited diagnostic deadline.
                for seconds in ('0', '3600'):
                    with patch.object(sys, 'argv', command + ['--seconds', seconds]):
                        self.assertEqual(psp.main(), 0)
                    self.assertEqual(run.call_args.kwargs['env']['PSP_NATIVE_VSH_SECONDS'], seconds)
                for seconds in ('-1', '3601'):
                    with patch.object(sys, 'argv', command + ['--seconds', seconds]):
                        with self.assertRaisesRegex(ValueError, 'seconds'):
                            psp.main()
                self.assertEqual(run.call_count, 4)
                iso = root / 'disc.iso'
                iso.write_bytes(b'fixture')
                media = ['psp.py', 'check-prx', str(root), '--vsh-set', '--start-vsh', '--disc-media', str(iso)]
                with patch.object(sys, 'argv', media), patch('sys.stderr'), self.assertRaises(SystemExit):
                    psp.main()
                self.assertEqual(run.call_count, 4)

    def test_check_prx_never_prepares_a_missing_module(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / 'sample.prx'
            source.write_bytes(b'\x7fELF' + bytes(12) + b'\xa0\xff')
            generator = root / 'external/psprecomp' / ('psp_recomp' + psp.EXE)
            generator.parent.mkdir(parents=True)
            generator.write_bytes(b'fixture')
            (root / 'prx-abi.txt').write_text('a'*64 + '||.dll')
            with patch.object(psp, 'LOCAL', root), patch.object(psp, 'BUILD', root), \
                    patch.object(sys, 'argv', ['psp.py', 'check-prx', str(source)]), \
                    patch.object(psp, 'run') as run, patch.object(psp, 'build') as build:
                with self.assertRaisesRegex(ValueError, 'Missing or stale PRX'):
                    psp.main()
                run.assert_not_called()
                build.assert_not_called()
                self.assertFalse((root / 'prx').exists())

    def test_interactive_vsh_prepares_once_only_on_cache_miss(self):
        from argparse import Namespace
        args = Namespace(command='check-prx', start_vsh=True, console_state=True, umd=None)
        with patch.object(psp, 'prepare_prxs', side_effect=[psp.MissingPrx(), None, None]) as check:
            psp.start_prepared_vsh(args)
            phases = [c.args[0] for c in check.call_args_list]
            self.assertEqual([p.command for p in phases], ['check-prx', 'prepare-prx', 'check-prx'])
            self.assertEqual([p.start_vsh for p in phases], [True, False, True])
            self.assertFalse(phases[1].console_state)
            self.assertTrue(all(p.umd is None for p in phases))
        args.umd = 'disc.iso'
        with patch.object(psp, 'prepare_prxs', side_effect=psp.MissingPrx()) as check:
            with self.assertRaisesRegex(psp.MissingPrx, 'Prepare the disc'):
                psp.start_prepared_vsh(args)
            check.assert_called_once_with(args)
        # Another model's driver is prepared without touching the disc, whose own module is then checked again.
        missing = psp.MissingPrx()
        missing.variant = True
        with patch.object(psp, 'prepare_prxs', side_effect=[missing, None, None]) as check:
            psp.start_prepared_vsh(args)
            self.assertEqual([(c.args[0].command, c.args[0].umd) for c in check.call_args_list],
                             [('check-prx', 'disc.iso'), ('prepare-prx', None), ('check-prx', 'disc.iso')])
        with patch.object(psp, 'prepare_prxs') as check:
            psp.start_prepared_vsh(args)
            check.assert_called_once_with(args)
        with patch.object(psp, 'prepare_prxs', side_effect=ValueError('Invalid module')) as check:
            with self.assertRaisesRegex(ValueError, 'Invalid module'):
                psp.start_prepared_vsh(args)
            check.assert_called_once_with(args)

    def test_a_package_in_another_folder_continues_the_build_folder(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(psp, 'BUILD', Path(tmp)):
            cache = Path(tmp) / 'CMakeCache.txt'
            psp.leave_older_package()
            for home, kept in ((psp.ROOT, True), (Path(tmp), False), (Path(tmp) / 'deleted', False)):
                cache.write_text(f'CMAKE_GENERATOR:INTERNAL=Ninja\nCMAKE_HOME_DIRECTORY:INTERNAL={home.as_posix()}\n', encoding='utf-8')
                psp.leave_older_package()
                self.assertEqual(cache.exists(), kept, home)

    @unittest.skipUnless(os.name == 'nt', 'only Windows denies access to a file another program holds')
    def test_publication_waits_for_a_scanner_that_holds_a_new_file(self):
        import ctypes
        import threading
        import time
        kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel32.CreateFileW.restype = ctypes.c_void_p

        def hold(path, seconds=0.3):
            """Open a file or folder without sharing deletion, as an antivirus may, and close it later."""
            handle = kernel32.CreateFileW(str(path), 0x80000000, 1, None, 3, 0x02000000, None)
            self.assertNotEqual(handle, ctypes.c_void_p(-1).value)
            timer = threading.Timer(seconds, lambda: kernel32.CloseHandle(ctypes.c_void_p(handle)))
            timer.start()
            return timer

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'ready').mkdir()
            (root / 'ready/module').write_bytes(b'new')
            hold(root / 'ready/module')
            with self.assertRaises(PermissionError):
                os.replace(root / 'ready', root / 'installed')
            psp.replace(root / 'ready', root / 'installed')
            self.assertEqual((root / 'installed/module').read_bytes(), b'new')
            hold(root / 'installed')
            psp.remove_tree(root / 'installed')
            self.assertFalse((root / 'installed').exists())
            # A deleted file still open elsewhere leaves its folder "not empty" (WinError 145) until it is closed.
            with patch.object(psp.shutil, 'rmtree', side_effect=[OSError(errno.ENOTEMPTY, 'held', None, 145), None]) as remove:
                psp.remove_tree(root)
            self.assertEqual(remove.call_count, 2)
            with patch.object(psp, 'ACCESS_WAIT', 0):
                with psp.temporary_folder(dir=root) as folder:
                    timer = hold(folder)  # the folder stays behind, but the work done in it counts
            timer.join()
            started = time.monotonic()
            with patch.object(psp.subprocess, 'run', side_effect=[PermissionError(5, 'denied'), 'ran']):
                self.assertEqual(psp.execute(['new.exe']), 'ran')
            self.assertLess(time.monotonic() - started, 5)

    def test_prx_optimization_modes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / 'sample.prx'
            source.write_bytes(b'\x7fELF' + bytes(12) + b'\xa0\xff')
            generator = root / 'external/psprecomp' / ('psp_recomp' + psp.EXE)
            generator.parent.mkdir(parents=True)
            generator.write_bytes(b'fixture')
            (root / 'prx-abi.txt').write_text('a'*64 + '||.dll')
            source_sha = psp.sha_file(source)
            calls = []

            reject_registration = False

            def fake_run(command, **kw):
                command = [str(c) for c in command]
                if '--modules' in command:  # one field per line; the file goes away after the run
                    command += Path(command[command.index('--modules') + 1]).read_text(encoding='utf-8').splitlines()
                calls.append(command)
                if reject_registration and Path(command[0]).stem == 'psp-aot-check':
                    raise ValueError('registration failed')
                if '--auto' in command:
                    stage = Path(command[3])
                    (stage / 'generated_0.cpp').write_text('// unit')
                    (stage / 'auto_codegen_report.json').write_text(
                        json.dumps(dict(source_sha256=source_sha, load_base=command[4])))

            def fake_build(cmake, jobs, *targets):
                for target in targets:
                    (root / (target + '.dll')).write_bytes(target.encode() + str(len(calls)).encode())

            def prepared(mode):
                return [r for r in (root / 'prx').glob('*/receipt.json')
                        if psp.read_json(r)['identity']['optimization'] == mode]
            with patch.object(psp, 'LOCAL', root), patch.object(psp, 'BUILD', root), \
                    patch.object(psp.shutil, 'which', return_value='tool'), patch.object(psp, 'require_tools'), \
                    patch.object(psp, 'compiler_args', return_value=['-DCMAKE_CXX_COMPILER=clang-cl']), \
                    patch.object(psp, 'run', side_effect=fake_run), patch.object(psp, 'build', side_effect=fake_build):
                for mode, unit in (('diagnostic', '0x4000'), ('release', '0x1000')):
                    calls.clear()
                    with patch.object(sys, 'argv', ['psp.py', 'prepare-prx', str(source), '--optimization', mode]):
                        psp.main()
                    self.assertEqual(next(c for c in calls if '--auto' in c)[-1], unit)
                    self.assertTrue(any('-DPSP_NATIVE_PRX_OPTIMIZATION=' + mode in c for c in calls))
                    self.assertEqual(len(prepared(mode)), 1)
                # A cold auto preparation would be diagnostic; a check reuses the verified Release image first.
                calls.clear()
                with patch.object(sys, 'argv', ['psp.py', 'check-prx', str(source)]):
                    psp.main()
                release = psp.read_json(prepared('release')[0])
                self.assertIn(release['artifact_sha256'], calls[-1])

                # Changing only the version still requires generation, a Ninja build and host registration.
                generated = prepared('release')[0].parent / 'generated'
                with patch.object(psp, 'VERSION', 'next-dev'):
                    calls.clear()
                    with patch.object(sys, 'argv', ['psp.py', 'check-prx', str(source)]):
                        with self.assertRaisesRegex(ValueError, 'Missing or stale PRX'):
                            psp.main()
                    self.assertFalse(calls)
                    with patch.object(sys, 'argv', ['psp.py', 'prepare-prx', str(source), '--optimization', 'release']):
                        psp.main()
                    self.assertTrue(any('--auto' in c for c in calls))
                    self.assertTrue(any('-DPSP_NATIVE_PRX_DIRS=' + generated.as_posix() in c for c in calls))
                    self.assertEqual(len(prepared('release')), 2)
                    self.assertEqual(psp.read_json(generated.parent / 'receipt.json'), release)
                    self.assertIn(psp.verified_prx(dict(release['identity'], version=psp.VERSION))[1], calls[-1])
                calls.clear()
                reject_registration = True
                with patch.object(psp, 'VERSION', 'rejected-dev'), \
                        patch.object(sys, 'argv', ['psp.py', 'prepare-prx', str(source), '--optimization', 'release']):
                    with self.assertRaisesRegex(ValueError, 'registration failed'):
                        psp.main()
                    self.assertTrue(any('-DPSP_NATIVE_PRX_DIRS=' + generated.as_posix() in c for c in calls))
                self.assertEqual(len(prepared('release')), 2)

    def test_prx_multi_module_generation_rejects_mismatched_report(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(psp, 'LOCAL', Path(tmp)):
            root = Path(tmp)
            jobs = []
            for n in range(3):
                source = root / f'{n}.prx'
                source.write_bytes(bytes(n+1))
                identity = dict(source=psp.sha_file(source), base=f'0x0880{n}000', optimization='diagnostic')
                jobs.append((identity, source, source.stem, root/f'{n}.dll'))

            def generate(command):
                _, source, _, stage, base, _ = command
                output = Path(stage)
                (output/'generated_0.cpp').write_text(source.name)
                psp.write_json(output/'auto_codegen_report.json', dict(
                    source_sha256=psp.sha_file(source), load_base=base if source.name != bad else '0x08000000'))

            with patch.object(psp, 'run', side_effect=generate):
                bad = '1.prx'
                with self.assertRaisesRegex(ValueError, 'identity mismatch'):
                    psp.generate_prx_inputs('tool', list(jobs), 2)
                self.assertFalse(list(root.rglob('receipt.json')))
                bad = None
                results = psp.generate_prx_inputs('tool', list(jobs), 2)
                self.assertEqual(len(results), len(jobs))
                for identity, target, generated in results:
                    self.assertEqual(generated, psp.prx_cache(identity)/'generated')
                    self.assertEqual((generated/'generated_0.cpp').read_text(), target+'.prx')

    def test_prx_incremental_inputs_require_exact_match(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(psp, 'LOCAL', Path(tmp)):
            identity = dict(version=psp.VERSION, generator='a', base='0x08000000', extension='.dll')
            old = dict(identity, version='previous-dev')
            generated = psp.prx_cache(old) / 'generated'
            generated.mkdir(parents=True)
            stage = Path(tmp) / 'stage'
            stage.mkdir()
            for directory in (stage, generated):
                (directory / 'generated_0.cpp').write_bytes(b'one')
            binary = Path(tmp) / 'target.dll'
            binary.write_bytes(b'module')
            digest = psp.sha_file(binary)
            library = generated.parent / (digest + '.dll')
            library.write_bytes(binary.read_bytes())
            psp.write_json(generated.parent / 'receipt.json', dict(identity=old, artifact_sha256=digest))
            builds = psp.prior_prx_builds()

            def match(**changes):
                return psp.matching_prx_sources(dict(identity, **changes), binary, stage, builds)

            self.assertEqual(match(), generated)
            self.assertEqual(match(generator='b'), generated)
            self.assertIsNone(match(core='other'))
            self.assertIsNone(match(base='0x08000100'))
            (stage / 'generated_0.cpp').write_bytes(b'two')
            self.assertIsNone(match(generator='b'))
            self.assertIsNone(match())
            (stage / 'generated_0.cpp').write_bytes(b'one')
            (generated / 'extra.cpp').touch()
            self.assertIsNone(match())
            (generated / 'extra.cpp').unlink()
            for path in (binary, library):
                path.write_bytes(b'broken')
                self.assertIsNone(match())
                path.write_bytes(b'module')
            (generated.parent / 'receipt.json').write_bytes(b'invalid')
            self.assertIsNone(match())

    def test_decrypted_index_import(self):
        text = (b'release:6.61:\nbuild:1,0:builder\nsystem:1@release_661,0x06060110:\n'
                b'vsh:p1@release_661,20141113:\ntarget:1:WorldWide\n')
        with tempfile.TemporaryDirectory() as tmp, patch.object(psp, 'LOCAL', Path(tmp) / 'local'):
            flash = Path(tmp) / 'F0'
            (flash / 'vsh/etc').mkdir(parents=True)
            container = bytearray(0x150 + 0x100)
            container[0xB0:0xB4] = len(text).to_bytes(4, 'little')
            container[0xD0:0xD4] = psp.INDEX_TAGS['01g'].to_bytes(4, 'little')
            (flash / 'vsh/etc/index_01g.dat').write_bytes(container)
            (flash / 'vsh/etc/version.txt').write_bytes(text)
            source = Path(tmp) / 'index_01g.dat'
            # Another model reads its own container, whose tag differs.
            (flash / 'vsh/etc/index_02g.dat').write_bytes(container)
            with self.assertRaisesRegex(ValueError, 'index_02g.dat is not'):
                psp.vsh_index(flash, 'psp-2000')
            container[0xD0:0xD4] = psp.INDEX_TAGS['02g'].to_bytes(4, 'little')
            (flash / 'vsh/etc/index_02g.dat').write_bytes(container)
            self.assertEqual(psp.vsh_index(flash, 'psp-2000')[0].name, 'index_02g.dat')
            container[0xD0:0xD4] = psp.INDEX_TAGS['01g'].to_bytes(4, 'little')
            # Without an import, the same installation's version.txt is the provisional plaintext.
            self.assertEqual(psp.vsh_index(flash)[1:], (flash / 'vsh/etc/version.txt', 'provisional version.txt'))
            (flash / 'vsh/etc/version.txt').write_bytes(text + b'x')
            self.assertIsNone(psp.vsh_index(flash))
            (flash / 'vsh/etc/version.txt').write_bytes(text.replace(b'release:6.61', b'release:6.60'))
            with self.assertRaisesRegex(ValueError, 'release'):
                psp.vsh_index(flash)
            (flash / 'vsh/etc/version.txt').write_bytes(text)
            for bad, message in ((text[:-1], 'declares'), (text.replace(b'6.61', b'6.60'), 'release'),
                                 (text.replace(b'target', b'tarxet'), 'Unexpected index line')):
                source.write_bytes(bad)
                with self.assertRaisesRegex(ValueError, message):
                    psp.import_index(flash, source)
            with self.assertRaisesRegex(ValueError, 'must be index_01g.dat'):
                psp.import_index(flash, flash / 'vsh/etc/version.txt')
            source.write_bytes(text)
            psp.import_index(flash, source)
            container_path, plain, basis = psp.vsh_index(flash)
            self.assertEqual(basis, 'imported')
            self.assertEqual((flash / 'vsh/etc/index_01g.dat').read_bytes(), container)  # left intact
            self.assertEqual(plain.read_bytes(), text)
            self.assertTrue(psp.read_json(plain.parent / 'receipt.json')['version_txt_equal'])
            plain.write_bytes(text.replace(b'WorldWide', b'WorldWidf'))
            with self.assertRaisesRegex(ValueError, 'receipt'):
                psp.vsh_index(flash)
            # A pin certifies version.txt for one model and container; a different version.txt is refused.
            plain.parent.joinpath('receipt.json').unlink()
            digest = hashlib.sha256(container).hexdigest()
            with patch.dict(psp.INDEX_VERSION_TXT, {('01g', digest): hashlib.sha256(text).hexdigest()}):
                self.assertEqual(psp.vsh_index(flash)[2], 'certified')
            with patch.dict(psp.INDEX_VERSION_TXT, {('01g', digest): 'f' * 64}):
                self.assertIsNone(psp.vsh_index(flash))

    def test_idstorage_import(self):
        # Synthetic leaves shaped by chkreg's rules; no console data.
        def leaf(fill):
            return bytes([fill]) * 0x200
        table = (0xF).to_bytes(4, 'little') + (0x80000000).to_bytes(4, 'little') + (1).to_bytes(4, 'little') + (0x70000000).to_bytes(4, 'little')
        region = bytes(psp.IDSTORAGE_REGION_TABLE) + table + bytes(0x200 - psp.IDSTORAGE_REGION_TABLE - len(table))

        def dump(root, leaves):
            root.mkdir(parents=True)
            for name, data in leaves.items():
                (root / name).write_bytes(data)
            return root
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            console = tmp / 'console'
            console.mkdir()
            # A console without IdStorage stays unformatted.
            self.assertIsNone(psp.console_idstorage(console))
            valid = {'0x0100.bin': leaf(1), '0x0120.bin': leaf(1), '0102.bin': region, '103': bytes(0x200),
                     '0x0104.bin': bytes(0x200), '0x0125.bin': bytes(0x200), '0x0106.bin': bytes(0x200), '0x0050.bin': leaf(5)}
            source = dump(tmp / 'valid', valid)
            before = {path.name: path.read_bytes() for path in source.iterdir()}
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                psp.import_idstorage(console, source)
            self.assertNotIn(hashlib.sha256(leaf(1)).hexdigest(), output.getvalue())
            self.assertIn('8 leaves; region table present; certificate leaf present', output.getvalue())
            # The source stays untouched; the console keeps exact copies under normalized names.
            self.assertEqual({path.name: path.read_bytes() for path in source.iterdir()}, before)
            stored = psp.console_idstorage(console)
            self.assertEqual((stored / '0102.bin').read_bytes(), region)
            self.assertEqual((stored / '0125.bin').read_bytes(), bytes(0x200))
            # Persistence: the same dump again is accepted; another console's dump is refused.
            with contextlib.redirect_stdout(io.StringIO()):
                psp.import_idstorage(console, source)
            other = dump(tmp / 'other', {**valid, '0x0050.bin': leaf(6)})
            with self.assertRaisesRegex(ValueError, 'different IdStorage'):
                psp.import_idstorage(console, other)
            # A stored leaf changed after import fails the manifest.
            (stored / '0050.bin').write_bytes(leaf(7))
            with self.assertRaisesRegex(ValueError, 'manifest'):
                psp.console_idstorage(console)
            # Inconsistent or incomplete dumps never reach a console.
            for name, leaves, error in (
                    ('short', {**valid, '0x0050.bin': bytes(0x1FF)}, '511 bytes'),
                    ('copy', {**valid, '0x0120.bin': leaf(2)}, 'differs from its copy'),
                    ('missing', {key: value for key, value in valid.items() if key != '0x0125.bin'}, 'Incomplete'),
                    ('end', {**valid, '0102.bin': bytes(0x200)}, 'end pair'),
                    ('key', {**valid, '0xFFF0.bin': bytes(0x200)}, 'outside the index'),
                    ('twice', {**valid, '50.bin': leaf(5)}, 'Duplicate'),
                    ('name', {**valid, 'notes.txt': b''}, 'Unexpected')):
                with self.assertRaisesRegex(ValueError, error):
                    psp.import_idstorage(tmp / name, dump(tmp / (name + '-dump'), leaves))
            # A dump without region leaves is valid; the console then has no region table.
            fresh = tmp / 'fresh'
            fresh.mkdir()
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                psp.import_idstorage(fresh, dump(tmp / 'plain', {'0x0050.bin': leaf(5)}))
            self.assertIn('region table absent; certificate leaf absent', output.getvalue())

    def test_model_modules(self):
        first, second = psp.vsh_modules(), psp.vsh_modules('psp-2000')
        self.assertEqual(first, psp.VSH_661_01G)
        def moved(base):  # the XMB's volatile partition and the end of its user partition are elsewhere with 64 MiB
            return 0x08400000 <= base < 0x08800000 or base >= 0x09000000
        self.assertEqual([(a, b) for a, b in zip(first, second) if a != b and not moved(a[0])],
                         [((0x08350000, 'kd/impose_01g.prx'), (0x08350000, 'kd/impose_02g.prx'))])
        shifted = {(base + (0x01800000 if base >= 0x09000000 else 0x03400000), path)
                   for base, path in first if moved(base)}
        self.assertEqual({b for a, b in zip(first, second) if moved(a[0])}, shifted)
        self.assertLess(max(base for base, _ in second), 0x0C000000)
        self.assertEqual(len(second), len(first))
        # Consoles with the same memory differ only in their own drivers.
        self.assertEqual([(a, b) for a, b in zip(second, psp.vsh_modules('psp-3000')) if a != b],
                         [((0x08350000, 'kd/impose_02g.prx'), (0x08350000, 'kd/impose_03g.prx'))])
        self.assertEqual([(a, b) for a, b in zip(second, psp.vsh_modules('psp-street')) if a != b],
                         [((0x08350000, 'kd/impose_02g.prx'), (0x08350000, 'kd/impose_11g.prx'))])
        # The PSP Go's package has other modules.
        go = psp.vsh_modules('psp-go')
        self.assertLessEqual({'kd/impose_05g.prx', 'vsh/module/slide_plugin.prx', 'vsh/module/bluetooth_plugin.prx'},
                             {path for _, path in go})

    def test_console_settings(self):
        with tempfile.TemporaryDirectory() as tmp:
            console = Path(tmp)
            # A new console takes the default region once; later boots keep it whatever disc is inserted.
            self.assertEqual(psp.console_settings(console, None), dict(model='01g', region='us'))
            self.assertEqual(psp.console_settings(console, None)['region'], 'us')
            self.assertEqual(psp.console_settings(console, 'us')['region'], 'us')
            with self.assertRaisesRegex(ValueError, 'created with region us'):
                psp.console_settings(console, 'none')
            # Another model is another console.
            with self.assertRaisesRegex(ValueError, 'Invalid console settings'):
                psp.console_settings(console, None, 'psp-2000')
            # A console created without IdStorage stays without it.
            other = console / 'other'
            other.mkdir()
            self.assertEqual(psp.console_settings(other, 'none')['region'], 'none')
            self.assertEqual(psp.console_settings(other, None)['region'], 'none')
            (other / 'console.json').write_text('{"model": "01g", "region": "jp"}')
            with self.assertRaisesRegex(ValueError, 'Invalid console settings'):
                psp.console_settings(other, None)

    def test_umd_game_module(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(psp, 'LOCAL', Path(tmp)):
            iso = Path(tmp) / 'game.iso'
            iso.write_bytes(b'synthetic disc')
            with self.assertRaisesRegex(ValueError, 'Import this UMD first'):
                psp.umd_game(iso)
            module = Path(tmp) / 'entry.elf'
            module.write_bytes(b'decrypted module')
            record = dict(sha256=psp.sha_file(iso), module=dict(path=psp.UMD_EXECUTABLE, local_path=str(module),
                                      sha256=hashlib.sha256(module.read_bytes()).hexdigest(),
                                      preparation=dict(source_sha256='c' * 64)))
            catalog = Path(tmp) / 'catalog'
            catalog.mkdir()
            psp.write_json(catalog / (hashlib.sha256(iso.read_bytes()).hexdigest() + '.json'), record)
            # The LoadExec check compares the disc's original (encrypted) module with the preparation's source.
            self.assertEqual(psp.umd_game(iso), (module, 'c' * 64))
            module.write_bytes(b'changed')
            with self.assertRaisesRegex(ValueError, 'no longer verifies'):
                psp.umd_game(iso)

    def test_prx_cache_identity(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(psp, 'LOCAL', Path(tmp)):
            identity = dict(source='a'*64, abi=1, version='1.0.0', core='b'*64,
                            base='0x09800000', extension='.dll')
            directory = psp.prx_cache(identity)
            directory.mkdir(parents=True)
            data = b'fixture'
            digest = hashlib.sha256(data).hexdigest()
            artifact = directory / (digest + '.dll')
            artifact.write_bytes(data)
            psp.write_json(directory / 'receipt.json', dict(identity=identity, artifact_sha256=digest))
            self.assertEqual(psp.verified_prx(identity), (artifact, digest))
            for key in ('source', 'abi', 'version', 'core', 'base'):
                self.assertIsNone(psp.verified_prx(dict(identity, **{key: 'changed'})))
            artifact.write_bytes(b'changed')
            self.assertIsNone(psp.verified_prx(identity))

    def test_vulkan_summary_preserves_stop_reason(self):
        stats = 'Vulkan GE: batches=0 triangles=0 inputs=0 software_batches=7187\n'
        with contextlib.redirect_stdout(io.StringIO()):
            for reason in ('Host requested session close', 'Unsupported savedata mode 5'):
                self.assertEqual(psp.session_ending([reason + '\n', stats, '\n']), reason)
            self.assertEqual(psp.session_ending([stats, 'psp-session: failure\n']), 'psp-session: failure')
            self.assertEqual(psp.session_ending([stats, 'psp-session: GE failure\n', '  gpr:\n',
                                                 '  (registers may be stale)\n']), 'psp-session: GE failure')

    def test_automatic_library_selection(self):
        with tempfile.TemporaryDirectory(prefix='psp-library-') as tmp, \
                patch.object(psp, 'LOCAL', Path(tmp)), contextlib.redirect_stdout(io.StringIO()):
            module = Path(tmp) / 'entry.elf'
            module.write_bytes(b'input')
            digest = psp.sha_file(module)
            base = '0x08804000'

            def select(mode):
                return psp.prepare_library('unused', module, digest, mode, base, 1)

            # Stop before any external tool. The cache key must use the concrete mode.
            with patch.object(psp, 'configure', side_effect=InterruptedError) as configure:
                with self.assertRaises(InterruptedError):
                    select('auto')
                configure.assert_called_once_with('unused', optimization='diagnostic')
            diagnostic, = (Path(tmp) / 'prepared').iterdir()
            release = diagnostic.parent / 'other'
            lock = psp.ROOT / 'deps.lock.json'
            for directory, mode in [(release, 'release'), (diagnostic, 'diagnostic')]:
                (directory / 'generated').mkdir(parents=True)
                (directory / 'generated/generated_registry.cpp').touch()
                (directory / 'module.elf').write_bytes(module.read_bytes())
                library = directory / 'module.lib'
                library.write_bytes(mode.encode())
                psp.write_json(directory / 'receipt.json', dict(
                    schema_version=1, stage='compiled_module', host=psp.HOST,
                    configuration='Release', source_module_sha256=digest, load_base=base,
                    aot_optimization=mode, fp_model=psp.FP_MODEL, artifact_sha256=psp.sha_file(library),
                    recompiler_revision=json.loads(lock.read_text(encoding='utf-8'))['dependencies'][0]['revision'],
                    integration_inputs=[dict(path=lock.name, sha256=psp.sha_file(lock))]))
            self.assertEqual(select('auto'), (release, False))
            self.assertEqual(select('diagnostic'), (diagnostic, False))
            (release / 'module.lib').write_bytes(b'damaged')
            self.assertEqual(select('auto'), (diagnostic, False))
            with patch.object(psp, 'configure', side_effect=InterruptedError) as configure:
                with self.assertRaises(InterruptedError):
                    select('release')
                configure.assert_called_once_with('unused', optimization='release')

    def test_preparation(self):
        with tempfile.TemporaryDirectory(prefix='psp-container-') as root:
            work = Path(root) / 'ação-玩家'
            work.mkdir()
            tool = work / 'tool.exe'
            tool.write_bytes(b'owned tool identity')
            tool_sha = hashlib.sha256(tool.read_bytes()).hexdigest()
            source, output = work / 'source.psp', work / 'output.elf'
            elf = bytearray(52)
            elf[:7] = b'\x7fELF\x01\x01\x01'
            elf[16:20] = b'\xa0\xff\x08\x00'
            header = bytearray(0x160)
            header[:4] = b'~PSP'
            header[0x28:0x2c] = len(elf).to_bytes(4, 'little')
            header[0x2c:0x30] = len(header).to_bytes(4, 'little')
            source.write_bytes(header)

            def external(args, **kwargs):
                self.assertEqual(args, [str(tool), '-o', 'module.elf', 'module.psp'])
                self.assertEqual((kwargs['cwd'] / 'module.psp').read_bytes(), header)
                (kwargs['cwd'] / 'module.elf').write_bytes(elf)
                return subprocess.CompletedProcess(args, 0)

            with patch.dict(os.environ, PSP_NATIVE_DECRYPT_TOOL=str(tool)), patch.object(psp, 'DECRYPT_TOOL_SHA256', tool_sha):
                with patch.object(psp.subprocess, 'run', side_effect=external) as call:
                    receipt = psp.unpack_psp(source, output)
                    self.assertEqual(output.read_bytes(), elf)
                    self.assertEqual(receipt['source_sha256'], psp.sha_file(source))
                    self.assertEqual(receipt['artifact_sha256'], psp.sha_file(output))
                    self.assertEqual(receipt['tool_sha256'], tool_sha)
                    with self.assertRaisesRegex(ValueError, 'already exists'):
                        psp.unpack_psp(source, output)
                    self.assertEqual(output.read_bytes(), elf)
                    output.unlink()
                    for at, value in ((0, 0), (0x28, 0), (0x2c, 0)):
                        invalid = header.copy()
                        invalid[at] = value
                        source.write_bytes(invalid)
                        call.reset_mock()
                        with self.assertRaises(ValueError):
                            psp.unpack_psp(source, output)
                        call.assert_not_called()
                        self.assertFalse(output.exists())
                    source.write_bytes(header)
                    elf[18] = 3
                    with self.assertRaisesRegex(ValueError, 'MIPS ELF32'):
                        psp.unpack_psp(source, output)
                    self.assertFalse(output.exists())
                    elf[18] = 8
                    elf.append(0)
                    with self.assertRaisesRegex(ValueError, 'unexpected module size'):
                        psp.unpack_psp(source, output)
                    elf.pop()
                    call.side_effect = subprocess.TimeoutExpired('owned tool', 30)
                    with self.assertRaises(subprocess.TimeoutExpired):
                        psp.unpack_psp(source, output)
                    self.assertFalse(output.exists())
                    call.side_effect = lambda args, **kwargs: subprocess.CompletedProcess(args, 1)
                    with self.assertRaisesRegex(ValueError, 'preparation failed'):
                        psp.unpack_psp(source, output)
                    self.assertFalse(output.exists())

                    def changed_tool(args, **kwargs):
                        result = external(args, **kwargs)
                        tool.write_bytes(b'changed')
                        return result

                    call.side_effect = changed_tool
                    with self.assertRaisesRegex(ValueError, 'inputs changed'):
                        psp.unpack_psp(source, output)
                    self.assertFalse(output.exists())
                with self.assertRaisesRegex(ValueError, 'verified pspdecrypt'):
                    psp.decryption_tool()
            self.assertEqual(source.read_bytes(), header)
            self.assertEqual(sorted(p.name for p in work.iterdir()), ['source.psp', 'tool.exe'])

    def test_disc_without_menu_entry_cannot_import_an_unrelated_module(self):
        with tempfile.TemporaryDirectory() as tmp:
            iso = Path(tmp) / 'disc.iso'
            iso.write_bytes(b'synthetic')
            entries = [dict(path=name, format='elf', size=6) for name in (psp.DIRECT_EXECUTABLE, 'DATA.PSP', 'module')]
            with patch.object(psp, 'inspect', return_value=dict(container='iso9660', entries=entries)):
                info = psp.identify(iso)
                self.assertIsNone(info['module'])
                self.assertEqual(info['reason'], 'no-boot-module')

    def test_disc_menu_and_direct_modules_stay_distinct(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(psp, 'LOCAL', Path(tmp)), \
                patch.object(psp, 'inspector', return_value='inspector'), contextlib.redirect_stdout(io.StringIO()):
            iso = Path(tmp) / 'game.iso'
            iso.write_bytes(b'synthetic disc')
            digest = psp.sha_file(iso)
            index = Path(tmp) / 'catalog' / (digest + '.json')
            direct = dict(path=psp.DIRECT_EXECUTABLE, format='elf', size=6)
            menu = dict(path=psp.UMD_EXECUTABLE, format='encrypted_or_compressed_psp', size=4)

            def inventory(_):
                return dict(container='iso9660', entries=[direct.copy(), menu.copy()])

            def extract(args, **kwargs):
                Path(args[-1]).write_bytes({direct['path']: b'direct', menu['path']: b'menu'}[args[-2]])
                return subprocess.CompletedProcess(args, 0)

            with patch.object(psp, 'inspect', side_effect=inventory), patch.object(psp, 'decryption_tool') as provider, \
                    patch.object(psp.subprocess, 'run', side_effect=extract) as extraction:
                self.assertEqual(psp.identify(iso)['module'], menu)
                provider.return_value = None
                unavailable = psp.identify(iso)
                self.assertIsNone(unavailable['module'])
                self.assertEqual(unavailable['umd_entry'], menu)
                self.assertEqual(unavailable['reason'], 'encrypted-executable')
                offline = patch.object(psp, 'install_decryption_tool', side_effect=ValueError('no connection'))
                with offline, self.assertRaisesRegex(ValueError, 'no connection'):
                    psp.import_content(iso)
                self.assertFalse(index.exists())
                extraction.assert_not_called()
                # Emulate the catalog previously written by a direct-only import.
                original = index.with_suffix('') / 'entry.elf'
                original.parent.mkdir(parents=True)
                original.write_bytes(b'direct')
                legacy = dict(sha256=digest, module=dict(direct, local_path=str(original), sha256=psp.sha_file(original)))
                psp.write_json(index, legacy)
                old = index.read_bytes()
                with self.assertRaisesRegex(psp.MissingPrx, 'BOOT.BIN'):
                    psp.umd_game(iso)
                with offline, self.assertRaisesRegex(ValueError, 'no connection'):
                    psp.umd_game(iso, prepare=True)
                self.assertEqual(index.read_bytes(), old)
                extraction.assert_not_called()
                menu['format'] = 'elf'
                with self.assertRaisesRegex(ValueError, 'changed'):
                    psp.import_content(iso, umd_digest='0' * 64)
                prepared, source = psp.umd_game(iso, prepare=True)
                self.assertEqual(prepared.read_bytes(), b'menu')
                self.assertEqual(source, psp.sha_file(prepared))
                self.assertEqual(original.read_bytes(), b'direct')
                self.assertEqual(psp.umd_game(iso), (prepared, source))
                self.assertEqual(extraction.call_count, 1)
                self.assertEqual(extraction.call_args.args[0][-2], psp.UMD_EXECUTABLE)
                self.assertEqual(psp.import_content(iso)['module']['local_path'], str(prepared))
                menu['format'] = 'unknown'
                with self.assertRaisesRegex(ValueError, 'EBOOT.BIN'):
                    psp.import_content(iso)
                self.assertEqual(psp.umd_game(iso), (prepared, source))
                psp.write_json(index, dict(legacy, sha256='0' * 64))
                with self.assertRaisesRegex(ValueError, 'different image'):
                    psp.umd_game(iso, prepare=True)

    def test_identification_and_import(self):
        with tempfile.TemporaryDirectory(prefix='psp-import-') as root:
            source = Path(root) / 'input.psp'
            source.write_bytes(b'~PSP' + bytes(0x150))
            entry = dict(path='module', offset=0, size=source.stat().st_size, format='encrypted_or_compressed_psp')
            with patch.object(psp, 'inspect', return_value=dict(container='encrypted_or_compressed_psp', entries=[entry])), \
                    patch.object(psp, 'decryption_tool', return_value=None):
                self.assertEqual(psp.identify(source)['reason'], 'encrypted-executable')
            with patch.object(psp, 'inspect', return_value=dict(container='pbp', entries=[entry, dict(path='DATA.PSAR')])), \
                    patch.object(psp, 'decryption_tool') as tool:
                self.assertEqual(psp.identify(source)['reason'], 'firmware-not-bootable')
                tool.assert_not_called()
            with patch.object(psp, 'inspect', return_value=dict(container='encrypted_or_compressed_psp', entries=[entry])), \
                    patch.object(psp, 'decryption_tool', return_value=Path('tool')), \
                    patch.object(psp, 'LOCAL', Path(root) / 'data'), patch.object(psp, 'inspector', return_value='inspector'):
                self.assertEqual(psp.identify(source)['module'], entry)
                elf = b'owned prepared ELF'

                def extract(args, **kwargs):
                    Path(args[-1]).write_bytes(source.read_bytes())
                    return subprocess.CompletedProcess(args, 0)

                def unpack(src, dest):
                    dest.write_bytes(elf)
                    return dict(source_sha256=psp.sha_file(src), artifact_sha256=psp.sha_file(dest))

                with patch.object(psp.subprocess, 'run', side_effect=extract), patch.object(psp, 'unpack_psp', side_effect=unpack), \
                        contextlib.redirect_stdout(io.StringIO()):
                    record = psp.import_content(source)
                    module = Path(record['module']['local_path'])
                    self.assertEqual(module.read_bytes(), elf)
                    self.assertEqual(psp.import_content(source)['module']['sha256'], psp.sha_file(module))
                    module.write_bytes(b'preserved previous output')
                    with self.assertRaisesRegex(ValueError, 'Existing module differs'):
                        psp.import_content(source)
                    self.assertEqual(module.read_bytes(), b'preserved previous output')
                    self.assertEqual(sorted(p.name for p in module.parent.iterdir()), ['entry.elf'])


if __name__ == '__main__':
    unittest.main()
