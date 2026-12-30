"""Read-only identification for the desktop launcher.

Each path goes through the project's own importer (scripts/psp.py identify, which runs
the C++ content reader); one JSON object is printed per line. Nothing is written and
nothing is executed: metadata describes the file, it is not compatibility evidence.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from psp import identify  # noqa: E402  (the importer the CLI uses)

# Third letter of a PSP product code (ULUS10380 -> U): the disc's sales region.
REGIONS = {'U': ('NTSC-U', 'North America'), 'E': ('PAL', 'Europe'), 'J': ('NTSC-J', 'Japan'),
           'A': ('ASIA', 'Asia'), 'K': ('NTSC-KR', 'South Korea'), 'H': ('ASIA', 'Hong Kong')}
SUFFIXES = {'.iso', '.pbp', '.elf', '.prx'}


def size_text(n):
    for unit, scale in (('GiB', 1 << 30), ('MiB', 1 << 20), ('KiB', 1 << 10)):
        if n >= scale:
            return f'{n / scale:.1f} {unit}'
    return f'{n} bytes'


def display_title(path):
    """File name without dump tags: 'Game (USA) (En,Fr)' -> 'Game'."""
    return re.sub(r'\s*[\(\[][^\)\]]*[\)\]]', '', path.stem).strip() or path.stem


def clean(text):
    return ' '.join(str(text).replace('™', '').replace('®', '').split())


def probe(name):
    path = Path(name)
    record = dict(path=name)
    try:
        if path.suffix.lower() not in SUFFIXES:
            raise ValueError('Not an ISO, PBP, ELF or PRX file')
        info = identify(path)
        sfo = info['sfo']
        code = str(sfo.get('DISC_ID', ''))
        region = REGIONS.get(code[2:3]) if re.fullmatch(r'[A-Z]{4}\d{5}', code) else None
        details = []
        if info['kind'] == 'firmware':
            version = str(sfo.get('UPDATER_VER', ''))
            go = str(sfo.get('BOOTABLE')) == '2'  # the package's own model group; 1 is every console with a drive
            record.update(kind='firmware', role='system-update-go' if go else 'system-update', system='psp', title=clean(sfo.get('TITLE', display_title(path))),
                          headerTitle=version, status=info['status'], reason=dict(code=info['reason'], arg=version),
                          badges=['System update'] + ([version] if version else []) + (['PSP Go'] if go else []))
            details = [dict(label='Update version', value=version or '—'), dict(label='Package', value='PBP with DATA.PSAR')]
        else:
            umd = info['container'] == 'iso9660'
            title = clean(sfo.get('TITLE', '')) or display_title(path)
            module = info['module']
            record.update(kind='game', system='psp' if umd else 'homebrew', title=title, headerTitle=code,
                          region=region[0] if region else '', status=info['status'],
                          reason=dict(code=info['reason'], arg='') if info['reason'] else {},
                          badges=['UMD' if umd else info['container'].upper()] +
                                 (['Plain ELF'] if module and module['format'] == 'elf' else
                                  ['Encrypted'] if module or info['reason'] == 'encrypted-executable' else []))
            details = [dict(label='Title', value=title), dict(label='Product code', value=code or '—', mono=True),
                       dict(label='Region', value=region[1] if region else '—'),
                       dict(label='Disc version', value=str(sfo.get('DISC_VERSION', '—'))),
                       dict(label='Firmware the disc requires', value=str(sfo.get('PSP_SYSTEM_VER', '—'))),
                       dict(label='Boot module', value=module['path'] if module else '—', mono=True)]
            if module:
                details.append(dict(label='Module size', value=size_text(module['size'])))
            menu = info.get('umd_entry')
            if menu and (not module or module['path'] != menu['path']):
                details.append(dict(label='PSP menu executable', value=menu['path'], mono=True))
        details += [dict(label='Container', value=info['container']), dict(label='File size', value=size_text(info['size'])),
                    dict(label='Entries', value=str(info['entry_count'])), dict(label='SHA-256', value=info['sha256'], mono=True)]
        record.update(sha256=info['sha256'], details=details, icon=info['icon'], ok=True)
    except (OSError, ValueError, KeyError, IndexError, UnicodeDecodeError) as error:
        record.update(ok=False, error=str(error))
    return record


if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8')
    for argument in sys.argv[1:]:
        print(json.dumps(probe(argument), ensure_ascii=False), flush=True)
