# PiPod

A pocket music player inspired by the iPod, built around the Purdue Proton
RP2350B, a capacitive click wheel, and a 320 × 240 display. Browse music from
microSD, open Now Playing, or take a break with Brick Breaker and DOOM.

![PiPod browsing artists, albums, and songs](docs/images/library.gif)

## Features

- Browse playlists, artists, albums, and songs from a cached microSD library.
- MP3 and PCM WAV decoding, with playback queues, shuffle, repeat, and seeking.
- Now Playing with embedded JPEG album art, progress, and timed `.lrc` lyrics.
- Touch wheel scrolling, taps, holds, and cross-center navigation gestures.
- Brick Breaker with three lives, pause/resume, and wheel-controlled movement.
- **Games → DOOM** launches the DOOM shareware episode from onboard flash.
  Quit Game returns to PiPod through a normal reboot.

## UI demos

Browse the library, follow lyrics on Now Playing, and launch Brick Breaker
from the Games menu. These previews use fictional music metadata and
generated artwork, with scripted lyrics and playback progress.

### Now Playing

![Now Playing with album art, progress, and timed lyrics](docs/images/now-playing.gif)

### Brick Breaker

![Games menu and Brick Breaker](docs/images/brick-breaker.gif)

## Hardware

| Component | Current setup |
| --- | --- |
| Controller | Purdue Proton, RP2350B, 520 KiB SRAM and 16 MiB flash |
| Display | ILI9341, 320 × 240 landscape, flipped 180° |
| Controls | MPR121 and wheel from the [DFRobot DFR0129 Capacitive Touch Kit](https://www.dfrobot.com/product-463.html) |
| Music storage | FAT32 or exFAT microSD |
| Audio hardware | TLV320DAC3100 I²S DAC with headphone and speaker outputs |

The Proton player uses a 150 MHz CPU and 75 MHz display SPI. DOOM uses its
own 37.5 MHz display configuration.

The GPIO assignments are in [the Proton pin map](boards/pipod_breadboard_pins.h).
The original RP2040 Pico build and its hardware notes are in
[apps/pico_player](apps/pico_player/README.md).

### Using a Raspberry Pi Pico 2

A standard Pico 2 provides an RP2350, 520 KiB SRAM, and 4 MiB flash on a
breadboard-friendly board. Connect the modules below, share ground between
them, and build the Pico player profile with `PICO_BOARD=pico2`. The pin
numbers below are the physical positions on the 40-pin header. The
[official Pico 2 pinout](https://datasheets.raspberrypi.com/pico/Pico-2-Pinout.pdf)
shows their locations.

| Module | Signal | Pico 2 GPIO | Physical pin |
| --- | --- | --- | --- |
| ILI9341 | SCK / MOSI | GP2 / GP3 | 4 / 5 |
| ILI9341 | DC / RESET / CS | GP4 / GP5 / GP14 | 6 / 7 / 19 |
| MPR121 | SDA / SCL / IRQ | GP6 / GP7 / GP12 | 9 / 10 / 16 |
| microSD | MISO / CS / SCK / MOSI | GP8 / GP9 / GP10 / GP11 | 11 / 12 / 14 / 15 |
| TLV320DAC3100 | RESET / SDA / SCL | GP15 / GP16 / GP17 | 20 / 21 / 22 |
| TLV320DAC3100 | DIN / WSEL / BCLK | GP18 / GP19 / GP20 | 24 / 25 / 26 |

Power the MPR121 from **3V3 OUT, pin 36**, and use 3.3 V logic on every signal.
A bare microSD breakout also uses 3.3 V; a regulated module should be powered
according to its markings. Supply the display and backlight according to the
specific module's requirements. The TLV320DAC3100 breakout uses **VBUS, pin 40**
for the speaker setup, with MCLK unconnected. Its speaker connects across
SPK+ and SPK−. Leave the display's MISO unconnected.

This profile uses microSD music, Brick Breaker, USB diagnostics, and a working
TLV320DAC3100 for audio. Its wheel map assumes printed pad 0 at the top,
pad 4 at the bottom, and the reversed wheel cable. Bottom taps select and
launch the game; top taps go back. Adjust the
[Pico wheel pin map](apps/pico_player/pipod_pico_pins.h) if the wheel is mounted
in a different orientation.

With the tool paths from the build section installed, configure from the
repository root:

```powershell
cmake -S apps/pico_player -B build_pico2 -G Ninja `
  -DPICO_BOARD=pico2 -DPICO_PLATFORM=rp2350-arm-s `
  -DCMAKE_BUILD_TYPE=Release `
  -DPICO_SDK_PATH=C:/tools/pico-sdk `
  -DPICO_TOOLCHAIN_PATH=C:/tools/arm-gnu `
  -Dpicotool_DIR=C:/tools/picotool `
  -DPython3_EXECUTABLE=C:/tools/python/python.exe
cmake --build build_pico2 --target pipod_pico --parallel 8
```

Hold BOOTSEL while connecting USB, then copy
`build_pico2/pipod_pico.uf2` to the `RP2350` drive. The profile uses a
conservative display clock and reserves the first 2 MiB of flash for firmware
and the music index cache. The combined Proton DOOM image requires its
16 MiB flash layout, so the Pico 2 setup covers the music player and Brick
Breaker. Pico 2 hardware validation is still pending.

## Getting started

1. Build the combined Proton image using the instructions below.
2. Put the Proton in BOOTSEL mode and copy the combined UF2 to its `RP2350`
   drive. Installation uses flash previously reserved for an onboard music
   pack, so copy any music stored only there to microSD first.
3. Insert the music card before booting. Keep fingers off the wheel during
   startup while the touch controller calibrates.
4. Open **Music** to browse the card, or **Games** for Brick Breaker and DOOM.

Copy individual music files onto the card, for example:

```text
Music/
  Artist/
    Album/
      Song.mp3
      Song.lrc
```

MP3 and PCM WAV playback support 8, 16, 22.05, 24, 32, 44.1, and 48 kHz.
WAV supports 8-, 16-, and 24-bit mono or stereo PCM. Embedded baseline JPEG
art is decoded for the library. A same-folder, same-stem `.lrc` file supplies
timed lyrics. FLAC, Ogg, and Opus metadata can be indexed, but playback
decoders for them are currently absent.

Brick Breaker is included in the player firmware. The combined DOOM build
stores its executable and converted WAD in onboard flash, so DOOM needs no
files on microSD.

## Controls

The current assembly has printed pad **6 at the top**, **0 on the right**,
**2 at the bottom**, and **4 on the left**. The mapping includes neighboring
electrodes to accommodate fingers overlapping sectors.

| Gesture | Player and menus |
| --- | --- |
| Rotate around the ring | Scroll lists; seek when scrubbing |
| Tap bottom | Select; toggle scrubbing on Now Playing |
| Hold bottom on Now Playing | Pause/resume the track |
| Tap top | Back |
| Hold top | Home |
| Tap left / right | Previous / next track |
| Swipe right → center → left | Back |
| Swipe left → center → right | Select in menus; play/pause on Now Playing |

| Gesture | Brick Breaker |
| --- | --- |
| Rotate the wheel or tap left/right | Move the paddle |
| Tap bottom | Launch or restart |
| Hold bottom | Pause/resume |
| Tap top | Return to Games |

The paddle stays still while paused. Quick bottom contacts during play do
not pause the game.

| Gesture | DOOM |
| --- | --- |
| Top / bottom | Forward / backward; move up/down in menus |
| Left / right | Turn; move left/right in menus |
| Quick center tap, then release | Fire; confirm a menu choice |
| Center press for 0.3–1 second, then release | Use a door or switch while playing |
| Center hold for one second | Open/close the menu |

To exit DOOM, hold the center, release, highlight **Quit Game**, and tap the
center. Tap the center again at **Return to PiPod?**. Doors require standing
close and facing them before using the center press.

## Build from source

Use CMake, Ninja, an Arm GNU toolchain, Pico SDK 2.3.1, picotool, and Python 3.
The repository's custom `proton` board definition selects RP2350B and its
16 MiB flash. Initialize any checked-out dependencies before configuring.

From the repository root, supply your installed tool paths:

```powershell
cmake -S . -B build_proton -G Ninja `
  -DPICO_BOARD=proton -DPICO_PLATFORM=rp2350-arm-s `
  -DCMAKE_BUILD_TYPE=Release `
  -DPICO_SDK_PATH=C:/tools/pico-sdk `
  -DPICO_TOOLCHAIN_PATH=C:/tools/arm-gnu `
  -Dpicotool_DIR=C:/tools/picotool `
  -DPython3_EXECUTABLE=C:/tools/python/python.exe `
  -DPIPOD_PROTON_NO_DAC=ON `
  -DPIPOD_PROTON_USB_DIAGNOSTICS=ON `
  -DPIPOD_PROTON_DOOM=ON
cmake --build build_proton --target pipod --parallel 8
```

This builds the player launcher at `build_proton/apps/pipod/pipod.uf2`.
The DOOM executable and data must also be installed for its menu entry to
launch. Follow [the DOOM build and packaging notes](apps/pico_doom/README.md)
to stage the engine, convert your WAD, and create the combined UF2.

## Credits

- [Raspberry Pi Pico SDK](https://github.com/raspberrypi/pico-sdk) and
  [Pico Extras](https://github.com/raspberrypi/pico-extras) provide the board runtime.
- [no-OS-FatFS](https://github.com/carlk3/no-OS-FatFS-SD-SPI-RPi-Pico) provides
  microSD and filesystem support. See its [license](third_party/no-OS-FatFS/LICENSE).
- [minimp3](https://github.com/lieff/minimp3) provides MP3 decoding under CC0.
  Its pinned source and local change are recorded in [VENDORED.md](third_party/minimp3/VENDORED.md).
- The DOOM port builds on [Graham Sanderson's RP2040 DOOM](https://github.com/kilograham/rp2040-doom)
  and the [ILI9341 adaptation](https://github.com/poconoco/rp2040-doom-ili9341-screen).
  Follow the upstream engine's GPL terms when distributing the port.
- DOOM game data belongs to id Software and retains its separate distribution
  terms. Supply your own WAD for local conversion.
