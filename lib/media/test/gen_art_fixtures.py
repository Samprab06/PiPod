#!/usr/bin/env python3
"""Fixtures for lib/media/test/art_host_test.c (album art decode).

Not needed by the firmware build: only the host test runs this, and everything
it writes (fixtures/, out/) is generated, not committed.

  python -I gen_art_fixtures.py --generate <repo_root> <fixtures_dir>
  python -I gen_art_fixtures.py --montage <out_dir>

--generate writes, into <fixtures_dir>:
  *.jpg / *.bin     the encoded album art inputs (baseline, progressive, PNG,
                    ID3-unsynchronised, base64 FLAC PICTURE wrapper)
  ref_<name>.rgb565 the Pillow reference: centre crop to a square, Image.BOX
                    resize to 120x120, quantised to RGB565 (little endian u16)
  b64.meta          "inner_offset inner_size text_size" for the base64 case

--montage turns out/dec_<name>.rgb565 (written by the C test) plus the
reference into out/<name>.png side-by-side images (reference left, decoded
right, 2x magnified) for eyeballing.
"""

import base64
import os
import struct
import sys

from PIL import Image

ART = 120
DEMO_ART = 6

try:
    BOX = Image.Resampling.BOX
except AttributeError:  # Pillow < 9.1
    BOX = Image.BOX


def _fit(img, width, height):
    return img.resize((width, height), Image.LANCZOS)


def _ref_rgb565(path):
    """Centre crop to a square + BOX resize to 120x120, as RGB565 LE bytes."""
    im = Image.open(path).convert("RGB")
    w, h = im.size
    side = min(w, h)
    left = (w - side) // 2
    top = (h - side) // 2
    crop = im.crop((left, top, left + side, top + side))
    ref = crop.resize((ART, ART), BOX)
    out = bytearray()
    px = ref.load()
    for y in range(ART):
        for x in range(ART):
            r, g, b = px[x, y]
            out += struct.pack("<H", ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
    return bytes(out)


def _write_ref(fixtures, name, jpeg_path):
    with open(os.path.join(fixtures, "ref_%s.rgb565" % name), "wb") as fh:
        fh.write(_ref_rgb565(jpeg_path))


def generate(repo_root, fixtures):
    os.makedirs(fixtures, exist_ok=True)
    os.makedirs(os.path.join(os.path.dirname(fixtures.rstrip("/\\")), "out"), exist_ok=True)

    art = []
    for i in range(DEMO_ART):
        art.append(Image.open(os.path.join(repo_root, "assets", "demo_art", "art_%d.png" % i)).convert("RGB"))

    # (name, source, size, save kwargs)
    cases = [
        ("j_120", 0, (120, 120), dict(quality=90, subsampling=2)),
        ("j_300_420", 1, (300, 300), dict(quality=90, subsampling=2)),
        ("j_300_444", 1, (300, 300), dict(quality=90, subsampling=0)),
        ("j_500", 2, (500, 500), dict(quality=88, subsampling=2)),
        ("j_640x480", 3, (640, 480), dict(quality=90, subsampling=2)),
        ("j_wide", 3, (320, 200), dict(quality=90, subsampling=2)),
        ("j_80", 4, (80, 80), dict(quality=92, subsampling=2)),
        ("j_odd", 2, (401, 301), dict(quality=90, subsampling=2)),
        ("j_big", 5, (1200, 800), dict(quality=85, subsampling=2)),
        ("j_tall", 4, (300, 500), dict(quality=90, subsampling=2)),
        ("j_pano", 3, (640, 100), dict(quality=90, subsampling=2)),
        ("j_tiny", 2, (3, 5), dict(quality=95, subsampling=2)),
    ]
    for name, src, size, kw in cases:
        path = os.path.join(fixtures, name + ".jpg")
        _fit(art[src], size[0], size[1]).save(path, "JPEG", **kw)
        _write_ref(fixtures, name, path)

    # Grayscale baseline.
    path = os.path.join(fixtures, "j_gray.jpg")
    _fit(art[5], 300, 300).convert("L").save(path, "JPEG", quality=90)
    _write_ref(fixtures, "j_gray", path)

    # Progressive JPEG: TJpgDec must reject it with MEDIA_ART_ERR_FORMAT.
    _fit(art[1], 300, 300).save(os.path.join(fixtures, "j_progressive.jpg"), "JPEG", quality=90,
                                progressive=True)

    # PNG: unsupported container, but also fed to the decoder as "JPEG" to
    # check that the SOI sniff rejects it.
    _fit(art[1], 300, 300).save(os.path.join(fixtures, "p_art.png"), "PNG")

    # Four flat quadrants: verifies channel order (native uint16 RGB565).
    quad = Image.new("RGB", (ART, ART))
    for x in range(ART // 2):
        for y in range(ART // 2):
            quad.putpixel((x, y), (232, 24, 24))                   # top left  red
            quad.putpixel((x + ART // 2, y), (24, 208, 32))        # top right green
            quad.putpixel((x, y + ART // 2), (28, 32, 216))        # bottom l  blue
            quad.putpixel((x + ART // 2, y + ART // 2), (240, 240, 240))  # white
    path = os.path.join(fixtures, "j_colors.jpg")
    quad.save(path, "JPEG", quality=95, subsampling=0)
    _write_ref(fixtures, "j_colors", path)

    # JPEG living at a non-zero file offset (APIC data inside an MP3, say).
    jpeg = open(os.path.join(fixtures, "j_300_420.jpg"), "rb").read()
    with open(os.path.join(fixtures, "raw_offset.bin"), "wb") as fh:
        fh.write(bytes([0xA5]) * 4096 + jpeg)
    _write_ref(fixtures, "raw_offset", os.path.join(fixtures, "j_300_420.jpg"))

    # ID3v2 unsynchronisation: insert 0x00 after every 0xFF.
    unsync = bytearray()
    for byte in jpeg:
        unsync.append(byte)
        if byte == 0xFF:
            unsync.append(0x00)
    with open(os.path.join(fixtures, "id3_unsync.bin"), "wb") as fh:
        fh.write(unsync)

    # FLAC PICTURE structure, base64 wrapped (Ogg METADATA_BLOCK_PICTURE),
    # wrapped at 76 columns to exercise whitespace skipping in the reader.
    mime = b"image/jpeg"
    desc = b""
    with Image.open(os.path.join(fixtures, "j_300_420.jpg")) as im:
        width, height = im.size
    picture = struct.pack(">I", 3)                      # picture type: front cover
    picture += struct.pack(">I", len(mime)) + mime      # MIME type
    picture += struct.pack(">I", len(desc)) + desc      # description
    picture += struct.pack(">IIII", width, height, 24, 0)  # width, height, depth, colors
    picture += struct.pack(">I", len(jpeg)) + jpeg      # picture data
    inner_offset = len(picture) - len(jpeg)
    text = base64.b64encode(picture).decode("ascii")
    text = "\n".join(text[i:i + 76] for i in range(0, len(text), 76)) + "\n"
    with open(os.path.join(fixtures, "b64.bin"), "w", encoding="ascii", newline="\n") as fh:
        fh.write(text)
    with open(os.path.join(fixtures, "b64.meta"), "w", encoding="ascii") as fh:
        fh.write("%d %d %d\n" % (inner_offset, len(jpeg), len(text)))
    _write_ref(fixtures, "b64", os.path.join(fixtures, "j_300_420.jpg"))
    _write_ref(fixtures, "id3_unsync", os.path.join(fixtures, "j_300_420.jpg"))
    return 0


def _montage(out_dir, name):
    dec = os.path.join(out_dir, "dec_%s.rgb565" % name)
    ref = os.path.join(out_dir, "ref_%s.rgb565" % name)
    if not os.path.exists(ref):
        ref = os.path.join(os.path.dirname(out_dir.rstrip("/\\")), "fixtures", "ref_%s.rgb565" % name)
    if not (os.path.exists(dec) and os.path.exists(ref)):
        return False
    combined = Image.new("RGB", (ART * 2 + 4, ART), (0, 0, 0))
    for i, path in enumerate((ref, dec)):
        data = open(path, "rb").read()
        im = Image.new("RGB", (ART, ART))
        px = im.load()
        for y in range(ART):
            for x in range(ART):
                v = struct.unpack_from("<H", data, (y * ART + x) * 2)[0]
                r = (v >> 11) & 0x1F
                g = (v >> 5) & 0x3F
                b = v & 0x1F
                px[x, y] = ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))
        combined.paste(im, (i * (ART + 4), 0))
    combined = combined.resize((combined.width * 2, combined.height * 2), Image.NEAREST)
    combined.save(os.path.join(out_dir, "%s.png" % name))
    return True


def montage(out_dir):
    made = 0
    for entry in sorted(os.listdir(out_dir)):
        if entry.startswith("dec_") and entry.endswith(".rgb565"):
            name = entry[len("dec_"):-len(".rgb565")]
            if _montage(out_dir, name):
                print("  wrote %s" % os.path.join(out_dir, name + ".png"))
                made += 1
    return 0 if made else 1


def main(argv):
    if len(argv) >= 4 and argv[1] == "--generate":
        return generate(argv[2], argv[3])
    if len(argv) >= 3 and argv[1] == "--montage":
        return montage(argv[2])
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
