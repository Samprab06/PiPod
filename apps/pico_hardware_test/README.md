# RP2040 Pico combined hardware test

Flash `dist/pico_hardware_test_spi75.uf2` onto the original Raspberry Pi Pico by
holding BOOTSEL while connecting USB, then copying the UF2 onto RPI-RP2.
The firmware boots automatically. USB serial at 115200 provides details.

## Connections

| Module | Signal | Pico GPIO | Header pin |
| --- | --- | --- | --- |
| ILI9341 | SCK / MOSI / DC / RESET / CS | 2 / 3 / 4 / 5 / 14 | 4 / 5 / 6 / 7 / 19 |
| microSD | MISO / CS / SCK / MOSI | 8 / 9 / 10 / 11 | 11 / 12 / 14 / 15 |
| MPR121 | SDA / SCL / IRQ | 6 / 7 / 12 | 9 / 10 / 16 |
| TLV320DAC3100 | RESET / SDA / SCL | 15 / 16 / 17 | 20 / 21 / 22 |
| TLV320DAC3100 | DIN / LRCLK / BCLK | 18 / 19 / 20 | 24 / 25 / 26 |

All modules share ground. Supply the DFRobot MPR121 from 3V3 OUT (pin 36).
The existing Adafruit DAC breakout and the documented regulated SD module
use USB VBUS (pin 40). A bare 3.3 V SD breakout uses 3V3 OUT instead. Supply
the display and its backlight according to the specific breakout's markings.
The display's MISO is unused. The DAC MCLK and INT pins are unused.

## Checks

- The ILI9341 shows a landscape 320x240 dashboard with red, green, blue and
  white bars. Its write-only connection requires visual confirmation.
- The card is mounted FAT32/exFAT using the existing storage driver. A
  recursive scan finds the first nonempty file, reads its beginning and end,
  then reopens it and compares the beginning. The test performs no card writes.
  If the card is empty, add a nonempty text file and restart the Pico.
- MPR121 probing checks addresses 0x5A through 0x5D at 100 kHz. Touching an
  electrode changes the displayed and serial bitmask. `IRQ seen` counts low
  samples before status reads. Touching works via fallback polling even if
  IRQ is disconnected, so check this counter too.
- The DAC initializes at 0x18 with configuration-register readback. The
  audio path emits a quiet 1 kHz sine tone for one second every three seconds,
  with automatic headphone/speaker routing. Hearing the tone confirms more
  of the physical path than the I2C status can establish.
- Slow LED blinking means touch initialization, DAC status and SD file reads
  have passed. Fast blinking means inspect the dashboard or USB serial.

USB commands are `s` for silence, `t` for tone, `l`, `r`, `b` for left/right/both,
`+` and `-` for volume, and `h` for help. Tone starts at volume 50/100. Reboot
after changing wiring or inserting a card. The SD test runs before audio starts.

The CPU and peripheral clocks are set to 150 MHz. The display initializes at
10 MHz, then requests 75 MHz for all dashboard writes, matching the full
firmware's fastest setting. SCK, MOSI, CS and DC use 12 mA drive and fast slew.
The actual SPI clock is reported over USB and at the bottom of the dashboard.
USB commands `1`, `2` and `0` select 75 MHz, 37.5 MHz and 10 MHz respectively.
Allow the dashboard to refresh after switching. Header/color bars remain as
drawn at startup. The card driver still requests 25 MHz after slow initialization
and retains its slower mount retries. Its actual speed is displayed separately.
The I2S divider is calculated after the clock change, preserving the requested
48 kHz audio rate. The earlier `dist/pico_hardware_test.uf2` contains the
conservative-clock test from commit `ad3cc3e`.

These CPU and display clocks are overclocks. Visual corruption, USB behavior,
touch input, audio and SD reads must be checked on the assembled board.
Compilation validates the RP2040 target and the clock configuration request.
The write-only display connection cannot automatically verify received pixels.

## Build

This is a standalone CMake project, independent of the root Proton targets.
With Pico SDK 2.3.1, Arm GCC, picotool, CMake, Ninja and Python available, run
from the repository root and supply your tool installation paths.

```powershell
cmake -S apps/pico_hardware_test -B build_pico_hardware_test -G Ninja `
  -DPICO_BOARD=pico -DPICO_PLATFORM=rp2040 -DCMAKE_BUILD_TYPE=Release `
  -DPICO_SDK_PATH=C:/path/to/pico-sdk `
  -DPICO_TOOLCHAIN_PATH=C:/path/to/arm-toolchain `
  -Dpicotool_DIR=C:/path/to/picotool `
  -DPython3_EXECUTABLE=C:/path/to/python.exe
cmake --build build_pico_hardware_test --parallel 8
```

The app reuses the repository's storage, MPR121 and graphics code. Its local
`audio/` files are unchanged copies from `Samprab06/PiPod-deprecated` at
`f59f5eb6a70c804007775e018246bada0016f595`, retained for this standalone
diagnostic while the main audio migration remains pending. The small display
adapter uses the existing ILI9341 initialization sequence and ordinary SPI
writes, avoiding the main driver's RP2350-specific XIP streaming path.
