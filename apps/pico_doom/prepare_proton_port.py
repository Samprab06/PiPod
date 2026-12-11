#!/usr/bin/env python3
"""Stage a pinned, source-only Proton build of the existing ILI9341 port."""

import argparse
from pathlib import Path
import shutil
import subprocess

PORT_REVISION = "ef3713e54d049388f9e4b5d84cff6ac16c79e627"
EXTRAS_REVISION = "eb071cd88a8d7f6227ae55413e773454d1455168"
CHAINLOAD_FLASH_START = 0x10730000
CHAINLOAD_FLASH_LIMIT = 0x1077F000  # The RP2350 A2 UF2 marker owns the final 4 KiB.
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]


def checkout_files(source: Path, destination: Path, revision: str) -> None:
    git = ["git", "-C", str(source)]
    actual = subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip()
    if actual != revision:
        raise ValueError(f"Expected {revision} in {source}, found {actual}")
    subprocess.run([*git, "diff", "--quiet", revision, "--"], check=True)
    entries = subprocess.check_output([*git, "ls-files", "-z"]).split(b"\0")
    for entry in entries:
        if not entry:
            continue
        relative = Path(entry.decode())
        old = source / relative
        if old.suffix.lower() in {".wad", ".whd", ".whx"} or not old.is_file():
            continue
        new = destination / relative
        new.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(old, new)


def edit(path: Path, old: str, new: str) -> None:
    value = path.read_text(encoding="utf-8")
    if value.count(old) != 1:
        raise ValueError(f"Unexpected source at {path}: {old!r}")
    path.write_text(value.replace(old, new), encoding="utf-8")


def add_chainload_diagnostics(target: Path) -> None:
    main = target / "src/i_main.c"
    edit(main, '#include "hardware/vreg.h"', '#include "hardware/vreg.h"\n#include "hardware/watchdog.h"')
    edit(main, '    sleep_ms(500);', '    watchdog_hw->scratch[3] = 0x444f4f02u;\n    watchdog_enable(6500, false);\n    sleep_ms(500);')
    edit(main, '    stdio_init_all();', '    stdio_init_all();\n    watchdog_hw->scratch[3] = 0x444f4f03u;\n    puts("[DOOM] USB initialized");')
    video = target / "src/pico/i_video.c"
    edit(video, '#include "config.h"', '#include "config.h"\n#include "hardware/watchdog.h"\n#include "pico/stdio.h"')
    edit(video, 'void I_InitGraphics(void)\n{', 'void I_InitGraphics(void)\n{\n    watchdog_hw->scratch[3] = 0x444f4f04u;')
    edit(video, '    sem_acquire_blocking(&core1_launch);', '    sem_acquire_blocking(&core1_launch);\n    watchdog_hw->scratch[3] = 0x444f4f05u;')
    edit(video, 'void I_StartFrame (void)\n{\n    // er?\n}', '''void I_StartFrame (void)
{
    static uint32_t frames;
    if (++frames == 1) {
        watchdog_hw->scratch[3] = 0x444f4f06u;
        puts("[DOOM] game loop started");
    }
    watchdog_update();
    if (getchar_timeout_us(0) == 'v')
        printf("[DOOM] frames %lu\\n", (unsigned long)frames);
}''')


def stage(port: Path, target: Path, chainload: bool = False) -> None:
    if target.exists():
        raise ValueError(f"Choose a fresh staging directory: {target}")
    checkout_files(port, target, PORT_REVISION)
    checkout_files(port / "pico/pico-extras", target / "pico/pico-extras", EXTRAS_REVISION)
    boards = target / "pipod-boards"
    boards.mkdir()
    for name in ("proton.h", "pipod_breadboard_pins.h"):
        shutil.copyfile(REPO / "boards" / name, boards / name)
    for name in ("input_mpr121.c", "input_mpr121.h"):
        shutil.copyfile(REPO / "lib/input" / name, target / "src/pico" / name)
    shutil.copyfile(HERE / "proton_wheel.h", target / "src/pico/proton_wheel.h")
    shutil.copyfile(HERE / "doom_touch_hold.h", target / "src/pico/doom_touch_hold.h")
    # The upstream config only enables USB host mode. Use the SDK's CDC config.
    (target / "src/pico/tusb_config.h").unlink()

    edit(target / "CMakeLists.txt", "# Pull in SDK", 'set(PICO_BOARD_HEADER_DIRS "${CMAKE_CURRENT_LIST_DIR}/pipod-boards")\n\n# Pull in SDK')
    pico = target / "src/pico/CMakeLists.txt"
    edit(pico, "${CMAKE_CURRENT_LIST_DIR}/i_input.c", "${CMAKE_CURRENT_LIST_DIR}/i_input.c\n        ${CMAKE_CURRENT_LIST_DIR}/input_mpr121.c")
    edit(pico, "${CMAKE_CURRENT_LIST_DIR}/../../textscreen", "${CMAKE_CURRENT_LIST_DIR}/../../textscreen\n        ${CMAKE_CURRENT_LIST_DIR}/../../pipod-boards")
    for name, old, new in (
        ("DC", 20, 4), ("CS", 17, 14), ("CLK", 18, 2),
        ("MOSI", 19, 3), ("RST", 21, 5), ("BL", 22, -1),
    ):
        edit(pico, f'set(LCD_{name} "{old}")', f'set(LCD_{name} "{new}")')
    edit(pico, "PICO_SCANVIDEO_COLOR_PIN_BASE=30\n    PICO_SCANVIDEO_SYNC_PIN_BASE=30",
         "PICO_SCANVIDEO_COLOR_PIN_BASE=0\n    PICO_SCANVIDEO_SYNC_PIN_BASE=16\n    PIPOD_INTERNAL_SCANVIDEO=1")
    scanvideo = target / "pico/pico-extras/src/rp2_common/pico_scanvideo_dpi/scanvideo.c"
    edit(scanvideo, "    uint pin_mask = 3u << PICO_SCANVIDEO_SYNC_PIN_BASE;",
         "#if !PIPOD_INTERNAL_SCANVIDEO\n    uint pin_mask = 3u << PICO_SCANVIDEO_SYNC_PIN_BASE;")
    edit(scanvideo, "    for(uint8_t i = 0; pin_mask; i++, pin_mask>>=1u) {\n        if (pin_mask & 1) gpio_set_function(i, GPIO_FUNC_PIO0);\n    }",
         "    for(uint8_t i = 0; pin_mask; i++, pin_mask>>=1u) {\n        if (pin_mask & 1) gpio_set_function(i, GPIO_FUNC_PIO0);\n    }\n#endif")
    src = target / "src/CMakeLists.txt"
    edit(src, "USE_PICO_NET=1", "USE_PICO_NET=0")
    edit(target / "src/d_loop.c", "            if (net_client_connected && lplayer_count < 2) {\n                net_client_connected = false;\n                piconet_stop();\n            }", "#if USE_PICO_NET\n            if (net_client_connected && lplayer_count < 2) {\n                net_client_connected = false;\n                piconet_stop();\n            }\n#endif")
    edit(target / "src/doom/m_menu.c", '#else\n    // "Game" for Network', '#elif USE_PICO_NET\n    // "Game" for Network')
    edit(target / "src/doom/g_game.c", "#if PICO_ON_DEVICE\nstatic boolean save_game_clear", "#if PICO_ON_DEVICE && !NO_USE_SAVE\nstatic boolean save_game_clear")
    edit(src, "#NO_USE_LOAD=1\n        #NO_USE_SAVE=1", "NO_USE_LOAD=1\n        NO_USE_SAVE=1")
    edit(src, "        PICO_TIME_DEFAULT_ALARM_POOL_DISABLED=1\n        PICO_TIME_DEFAULT_ALARM_POOL_MAX_TIMERS=1\n", "")
    edit(src, "PICO_CORE1_STACK_SIZE=0x4f8", "PICO_CORE1_STACK_SIZE=0xc00")
    edit(src, "TINY_WAD_ADDR=0x10048000\n            )", "TINY_WAD_ADDR=0x10780000\n            )")
    if chainload:
        linker_dir = target / "proton-chainload"
        linker_dir.mkdir()
        origin = hex(CHAINLOAD_FLASH_START)
        size = hex(CHAINLOAD_FLASH_LIMIT - CHAINLOAD_FLASH_START)
        (linker_dir / "pico_flash_region.ld").write_text(
            f"FLASH(rx) : ORIGIN = {origin}, LENGTH = {size}\n", encoding="ascii"
        )
        edit(src, "        pico_add_extra_outputs(doom_tiny${SUFFIX})",
             '        if(SUFFIX STREQUAL "_nost")\n'
             "            pico_add_linker_script_override_path(doom_tiny${SUFFIX}\n"
             '                "${CMAKE_SOURCE_DIR}/proton-chainload" FILES pico_flash_region.ld)\n'
             "            set_target_properties(doom_tiny${SUFFIX} PROPERTIES\n"
             '                PICOTOOL_EXTRA_UF2_ARGS "--abs-block;0x1077FF00")\n'
             "        endif()\n"
             "        pico_add_extra_outputs(doom_tiny${SUFFIX})")
        edit(src, "        add_wad_flash_budget_check(doom_tiny_nost 0x10048000)\n", "")
    else:
        edit(src, "add_wad_flash_budget_check(doom_tiny_nost 0x10048000)", "add_wad_flash_budget_check(doom_tiny_nost 0x10100000)")
    edit(src, "pico_enable_stdio_uart(doom_tiny${SUFFIX} 0)\n\n\nendfunction()", "pico_enable_stdio_uart(doom_tiny${SUFFIX} 0)\n    pico_enable_stdio_usb(doom_tiny${SUFFIX} 1)\n\nendfunction()")

    edit(target / "src/i_main.c", "    vreg_set_voltage(VREG_VOLTAGE_1_30);\n    // todo pause? is this the cause of the cold start isue?\n    set_sys_clock_khz(270000, true);", "    /* Keep the Proton at the SDK's board clocks. */")
    edit(target / "src/i_main.c", 'bi_decl(bi_3pins_with_names(PICO_AUDIO_I2S_DATA_PIN, "I2S DIN", PICO_AUDIO_I2S_CLOCK_PIN_BASE, "I2S BCK", PICO_AUDIO_I2S_CLOCK_PIN_BASE+1, "I2S LRCK"));', "")
    edit(target / "src/i_sound.c", '    nosound = M_CheckParm("-nosound") > 0;', "    nosound = true; /* The Proton currently has no codec. */")
    keys = target / "src/pico/i_input.c"
    original = keys.read_text(encoding="utf-8")
    begin = original.index("#define PIN_UP 9")
    end = original.index("void I_InputInit(void)", begin)
    keys.write_text(original[:begin] + '#include "proton_wheel.h"\n\n' + original[end:], encoding="utf-8")
    edit(keys, "    I_Pico_CheckSettings();", "    /* Do not read or write the player's flash cache. */")
    edit(target / "src/pico/magc.h", "DISPLAY_SPI_CLOCK_SPEED_HZ 63000000", "DISPLAY_SPI_CLOCK_SPEED_HZ 37500000")
    edit(target / "src/pico/i_video.c", "#ifdef ILI9341\n                .clock_freq = 108000000 / 8,", "#ifdef ILI9341\n                .clock_freq = 12500000,")
    edit(target / "src/pico/i_video.c", "    uint8_t mode1 = DISPLAY_ADDRESS_MODE;\n    mode1 ^= 0x48; // 0x08 bit flips the red and blue colors, 0.40 bit flips the image horizontally, adjust as needed", "    uint8_t mode1 = DCS_ADDRESS_MODE_SWAP_XY | DCS_ADDRESS_MODE_MIRROR_X |\n        DCS_ADDRESS_MODE_MIRROR_Y | DCS_ADDRESS_MODE_BGR;")
    if chainload:
        system = target / "src/pico/i_system.c"
        original = system.read_text(encoding="utf-8")
        begin = original.index("void __attribute((noreturn)) I_Quit (void)")
        end = original.index("\n\n//\n// I_Error", begin)
        system.write_text(original[:begin] + """void __attribute((noreturn)) I_Quit(void)
{
    /* Continue through the ordinary flash boot path to the PiPod player. */
    watchdog_reboot(0, 0, 10);
    for (;;) tight_loop_contents();
}
""" + original[end:], encoding="utf-8")
        edit(target / "src/doom/m_menu.c",
             '    M_StartMessage2(M_SelectEndMessage(),M_QuitResponse,true, "\\n" DOSY);',
             '    M_StartMessage2("Return to PiPod?", M_QuitResponse, true, "\\n" DOSY);')
        add_chainload_diagnostics(target)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--chainload", action="store_true", help="link for Games → DOOM and reboot to PiPod on Quit")
    opts = parser.parse_args()
    stage(opts.port.resolve(), opts.out.resolve(), opts.chainload)


if __name__ == "__main__":
    main()
