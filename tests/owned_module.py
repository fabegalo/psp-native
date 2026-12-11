"""An owned, minimal PSP user module (no game code): its only thread returns at once.

The layout follows tests/codegen-import.ps1: one text segment at 0x08804000, a module
info record and one sceCtrl import stub, so analysis, AOT translation, native compilation
and a session start all run on content the project wrote itself."""
import struct


def owned_module():
    data = bytearray(0x6A0)

    def u16(at, value):
        struct.pack_into('<H', data, at, value)

    def u32(at, value):
        struct.pack_into('<I', data, at, value)

    data[0:7] = b'\x7fELF\x01\x01\x01'
    u16(16, 2); u16(18, 8); u32(20, 1); u32(24, 0x08804000); u32(28, 52); u32(32, 0x600)
    u16(40, 52); u16(42, 32); u16(44, 1); u16(46, 40); u16(48, 4); u16(50, 3)
    u32(52, 1); u32(56, 0x100); u32(60, 0x08804000); u32(64, 0x08804000)
    u32(68, 0x400); u32(72, 0x400); u32(76, 5); u32(80, 16)
    u32(0x108, 0x03E00008)  # entry: nop, nop, jr ra; the thread ends and the session closes
    u32(0x300, 0x03E00008)  # the sceCtrl stub the loader links
    data[0x184:0x184 + 11] = b'import_test'
    u32(0x1AC, 0x088040C0); u32(0x1B0, 0x088040D4)
    u32(0x1C0, 0x08804100); data[0x1C8] = 5; u16(0x1CA, 1); u32(0x1CC, 0x08804120); u32(0x1D0, 0x08804200)
    data[0x200:0x207] = b'sceCtrl'
    u32(0x220, 0x1F803938)
    names = b'\0.text\0.rodata.sceModuleInfo\0.shstrtab\0'
    data[0x500:0x500 + len(names)] = names
    u32(0x628, 1); u32(0x62C, 1); u32(0x630, 6); u32(0x634, 0x08804000); u32(0x638, 0x100); u32(0x63C, 16)
    u32(0x650, 7); u32(0x654, 1); u32(0x658, 2); u32(0x65C, 0x08804080); u32(0x660, 0x180); u32(0x664, 52)
    u32(0x678, 29); u32(0x67C, 3); u32(0x688, 0x500); u32(0x68C, len(names))
    return bytes(data)
