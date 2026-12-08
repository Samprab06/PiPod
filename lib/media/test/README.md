# media metadata host test

Host-side tests for `lib/media/media_meta.c` (MP3 / FLAC / WAV / Ogg Vorbis /
Ogg Opus tag and stream-info extraction).  The parser is built for the RP2350
with no allocation and no libc dependencies beyond `memcpy`/`memset`.  The
comparison pass reads through a real `FILE*`-backed `media_source_t`
(fseek + fread per read, so the parser may not assume contiguous memory); the
robustness pass uses an in-memory source so it can truncate and mutate freely.

## 1. Generate the test media

```
python -I scripts/gen_test_media.py
```

Needs `ffmpeg` + `ffprobe` on `PATH` and Pillow.  It writes (not committed):

| file | what it exercises |
|---|---|
| `test_media/mp3_v23_id3v1_apic.mp3` | ID3v2.3 (ffmpeg) + ID3v1.1 + APIC JPEG |
| `test_media/mp3_vbr_v24_utf8.mp3` | VBR Xing + ID3v2.4 UTF-8 + footer + APIC |
| `test_media/mp3_v23_utf16.mp3` | hand-written ID3v2.3: extended header, UTF-16LE+BOM, non-ASCII/CJK, title > 64 bytes |
| `test_media/mp3_v22.mp3` | ID3v2.2 (TT2/TP1/TAL/TP2/TCO/TRK/TYE/PIC), genre `(13)` -> `Pop` |
| `test_media/mp3_unsync.mp3` | ID3v2.3 whole-tag unsynchronisation, 0xFF-laden JPEG art, Latin-1 0xFF text |
| `test_media/mp3_id3v1_only.mp3` | ID3v1.1 as the only tag |
| `test_media/mp3_notags.mp3` | no tag at all -> title falls back to the file name |
| `test_media/flac_vorbis_jpeg.flac` | STREAMINFO + VORBIS_COMMENT + PICTURE (JPEG) |
| `test_media/flac_png_art.flac` | FLAC PICTURE (PNG) |
| `test_media/wav_list_info.wav` | PCM s16le + LIST/INFO |
| `test_media/wav_id3_chunk.wav` | RIFF with a trailing `id3 ` chunk (ID3v2.3 + APIC) |
| `test_media/ogg_vorbis_art.ogg` | Vorbis + `METADATA_BLOCK_PICTURE` (base64 JPEG, contiguous in one page) |
| `test_media/ogg_vorbis_art_spanning.ogg` | same, but the base64 value alternates across ~14 pages (2048-byte pages) |
| `test_media/ogg_opus.opus` | Opus + `OpusTags`, no art |

`test_media/expected.json` has the authoritative tags as written plus the
ffprobe measurements and the expected layout; `test_media/expected.tsv` is the
same data flattened for the C test (the test compares against the TSV, the JSON
is for humans and for the simulator).

## 2. Build and run

Windows (MSYS2 UCRT64 gcc):

```
C:/msys64/ucrt64/bin/gcc -std=c11 -O2 -Wall -Wextra -I lib/media \
    lib/media/test/meta_host_test.c lib/media/media_meta*.c -o meta_host_test.exe
./meta_host_test.exe test_media
```

Linux/macOS:

```
cc -std=c11 -O2 -Wall -Wextra -I lib/media \
   lib/media/test/meta_host_test.c lib/media/media_meta*.c -o meta_host_test
./meta_host_test test_media
```

Exit status 0 = pass.  Output ends with `N checks, 0 failures`.

## 3. What is checked

For every row of `expected.tsv`:

* format, all text tags (title/artist/album/album artist/genre),
  track/track total/disc/disc total/year;
* duration within ±2 %, sample rate, channels, bits per sample, average
  bitrate within ±12 %, exact `audio_offset` and `audio_size`;
* the art reference: encoding, type, file offset and encoded size, plus the
  decoded picture must start with `FF D8` (JPEG) / `89 50 4E 47` (PNG),
  end with the JPEG EOI / PNG IEND marker, and the BASE64 path must decode to
  exactly `inner_offset + inner_size` bytes;
* the same file parsed with the documented minimum scratch (2048 bytes) must
  give the same title, layout and art reference.

Additional cases:

* a synthetic ID3v2.4 tag with extended header + footer built in memory;
* API edge cases: NULL filename / source / output, NULL scratch, an empty
  file, a source without a read callback, and `media_format_name()`;
* robustness: every file cut at 10 deterministic lengths (including 0 and 1),
  a byte-mutated copy, a 2048-byte scratch pass (and one byte less, which must
  return `MEDIA_ERR_SCRATCH`), 96 random buffers and 48 random buffers behind
  container magic (`ID3`, `fLaC`, `RIFF/WAVE`, `OggS`, MPEG sync).  Every call
  must return and every reported offset/size must stay inside the file.

`META_FUZZ_ITERS=<n>` and `META_FUZZ_TRUNC=<n>` scale the random-garbage and
truncation counts for longer runs, e.g. `META_FUZZ_ITERS=20000 ./meta_host_test`.

## 4. Sanitizers

`-fsanitize=address,undefined` is attempted on hosts whose toolchain ships
libasan/libubsan.  The MSYS2 UCRT64 gcc 15.1 install on the development machine
does not, so the sanitizer run is skipped there (link fails with `ld returned
1 exit status` before the binary is produced); the extended fuzz run above is
used instead.  On a Linux host:

```
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
   -I lib/media lib/media/test/meta_host_test.c lib/media/media_meta*.c \
   -o meta_host_test_asan && ./meta_host_test_asan test_media
```

## 5. Device cross-compile / size

The device build is the normal CMake target (`lib/media/CMakeLists.txt` globs
`*.c`):

```
cmake -S . -B build
cmake --build build --target media
```

To check just the parser objects:

```
tools/arm-gnu/bin/arm-none-eabi-gcc -std=c11 -O2 -Wall -Wextra \
    -mcpu=cortex-m33 -fstack-usage -c -I lib/media lib/media/media_meta*.c
tools/arm-gnu/bin/arm-none-eabi-size *.o
```

Latest numbers (gcc 14.2, `-O2`, cortex-m33): 15,362 B of code/rodata total
(0 B data, 0 B bss); largest static frame 576 B (`meta_parse_ogg`), worst-case
call chain (`media_meta_parse` -> `meta_parse_ogg` -> `ogg_read` ->
`ogg_open_page`) about 1.0 KB of stack.

## 6. Notes / limitations

* ID3 APIC/PIC references carry no width/height (the container does not store
  them), so `art.width`/`height` are 0 for MP3 and for the WAV `id3 ` chunk.
* Ogg `METADATA_BLOCK_PICTURE`: if the base64 text spans more than one Ogg page
  it is still streamed and decoded, but the file offset/size cannot be
  expressed as one contiguous run; the parser then reports
  `MEDIA_ART_OTHER` with `offset = size = 0`, encoding `BASE64`, while still
  filling `inner_offset`/`inner_size`/`width`/`height` from the FLAC PICTURE
  prefix (TODO: a page-aware art reader).  `ogg_vorbis_art_spanning.ogg`
  covers this path.
* Per-frame ID3v2.4 unsynchronisation treats the frame size as the on-disk
  (encoded) size, matching the spec's "size lets you skip the frame"; the
  whole-tag unsynchronisation path (the common case, and the fixture) uses
  pre-unsynchronisation sizes.
* `bitrate_kbps` is the average bitrate of the audio payload
  (`audio_size * 8 / duration`), falling back to the Vorbis nominal bitrate
  when the duration is unknown.

## 7. Library index host test (`library_host_test.c`)

Builds the media pack from `test_media/`, scans it into the file-backed 16 MB
flash image, and checks the whole `media_library_t` surface:

```
C:/msys64/ucrt64/bin/gcc -std=c11 -O2 -Wall -Wextra     -I lib/media -I lib/media/host -I lib/ui -I lib/gfx -I third_party/tjpgd     lib/media/test/library_host_test.c lib/media/media_library.c     lib/media/media_pack.c lib/media/media_cache.c lib/media/media_meta*.c     lib/media/media_art.c lib/media/host/media_flash_host.c     third_party/tjpgd/tjpgd.c -o lib/media/test/library_host_test.exe
./lib/media/test/library_host_test.exe .
```

What it verifies:

- every pack entry is parsed once and becomes a track; the progress callback
  runs once per file;
- artist/album/all-song/per-album orders (case-insensitive, leading "The "
  ignored, songs by disc/track/title), artist subtitles and album subtitles;
- album art pointers are 120x120, stable, and point inside the cache region;
  decoded covers and placeholders are both present;
- `media_library_track()` returns title/artist/album/duration and a
  `media_source_t` whose `xip_base`/`size`/`read()` agree;
- a second scan of the same pack is a **cache hit**: 0 parse calls, 0 art
  decodes, identical counts, no progress callback;
- a rebuilt pack with one extra file gets a new key, is fully rescanned and
  invalidates the old cache.

Exit status 0 = pass. `LIB_TEST_KEEP=1` keeps the generated pack/flash files in
`lib/media/test/_libtmp/`. Needs Python 3; if `test_media/` is missing the test
runs `scripts/gen_test_media.py` first (ffmpeg + Pillow).

## 8. SD-backed library host test (`sd_library_host_test.c`)

Exercises `media_library_scan_sd()` (lib/media/media_library_sd.c) against an
ordinary host directory through the stdio backend of the read-only
`storage_fs_*` interface (`lib/media/host/storage_fs_host.c`), so the exact card
scan code runs without hardware:

```
C:/msys64/ucrt64/bin/gcc -std=c11 -O2 -Wall -Wextra \
    -I lib/media -I lib/media/host -I lib/storage -I lib/ui -I lib/gfx \
    -I third_party/tjpgd \
    lib/media/test/sd_library_host_test.c lib/media/media_library.c \
    lib/media/media_library_sd.c lib/media/media_pack.c \
    lib/media/media_cache.c lib/media/media_meta*.c lib/media/media_art.c \
    lib/media/host/media_flash_host.c lib/media/host/storage_fs_host.c \
    third_party/tjpgd/tjpgd.c -o lib/media/test/sd_library_host_test.exe
./lib/media/test/sd_library_host_test.exe .
```

It copies `test_media/` into `lib/media/test/_sdtmp/library` (three files in a
`Sub Album/` subdirectory, plus a non-media `notes.txt`) and verifies:

- recursive walk, case-insensitive extension filter, `files_ignored` and
  `skipped` counters, plus the 14 tracks / 14 albums / 14 artists;
- sorted artist/album/song orders and known tags (title, artist, album, track,
  disc, duration, sample rate, channels, format) via the `ui_library_t`;
- decoded and placeholder album art in the flash cache (120x120, cache region);
- the SD `media_source_t`: `xip_base == NULL`, `size == audio_size`, and
  positional reads match the original file bytes, including a track in the
  subdirectory (proves the cached path table);
- a second scan is a **cache hit** (0 parses, 0 art decodes, no callback) with
  identical counts and a working audio source from the cache;
- deleting a file changes the key, forces a full rescan and drops one track.

`SD_TEST_VERBOSE=1` prints one line per scanned file. Exit status 0 = pass.
