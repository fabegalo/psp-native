"""Synthetic launcher test content: a minimal ISO9660 image laid out like a UMD, an
encrypted-looking one, a homebrew PBP and a system-update-shaped PBP. None of it is
PSP software (the ELF is a bare header); it only exercises identification."""
import json
import locale
import shutil
import struct
import sys
import zlib
from pathlib import Path

SECTOR = 2048


def both32(v):
    return struct.pack('<I', v) + struct.pack('>I', v)


def sfo(values):
    """PARAM.SFO with UTF-8 strings (0x0204) and 32-bit integers (0x0404)."""
    keys, data, index = b'', b'', b''
    for name, value in values.items():
        raw = struct.pack('<I', value) if isinstance(value, int) else value.encode() + b'\0'
        size = 4 if isinstance(value, int) else (len(raw) + 3) // 4 * 4
        index += struct.pack('<HHIII', len(keys), 0x0404 if isinstance(value, int) else 0x0204, len(raw), size, len(data))
        keys += name.encode() + b'\0'
        data += raw.ljust(size, b'\0')
    keys = keys.ljust((len(keys) + 3) // 4 * 4, b'\0')
    start = 20 + len(index)
    return b'\0PSF' + struct.pack('<IIII', 0x101, start, start + len(keys), len(values)) + index + keys + data


def png(width, height, rgb):
    chunk = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    rows = b''.join(b'\0' + bytes(rgb) * width for _ in range(height))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


ELF = b'\x7fELF\x01\x01\x01' + bytes(9) + struct.pack('<HHI', 2, 8, 1) + bytes(28)  # ELF32 MIPS header only


def record(name, sector, size, directory):
    name = name.encode() if isinstance(name, str) else name
    body = (both32(sector) + both32(size) + bytes(7) + bytes([2 if directory else 0, 0, 0]) +
            struct.pack('<H', 1) + struct.pack('>H', 1) + bytes([len(name)]) + name)
    body = bytes([33 + len(name) + (len(name) + 1) % 2]) + b'\0' + body
    return body.ljust(body[0], b'\0')


def iso(files):
    """ISO9660 with PSP_GAME/{PARAM.SFO,ICON0.PNG,SYSDIR/<boot>} (one sector per file at most)."""
    root, game, sysdir = 18, 19, 20
    layout, sector = {}, 21
    for path, data in files.items():
        layout[path] = (sector, data)
        sector += max(1, (len(data) + SECTOR - 1) // SECTOR)
    image = bytearray(sector * SECTOR)

    def directory(at, own, parent, children):
        data = record(b'\0', own, SECTOR, True) + record(b'\1', parent, SECTOR, True)
        for name, (where, size, is_dir) in children.items():
            data += record(name if is_dir else name + ';1', where, size, is_dir)
        image[at * SECTOR:at * SECTOR + len(data)] = data

    entries = lambda prefix: {p[len(prefix):]: (s, len(d), False) for p, (s, d) in layout.items()
                              if p.startswith(prefix) and '/' not in p[len(prefix):]}
    directory(root, root, root, {'PSP_GAME': (game, SECTOR, True)})
    directory(game, game, root, {'SYSDIR': (sysdir, SECTOR, True), **entries('PSP_GAME/')})
    directory(sysdir, sysdir, game, entries('PSP_GAME/SYSDIR/'))
    for where, data in layout.values():
        image[where * SECTOR:where * SECTOR + len(data)] = data
    pvd = bytearray(SECTOR)
    pvd[0:7] = b'\x01CD001\x01'
    pvd[80:88] = both32(sector)
    pvd[128:132] = struct.pack('<H', SECTOR) + struct.pack('>H', SECTOR)
    pvd[156:190] = record(b'\0', root, SECTOR, True)
    image[16 * SECTOR:17 * SECTOR] = pvd
    image[17 * SECTOR:17 * SECTOR + 7] = b'\xffCD001\x01'
    return bytes(image)


def pbp(sections):
    names = ['PARAM.SFO', 'ICON0.PNG', 'ICON1.PMF', 'PIC0.PNG', 'PIC1.PNG', 'SND0.AT3', 'DATA.PSP', 'DATA.PSAR']
    offsets, body, at = [], b'', 40
    for name in names:
        offsets.append(at + len(body))
        body += sections.get(name, b'')
    return b'\0PBP' + struct.pack('<I', 0x10000) + struct.pack('<8I', *offsets) + body


# A saved language other than the system's shows whether the window applies it at start.
def settings(root):
    language = 'en' if (locale.getlocale()[0] or '').lower().startswith(('pt', 'portuguese')) else 'pt-BR'
    (root / 'data').mkdir(parents=True)
    (root / 'data/settings.json').write_text(json.dumps({'schema': 1, 'language': language}), encoding='utf-8')


if __name__ == '__main__':
    root = Path(sys.argv[1])
    shutil.rmtree(root, ignore_errors=True)
    settings(root)
    games, homebrew, firmware = (root / 'content' / name for name in ('games', 'homebrew', 'firmware'))
    for folder in (games, homebrew / 'Launcher Homebrew', firmware):
        folder.mkdir(parents=True)
    game_sfo = sfo({'CATEGORY': 'UG', 'DISC_ID': 'ULUS99001', 'DISC_VERSION': '1.00', 'PSP_SYSTEM_VER': '3.52',
                    'TITLE': 'Launcher Test', 'PARENTAL_LEVEL': 1})
    (games / 'Launcher Test (USA).iso').write_bytes(iso({
        'PSP_GAME/PARAM.SFO': game_sfo, 'PSP_GAME/ICON0.PNG': png(144, 80, (26, 140, 255)), 'PSP_GAME/SYSDIR/EBOOT.BIN': ELF}))
    (games / 'Encrypted Test (Europe).iso').write_bytes(iso({
        'PSP_GAME/PARAM.SFO': sfo({'DISC_ID': 'UCES99002', 'TITLE': 'Encrypted Test'}),
        'PSP_GAME/SYSDIR/BOOT.BIN': ELF, 'PSP_GAME/SYSDIR/EBOOT.BIN': b'~PSP' + bytes(300)}))
    (games / 'Broken.iso').write_bytes(bytes(777))
    (games / 'notes.txt').write_text('ignored by folder scans\n')
    (homebrew / 'Launcher Homebrew' / 'EBOOT.PBP').write_bytes(pbp({
        'PARAM.SFO': sfo({'CATEGORY': 'MG', 'TITLE': 'Launcher Homebrew'}), 'DATA.PSP': ELF}))
    (firmware / 'EBOOT.PBP').write_bytes(pbp({
        'PARAM.SFO': sfo({'CATEGORY': 'MG', 'TITLE': 'PSP Update ver 9.99', 'UPDATER_VER': '9.99'}), 'DATA.PSAR': b'PSAR' + bytes(64)}))
    print('fixtures:', root / 'content')
