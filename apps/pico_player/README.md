# PiPod on the original Raspberry Pi Pico

`dist/pipod_pico.uf2` is the full music-player build with the integrated
Games → Brick Breaker screen. It targets the original RP2040 Pico, the
320×240 ILI9341, DFRobot eight-sector MPR121 wheel, SPI microSD and
TLV320DAC3100. Its wiring matches the working hardware test.

`dist/pipod_pico_recovery.uf2` uses the same player and game with the recovery
configuration enabled. The display uses blocking 8-bit SPI at a requested
10 MHz and SD requests 12.5 MHz. The PCM queue is larger, is prefilled at
playback start and after a seek, and gets DMA priority. USB serial reports
the selected SPI rates and the audio underrun count. For an initial playback
check, use the SD starter pack's `PiPod Test Tone.wav` at 48 kHz. Repeat it
with the UI idle and while scrolling, then test an MP3.

`dist/pipod_pico_diagnostics.uf2` adds the playback and wheel diagnostics.
The wheel uses MPR121 status bits at 100 kHz and tracks adjacent sectors.
The SD reader groups aligned sectors during playback. Open the Pico's USB
serial port and press `t` to stop file playback and start a continuous 1 kHz
test tone. Press `t` again, then compare a WAV and an MP3. Every five seconds,
`[audio timing]` reports the requested rate, DMA frames per second including
silence, queued PCM and the longest combined decode/read time. `[player]`
reports underruns and the selected output. `[wheel]` shows the last active
electrodes, raw state changes, generated scrolls and button presses.

`dist/pipod_pico_clock_test.uf2` adds a serial clock comparison. Send `h` for
actual clock rates, `o` to reboot at the other CPU clock (150 or 180 MHz),
or `p` to play the first indexed track. USB reappears after a reboot. Both
profiles use 8 MHz LCD and 12 MHz SD with this build. Cold boot selects
150 MHz. Build it by passing `-DPIPOD_PICO_CLOCK_TEST=ON` alongside the
Pico build options below.

Hold BOOTSEL while connecting USB and copy the UF2 onto RPI-RP2. Insert the
music card before boot. The first scan builds the library and artwork cache;
later boots reuse the cache. USB serial supplies boot and playback diagnostics.

## microSD contents

Use FAT32 or exFAT. Copy your music anywhere in the directory tree, for example
`Music/Artist/Album/Song.mp3`. Playback supports MP3 and PCM WAV at
8, 16, 22.05, 24, 32, 44.1 or 48 kHz. WAV may use 8-, 16- or 24-bit samples,
mono or stereo. FLAC/Ogg/Opus metadata may appear in the library, but those
formats have no decoder in this firmware.

An optional `Song.lrc` beside `Song.mp3` supplies synchronized lyrics. Its
basename must match the track. Embedded baseline JPEG album art works with
the existing decoder. Unsupported art falls back to the placeholder.

Brick Breaker uses compiled-in code and graphics, so it needs no SD files.
This player image has no Doom engine or Doom asset loader. The separate
`apps/pico_doom` work documents that implementation.

## Wheel controls

The wheel-cable mapping is reversed, with pad 0 at the top. No physical
center electrode or external Select/Menu buttons are assumed.

| Input | Music UI | Brick Breaker |
| --- | --- | --- |
| Rotate around ring | Scroll lists; seek when scrubbing | Move paddle |
| Bottom pad 4 tap | Select in menus; toggle scrub on Now Playing | Launch, pause/resume, restart after win/loss |
| Bottom pad 4 hold | Pause/resume on Now Playing | Unassigned |
| Top pad 0 tap | Back | Return to Games |
| Top pad 0 hold | Home | Home |
| Left/right pad 6/2 tap | Previous/next track | Move paddle left/right |

The existing gesture timing means a hold action takes approximately one
second. Brick Breaker has three lives and 32 bricks. Music can continue
playing during the game. The game adds no separate sound-effects mixer.

## Pico configuration

The CPU and peripheral clocks are 150 MHz. The faster configuration requests
75 MHz for display SPI and 25 MHz for SD. Both configurations use slower SD
mount fallbacks and calculate the I2S divider after the clock change.

The 2 MiB flash layout reserves its first 1 MiB for firmware and its upper
1 MiB for the SD index/artwork cache. Cache writes are restricted to that
upper region and occur before the second core and audio playback start.
The optional 16 MiB Proton flash-song pack is disabled for this build.

The build produced a 574,616-byte firmware binary. The linker placed static
data through address `0x20036388`, leaving 40,056 bytes in the 256 KiB main
SRAM bank. Two 4 KiB core stacks occupy the scratch banks. Runtime stack
peaks and playback performance still require hardware measurements.

## Build and validation

Build this standalone target from the repository root with Pico SDK 2.3.1,
Arm GCC 14.2.1, CMake, Ninja, Python and picotool. Supply local tool paths.

```powershell
cmake -S apps/pico_player -B build_pico_player -G Ninja `
  -DPICO_BOARD=pico -DPICO_PLATFORM=rp2040 -DCMAKE_BUILD_TYPE=Release `
  -DPICO_SDK_PATH=C:/path/to/pico-sdk `
  -DPICO_TOOLCHAIN_PATH=C:/path/to/arm-toolchain `
  -Dpicotool_DIR=C:/path/to/picotool `
  -DPython3_EXECUTABLE=C:/path/to/python.exe
cmake --build build_pico_player --parallel 8
```

The build defaults to `PIPOD_PICO_RECOVERY=ON`. Pass
`-DPIPOD_PICO_RECOVERY=OFF` to build with the faster configuration.

The flash-boundary check passes. The game-logic test covers bounds,
launch/pause, wall/paddle/brick collisions, final brick, lives and restart.
The optional `test-ui.ps1` uses the adjacent PiPod-deprecated simulator to
exercise public input through menu entry, game launch, movement and exit.
Its screenshots were inspected. It also checks that game holds do not seek
music and a long bottom press on Now Playing emits one pause command.
The SD library host test passed 119 checks with the Pico's 2 MiB layout,
including first scan, cached boot, artwork, source reads and cache invalidation.
Existing click-wheel and MPR121 host tests passed. The full player image has
been compiled and inspected, and awaits its first physical-board test.
