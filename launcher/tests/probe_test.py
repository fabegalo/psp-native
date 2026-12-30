"""probe.py reports the importer's view of each file and never modifies it."""
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from make_fixtures import pbp, sfo

content = Path(sys.argv[1])
probe = Path(__file__).resolve().parents[1] / 'probe.py'
files = sorted(p for p in content.rglob('*') if p.is_file())
before = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in files}
# A user's registered decryptor would make the encrypted fixture ready: probe without one.
with tempfile.TemporaryDirectory() as user:
    env = {k: v for k, v in os.environ.items() if k != 'PSP_NATIVE_DECRYPT_TOOL'}
    env.update(LOCALAPPDATA=user, XDG_DATA_HOME=user, HOME=user)
    # The PSP Go's own update package.
    go = Path(user) / 'go' / 'EBOOT.PBP'
    go.parent.mkdir()
    go.write_bytes(pbp({'PARAM.SFO': sfo({'CATEGORY': 'MG', 'UPDATER_VER': '6.61', 'BOOTABLE': 2}), 'DATA.PSAR': b'PSAR' + bytes(64)}))
    output = subprocess.run([sys.executable, str(probe)] + [str(p) for p in files] + [str(content / 'missing.iso'), str(go)],
                            check=True, capture_output=True, text=True, encoding='utf-8', env=env).stdout
records = {Path(r['path']).parent.name + '/' + Path(r['path']).name: r for r in map(json.loads, output.splitlines())}

game = records['games/Launcher Test (USA).iso']
assert game['ok'] and game['kind'] == 'game' and game['system'] == 'psp' and game['status'] == 'ready', game
assert game['title'] == 'Launcher Test' and game['headerTitle'] == 'ULUS99001' and game['region'] == 'NTSC-U', game
assert game['badges'] == ['UMD', 'Plain ELF'] and game['icon'] and game['icon']['size'] > 0, game
for row in ({'label': 'Boot module', 'value': 'PSP_GAME/SYSDIR/EBOOT.BIN', 'mono': True},
            {'label': 'Firmware the disc requires', 'value': '3.52'}, {'label': 'Container', 'value': 'iso9660'}):
    assert row in game['details'], (row, game)
encrypted = records['games/Encrypted Test (Europe).iso']
assert encrypted['ok'] and encrypted['status'] == 'unsupported' and encrypted['reason']['code'] == 'encrypted-executable', encrypted
assert encrypted['region'] == 'PAL', encrypted
assert encrypted['badges'] == ['UMD', 'Encrypted'], encrypted
assert any(d['value'] == 'PSP_GAME/SYSDIR/EBOOT.BIN' for d in encrypted['details']), encrypted
assert not any(d['value'] == 'PSP_GAME/SYSDIR/BOOT.BIN' for d in encrypted['details']), encrypted
homebrew = records['Launcher Homebrew/EBOOT.PBP']
assert homebrew['ok'] and homebrew['system'] == 'homebrew' and homebrew['status'] == 'ready', homebrew
assert homebrew['title'] == 'Launcher Homebrew' and homebrew['badges'] == ['PBP', 'Plain ELF'], homebrew
update = records['firmware/EBOOT.PBP']
assert update['ok'] and update['kind'] == 'firmware' and update['role'] == 'system-update', update
assert update['status'] == 'unsupported' and update['reason'] == {'code': 'firmware-not-bootable', 'arg': '9.99'}, update
go = records['go/EBOOT.PBP']
assert go['ok'] and go['role'] == 'system-update-go' and go['badges'] == ['System update', '6.61', 'PSP Go'], go
for name in ('games/Broken.iso', 'games/notes.txt', 'content/missing.iso'):
    assert not records[name]['ok'] and records[name]['error'], records[name]
assert before == {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in files}, 'probe modified its input'
print('probe: passed')
