"""Prepare freely licensed Freedoom data for the optimized Pico Doom converter.

This first integration step keeps one map and explicitly replaces background
music with silent MUS scores. Sound-effect lumps are retained. It does not
implement SD runtime paging or install anything on a connected device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess


def read_wad(path):
    data = path.read_bytes()
    if len(data) < 12:
        raise ValueError("Truncated WAD header")
    magic, count, directory = struct.unpack_from("<4sII", data)
    if magic not in (b"IWAD", b"PWAD") or count > 100000:
        raise ValueError("Unsupported WAD header")
    if directory > len(data) or count * 16 > len(data) - directory:
        raise ValueError("Directory outside WAD")
    entries = []
    for index in range(count):
        offset, size, name = struct.unpack_from("<II8s", data, directory + index * 16)
        if offset > len(data) or size > len(data) - offset:
            raise ValueError("Lump outside WAD")
        entries.append((name.rstrip(b"\0"), data[offset:offset + size]))
    return entries


def write_wad(entries, destination):
    payload = bytearray(b"IWAD" + bytes(8))
    directory = bytearray()
    for name, contents in entries:
        directory.extend(struct.pack("<II8s", len(payload), len(contents), name))
        payload.extend(contents)
    struct.pack_into("<II", payload, 4, len(entries), len(payload))
    payload.extend(directory)
    destination.write_bytes(payload)


def reduce_to_map(entries, selected):
    map_lumps = {b"THINGS", b"LINEDEFS", b"SIDEDEFS", b"VERTEXES", b"SEGS",
                 b"SSECTORS", b"NODES", b"SECTORS", b"REJECT", b"BLOCKMAP"}
    result = []
    found = False
    keep_map = True
    music_count = 0
    # A valid empty MUS score contains a single score-end event.
    silent_mus = struct.pack("<4s6H", b"MUS\x1a", 1, 16, 1, 0, 0, 0) + b"\x60"
    for name, contents in entries:
        if re.fullmatch(rb"E[1-9]M[1-9]|MAP[0-9][0-9]", name):
            keep_map = name == selected
            found |= keep_map
            if keep_map:
                result.append((name, contents))
            continue
        if name in map_lumps:
            if keep_map:
                result.append((name, contents))
            continue
        keep_map = True
        if name.startswith(b"D_") and contents.startswith((b"MThd", b"MUS\x1a")):
            contents = silent_mus
            music_count += 1
        result.append((name, contents))
    if not found:
        raise ValueError("Requested map is absent")
    return result, music_count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True, help="Official Freedoom Phase 1 IWAD")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--converter", type=Path, required=True, help="Pinned whd_gen executable")
    parser.add_argument("--map", default="E1M1")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    input_path = args.input.resolve()
    converter = args.converter.resolve()
    selected = args.map.upper().encode("ascii")
    if not re.fullmatch(rb"E[1-9]M[1-9]", selected):
        parser.error("Select an episode map, for example E1M1")
    entries = read_wad(input_path)
    reduced, music_count = reduce_to_map(entries, selected)
    candidate = (args.out / "freedoom-test-nomusic.wad").resolve()
    if candidate == input_path:
        parser.error("Output must differ from the original IWAD")
    write_wad(reduced, candidate)
    converted = (args.out / "freedoom-test.whd").resolve()
    if converted.exists():
        converted.unlink()
    completed = subprocess.run([str(converter), str(candidate), str(converted), "-no-super-tiny"],
                               cwd=args.out.resolve(), stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, check=False)
    (args.out / "converter.log").write_bytes(completed.stdout)
    size = converted.stat().st_size if converted.exists() else None
    # Baseline doom_tiny_nost reserves code below 0x48000 and 4 KiB settings.
    capacity = 2 * 1024 * 1024 - 0x48000 - 4096
    report = {
        "input_sha256": hashlib.sha256(input_path.read_bytes()).hexdigest(),
        "map": args.map.upper(), "source_lumps": len(entries), "test_lumps": len(reduced),
        "music_replaced_with_silence": music_count,
        "sound_effects": "retained", "converter_exit": completed.returncode,
        "resource_bytes": size, "baseline_resource_capacity": capacity,
        "fits_baseline_resource_region": completed.returncode == 0 and size is not None and size <= capacity,
        "runtime_sd_paging": False,
        "notes": "Preparation test only. Target startup, controls, DAC and runtime memory remain unverified."
    }
    (args.out / "preparation.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    return 0 if report["fits_baseline_resource_region"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
