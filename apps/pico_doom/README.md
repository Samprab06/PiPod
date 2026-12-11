# Freedoom on PiPod

## Games → DOOM on Proton

The combined `pipod_proton_games_doom.uf2` installs PiPod, the relocated
DOOM executable, and the E1M1 resource on a Proton. Use BOOTSEL once to
install it. After that, choose **Games → DOOM** and use **Quit Game** to
return to PiPod. Both transitions use normal firmware boot, so the USB
drive does not appear. Gameplay, controls, and the launch/return cycle
still need a board test for each new data set. The game watchdog returns to
PiPod if it stops advancing frames for more than about 6.5 seconds. This is
the silent Proton profile.

Hold the touchpad centre for one second to open or close DOOM's menu.
Release, use the top/bottom sectors to highlight **Quit Game**, then tap
and release the centre to select it. Tap the centre again at **Return to
PiPod?** to confirm. A short centre tap fires during gameplay. Centre taps
are emitted on release so a menu hold does not also fire or select.
During gameplay, press the centre for 0.3 to 1 second and release to use
doors and switches. Stand close to the door and face it before releasing.
In menus this length of press still confirms the highlighted entry.

The resource packer also accepts the published DOOM shareware 1.9 IWAD
converted with the pinned `whd_gen` and `-no-super-tiny`. Convert your own
`doom1.wad` to `doom1.whd`, then run `pack_proton_resource.py` on the result.
Use that resource UF2 in the combined build to install all nine Episode 1
maps. The original WAD is read-only during conversion.

Put the original MP3 or PCM WAV files on a FAT32 or exFAT microSD card.
`Music/Artist/Album/` is one possible folder structure. PiPod scans the card
automatically and still reads same-folder `.lrc` sidecars. This build uses
microSD for music and keeps its index/art cache at `0x10F00000` in flash.
Move music files that exist only in an onboard pack to the card before
installing. Installation writes into the former onboard song-pack region.

Build `pipod` with `PIPOD_PROTON_NO_DAC=ON` and `PIPOD_PROTON_DOOM=ON`
on the Proton SDK target. Stage the engine with `prepare_proton_port.py`
as below, adding `--chainload` to link it at `0x10730000` and make Quit
return to PiPod. Then package the two ELFs and the game data UF2:

```powershell
python apps/pico_doom/pack_pipod_doom.py `
  --player build_proton/apps/pipod/pipod.elf `
  --doom build_freedoom_proton/chainload-firmware/src/doom_tiny_nost.elf `
  --whd build_freedoom_proton/freedoom-e1m1-resource.uf2 `
  --out build_freedoom_proton/pipod_proton_games_doom.uf2 `
  --picotool C:/path/to/picotool.exe
```

The packer verifies the combined payload byte for byte and checks all flash
ranges. The A2 compatibility marker uses its own sector in the DOOM slot.
See the licensing and source notes below before sharing the combined image.

## Standalone Proton RP2350B test

`prepare_proton_port.py` stages an existing GPL-covered engine and its pinned
Pico Extras into a fresh directory. It uses the Proton's 320 × 240 ILI9341
with the 180° rotation, 37.5 MHz display SPI, the MPR121 wheel, and the two
onboard buttons. Wheel directions use the strongest reported electrode.
The centre confirms in menus and fires in gameplay. GP21 confirms or uses,
and GP26 opens or backs out of the menu. Audio initialization and game
save/config writes are disabled for this test. Runtime gameplay, frame rate,
touch feel, and stack high-water remain unverified on hardware.

The 7,818,604-byte Freedoom E1M1 WHD uses the upstream memory-mapped loader.
This placement requires the Proton's 16 MiB flash. The data UF2 writes
**`[0x10780000, 0x10EF4E00)` including UF2 padding**. That range overlaps
the player's **onboard song-pack reservation**. The player cache starts at
`0x10F00000` and lies outside the resource UF2. The game executable is a
separate UF2 linked below the player's `0x10100000` data boundary. The two
firmware images share the boot region, so switching back means reinstalling
the PiPod player UF2. Back up any onboard song pack before installing the
game data image. No Proton was flashed during verification.

From the PiPod repository root, point `--port` at the source-only checkout
used by the feasibility test, with its Pico Extras submodule initialized.
Use the normal Proton SDK and Arm GCC paths. The staging directory must be new.

```powershell
python apps/pico_doom/prepare_proton_port.py `
  --port C:/path/to/pinned-source/port --out build_freedoom_proton/port
cmake -S build_freedoom_proton/port -B build_freedoom_proton/firmware -G Ninja `
  -DPICO_BOARD=proton -DPICO_PLATFORM=rp2350-arm-s -DCMAKE_BUILD_TYPE=MinSizeRel `
  '-DCMAKE_POLICY_VERSION_MINIMUM=3.13' `
  -DPICO_SDK_PATH=C:/path/to/pico-sdk `
  -DPICO_EXTRAS_PATH="$PWD/build_freedoom_proton/port/pico/pico-extras" `
  -DPICO_TOOLCHAIN_PATH=C:/path/to/arm-gnu `
  -Dpicotool_DIR=C:/path/to/picotool -DPython3_EXECUTABLE=C:/path/to/python.exe
cmake --build build_freedoom_proton/firmware --target doom_tiny_nost
python apps/pico_doom/pack_proton_resource.py `
  --input C:/path/to/generated/freedoom-test.whd `
  --out build_freedoom_proton/freedoom-e1m1-resource.uf2 `
  --picotool C:/path/to/picotool.exe
```

The resource packer accepts the hash-pinned test WHD and verifies every UF2
block against it. Distribute the generated data with the upstream Freedoom
license and credits. The executable uses the GPL-covered upstream engine,
whose corresponding source is the pinned checkout plus the Proton staging
script and the PiPod input driver and board files that it copies.

## RP2040 Pico SD resource work

The original RP2040 Pico implementation supplies an asset-preparation tool,
a bounded sector cache, a read-only `storage_fs` adapter and executable
host tests. It does not yet use the SD resource reader for gameplay.

## Measured result

Tested official Freedoom Phase 1 version 0.13.0 with SHA-256
`7323bcc168c5a45ff10749b339960e98314740a734c30d4b9f3337001f9e703d`.
The upstream ILI9341-port converter is pinned at
`ef3713e54d049388f9e4b5d84cff6ac16c79e627`.

`prepare_freedoom.py` keeps E1M1 and the global assets, replaces the 41 music
scores with valid silent MUS scores, and retains sound effects. This resolves
the converter's MIDI/MUS error. The resulting WHD is **7,818,604 bytes**.
The baseline Pico's WHD resource allowance is **1,798,144 bytes**, so this pack
cannot be installed in the standard 2 MiB mapped-flash layout. The original
IWAD remains unchanged. These transformations apply to the freely licensed
Freedoom data and the generated pack must be distributed with its license and
credits.

## Resource reader

`doom_resource.c` implements four direct-mapped 512-byte cache slots, exact
bounded positional reads, WHD/WHX header checks and recovery after failed fills.
`doom_sd_resource.c` uses the existing read-only card API. Initialize its
object with `{0}`, open a prepared resource path, read using
`doom_resource_read()`, then close it. Reopening replaces the old handle.

The cache holds 2 KiB of file data plus metadata. It does not expose stable
mapped pointers. The optimized engine's lump directory, texture and level
decoders currently access pointers into onboard flash, so those callers must
be adapted before this reader can support gameplay. Changing the SPI clock
does not implement that adaptation.

The tests passed boundary crossings, cache collisions, short final sectors,
EOF bounds, I/O failure recovery, reopening, header checks, and 1,000 random
reads against the real converted file. Both implementation units also compile
for Cortex-M0+ with warnings treated as errors. Host read speed does not
measure Pico SD latency, game frame rate, runtime memory or DAC output.

## Reproduce

Use the pinned converter from the optimized feasibility test or build
`whd_gen` from the pinned port source. Supply the official Freedoom IWAD.

```powershell
python apps/pico_doom/prepare_freedoom.py `
  --input C:/path/to/freedoom1.wad `
  --converter C:/path/to/whd_gen.exe `
  --out C:/path/to/generated
```

The tool returns 1 when conversion fails or the result exceeds the flash
allowance. Inspect `preparation.json` and `converter.log`. Successful
conversion alone does not establish fit or playability.

```powershell
gcc -std=c11 -O2 -Wall -Wextra -Werror `
  -Iapps/pico_doom -Ilib/storage `
  apps/pico_doom/resource_host_test.c apps/pico_doom/doom_resource.c `
  apps/pico_doom/doom_sd_resource.c lib/media/host/storage_fs_host.c `
  -o C:/path/to/resource_host_test.exe
C:/path/to/resource_host_test.exe C:/path/to/generated/freedoom-test.whd
```

For future SD integration the prepared pack is named
`/games/doom/freedoom.whd`. The current PiPod player and Brick Breaker do not
consume this file. Keep it off the card until testing this development path,
or store it alongside the license and credits as an experimental resource.

The next implementation work is replacing pointer-based engine resource
access, budgeting working buffers, and linking the raw MPR121 input and
48 kHz TLV320DAC3100 output. Full engine startup and gameplay remain pending.

Sources and licenses are [Freedoom](https://freedoom.github.io/),
[Freedoom 0.13.0](https://github.com/freedoom/freedoom/releases/tag/v0.13.0),
and the [GPL-covered RP2040 ILI9341 port](https://github.com/poconoco/rp2040-doom-ili9341-screen/tree/ef3713e54d049388f9e4b5d84cff6ac16c79e627).
