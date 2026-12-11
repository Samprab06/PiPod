#!/usr/bin/env python3
"""Package a verified DOOM resource as a Proton data UF2."""

import argparse
import hashlib
from pathlib import Path
import struct
import subprocess

START = 0x10780000
CACHE_START = 0x10F00000
KNOWN_RESOURCES = {
    "d6fa8210c43bb29ec27f05b5368139da9d548c896965376a901b50465be53f07": "Freedoom E1M1",
    "a5c3339c52d3922efb4bbcb859b54a88771360ce2b4e8305cb963222d209e9b7": "DOOM shareware 1.9",
}
HEADER = struct.Struct("<8I")
UF2_DATA_FAMILY = 0xE48BFF58


def verify_uf2(path: Path, resource: bytes) -> None:
    blocks = (len(resource) + 255) // 256
    if path.stat().st_size != blocks * 512:
        raise ValueError("Unexpected UF2 size")
    with path.open("rb") as stream:
        for index in range(blocks):
            block = stream.read(512)
            offset = index * 256
            if HEADER.unpack_from(block) != (
                0x0A324655, 0x9E5D5157, 0x2000, START + offset,
                256, index, blocks, UF2_DATA_FAMILY,
            ) or struct.unpack_from("<I", block, 508)[0] != 0x0AB16F30:
                raise ValueError(f"Invalid UF2 header in block {index}")
            expected = resource[offset:offset + 256].ljust(256, b"\0")
            if block[32:288] != expected:
                raise ValueError(f"Unexpected UF2 payload in block {index}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--picotool", default="picotool")
    opts = parser.parse_args()
    resource = opts.input.read_bytes()
    resource_name = KNOWN_RESOURCES.get(hashlib.sha256(resource).hexdigest())
    if not resource_name or resource[:4] != b"IWHD":
        parser.error("Expected a verified Freedoom or DOOM shareware WHD")
    end = START + ((len(resource) + 255) & ~255)
    if end > CACHE_START:
        parser.error("Resource would overlap the PiPod library cache")
    subprocess.run([
        opts.picotool, "uf2", "convert", str(opts.input), "-t", "bin", str(opts.out),
        "-o", hex(START), "--family", "data", "--platform", "rp2350",
    ], check=True)
    verify_uf2(opts.out, resource)
    print(f"Verified {resource_name}: {len(resource):,} resource bytes, XIP [0x{START:08x}, 0x{end:08x})")
    print("This range overlaps the PiPod onboard song-pack reservation.")


if __name__ == "__main__":
    main()
