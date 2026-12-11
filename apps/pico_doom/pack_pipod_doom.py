#!/usr/bin/env python3
"""Assemble and verify the three disjoint Proton Games → DOOM flash regions."""

import argparse
from pathlib import Path
import struct
import subprocess
import tempfile


ARM_SECURE = 0xE48BFF59
DATA = 0xE48BFF58
ABSOLUTE = 0xE48BFF57
PLAYER_START, PLAYER_LIMIT = 0x10000000, 0x10100000
DOOM_START, DOOM_LIMIT = 0x10730000, 0x1077F000
WHD_START, WHD_LIMIT = 0x10780000, 0x10F00000
A2_MARKER = 0x1077FF00


def read_blocks(path, family, low, high, absolute=None):
    result = {}
    abs_seen = []
    with path.open('rb') as stream:
        while block := stream.read(512):
            if len(block) != 512:
                raise ValueError(f'Incomplete UF2 block in {path}')
            magic0, magic1, flags, address, size, _, _, block_family = struct.unpack_from('<8I', block)
            if (magic0, magic1, struct.unpack_from('<I', block, 508)[0]) != (
                0x0A324655, 0x9E5D5157, 0x0AB16F30,
            ):
                raise ValueError(f'Invalid UF2 block in {path}')
            if block_family == ABSOLUTE and address == absolute and size == 256:
                abs_seen.append(address)
                continue
            if flags != 0x2000 or block_family != family or size != 256:
                raise ValueError(f'Unexpected UF2 block type in {path}')
            if address % size or not low <= address <= high - size or address in result:
                raise ValueError(f'Unexpected or duplicate address {address:#x} in {path}')
            result[address] = block[32:32 + size]
    if not result or len(abs_seen) != (absolute is not None):
        raise ValueError(f'Missing payload or incorrect A2 marker in {path}')
    return result


def verify_image(blocks, origin, limit):
    if min(blocks) != origin:
        raise ValueError(f'Executable has the wrong link address; expected {origin:#x}')
    stack, reset = struct.unpack_from('<II', blocks[origin])
    if not 0x20000000 < stack <= 0x20082000 or not reset & 1 or not origin <= reset < limit:
        raise ValueError(f'Invalid initial stack or reset vector at {origin:#x}')
    first_page = b''.join(blocks.get(addr, b'\xff' * 256) for addr in range(origin, origin + 4096, 256))
    for offset in range(0, len(first_page) - 7, 4):
        marker, item = struct.unpack_from('<II', first_page, offset)
        if marker == 0xFFFFDED3 and item & 0xFF == 0x42:
            return
    raise ValueError(f'No RP2350 IMAGE_DEF in the first 4 KiB at {origin:#x}')


def package(picotool, player, doom, whd, output, firmware_only):
    def uf2(*args):
        subprocess.run([picotool, 'uf2', *map(str, args)], check=True)

    with tempfile.TemporaryDirectory(dir=output.resolve().parent) as temp:
        work = Path(temp)
        player_uf2, doom_uf2 = work / 'player.uf2', work / 'doom.uf2'
        payload_uf2, final_uf2 = work / 'payload.uf2', work / 'combined.uf2'
        uf2('convert', player, player_uf2, '--family', 'rp2350-arm-s', '--platform', 'rp2350')
        uf2('convert', doom, doom_uf2, '--family', 'rp2350-arm-s', '--platform', 'rp2350')
        player_blocks = read_blocks(player_uf2, ARM_SECURE, PLAYER_START, PLAYER_LIMIT)
        doom_blocks = read_blocks(doom_uf2, ARM_SECURE, DOOM_START, DOOM_LIMIT)
        whd_blocks = read_blocks(whd, DATA, WHD_START, WHD_LIMIT)
        verify_image(player_blocks, PLAYER_START, PLAYER_LIMIT)
        verify_image(doom_blocks, DOOM_START, DOOM_LIMIT)
        if whd_blocks.get(WHD_START, b'')[:4] != b'IWHD':
            raise ValueError('Expected Freedoom WHD header')
        expected = player_blocks | doom_blocks
        uf2_args = ('--family', 'rp2350-arm-s', '--abs-block', hex(A2_MARKER))
        if firmware_only:
            uf2('combine', player_uf2, doom_uf2, final_uf2, *uf2_args)
        else:
            uf2('combine', player_uf2, doom_uf2, payload_uf2, '--family', 'rp2350-arm-s')
            uf2('combine', payload_uf2, whd, final_uf2, *uf2_args)
            expected |= whd_blocks
        actual = read_blocks(final_uf2, ARM_SECURE, PLAYER_START, WHD_LIMIT, absolute=A2_MARKER)
        if actual != expected:
            raise ValueError('Combined UF2 changed a payload or wrote outside its three regions')
        final_uf2.replace(output.resolve())


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--player', required=True, type=Path, help='PiPod launcher ELF')
    parser.add_argument('--doom', required=True, type=Path, help='relocated DOOM ELF')
    parser.add_argument('--whd', required=True, type=Path, help='prepared E1M1 data UF2')
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--picotool', default='picotool')
    parser.add_argument('--firmware-only', action='store_true', help='preserve already installed E1M1 data')
    opts = parser.parse_args()
    package(opts.picotool, opts.player, opts.doom, opts.whd, opts.out, opts.firmware_only)
    print(f'Verified combined UF2 blocks: {opts.out}')
