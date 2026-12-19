#!/usr/bin/env python3
"""Run lsslot's linked reader and CRC on synthetic ROM in a2emu65."""
import binascii
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
IMAGE = ROOT / 'build/bin/maux-llvm/lsslot.bin'
NM = ROOT / 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm'


def word(value):
    return value.to_bytes(2, 'little')


def run(tmp, symbols, mode, masked):
    # Same driver in main and aux for the switch to process bank 3.
    code = bytearray.fromhex('a9 03 8d 73 c0 8d 03 c0 8d 05 c0 8d 09 c0')
    code += bytes.fromhex('a2 f0 9a 64 00 a9 be 85 01')  # SP and C stack
    code += bytes([0x2C, 0x80 + mode, 0xC0]) * 2       # initial LC state
    code += bytes([0x78 if masked else 0x58])
    code += b'\xa9\xfb\x20' + word(symbols['lss_read_page'])
    for offset, dest in [(0xB3, 0), (0xC0, 1), (0xBF, 2)]:
        code += b'\xad' + word(symbols['lss_page'] + offset)
        code += b'\x8d' + word(0x300 + dest)
    code += b'\x20' + word(symbols['lss_rom_crc'])
    code += bytes.fromhex('8d 03 03 8e 04 03')          # CRC in A:X
    code += bytes.fromhex('ad 11 c0 8d 05 03 ad 12 c0 8d 06 03')
    # Try an LC write before selecting read-only RAM to inspect it.
    code += bytes.fromhex('a9 55 8d 00 d0')
    code += bytes([0x2C, 0x80 + (mode & 8), 0xC0])
    code += bytes.fromhex('ad 00 d0 8d 07 03 08 68 29 04 8d 08 03')
    (tmp / 'driver').write_bytes(code)
    # Cycle 180 lands in the first copy16. An unmasked IRQ there would
    # take the synthetic ROM vector instead of the normal LC vector.
    irq = ['--irq-at', '180'] if mode & 3 in (0, 3) else []
    output = subprocess.check_output([
        'a2emu65', '--load', f'aux3:0x800:{IMAGE}',
        '--load', f'main:0x6000:{tmp}/driver',
        '--load', f'aux3:0x6000:{tmp}/driver',
        '--load', f'rom:0xd000:{tmp}/rom', '--pc', '0x6000',
        *irq, '--max-cycles', '30000000', '--halt-pc', hex(0x6000 + len(code)),
        '--dump', 'aux3:0x300:9'], text=True)
    if 'HALT=HALT_PC' not in output or 'SP=$F0' not in output or 'R=A W=A ZP=A' not in output:
        raise SystemExit(output)
    return bytes.fromhex(output.split('aux3:$0300:')[1])


def main():
    symbols = {}
    for row in subprocess.check_output([NM, str(IMAGE) + '.elf'], text=True).splitlines():
        fields = row.split()
        if len(fields) == 3:
            symbols[fields[2]] = int(fields[0], 16)
    rom = bytearray((i * 97 + (i >> 8)) & 255 for i in range(0x3000))
    rom[0x2BB3], rom[0x2BC0], rom[0x2BBF] = 6, 0xE0, 0x31
    rom[0x2FFC:0x2FFE] = word(0x6000)  # a2emu65 installs --pc at RESET
    crc = binascii.crc_hqx(rom, 0xFFFF)
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        (tmp / 'rom').write_bytes(rom)
        for bank in (0, 8):
            for mode in range(4):
                for masked in (0, 4):
                    got = run(tmp, symbols, bank + mode, masked)
                    want = b'\x06\xe0\x31' + word(crc) + bytes([
                        0 if bank else 128, 128 if mode in (0, 3) else 0,
                        0x55 if mode & 1 else 0, masked])
                    if got != want:
                        raise SystemExit(f'LC switch C08{bank + mode:X}, I={masked}: '
                                         f'got {got.hex()}, expected {want.hex()}')
    print(f'lsslot ROM PASS: 16 LC/IRQ states, ID 06 E0 31, CRC {crc:04X}')


if __name__ == '__main__':
    main()
