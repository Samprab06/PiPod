/**
 * @file main.c
 * @brief PiPod: SD/flash WAV and MP3 playback with TLV320DAC3100 I2S.
 *
 * Core split (docs/design.md):
 *   core 0  input adapters, sliced decoder and I2S DMA producer
 *   core 1  display + UI (ui_init/ui_task/ui_get_perf live here by contract)
 *
 * The display is initialised on core 0 before core 1 starts; after that the UI
 * core owns it.
 *
 * Two firmware images share this source: `pipod` (ILI9341, 320x240) and
 * `pipod_st7796` (ST7796S, 480x320). display.h resolves every display_* call to
 * the selected driver at compile time; all board pins come from
 * pipod_pins.h.
 *
 * Library source at boot (core 0, before core 1): the microSD card first, then
 * the flash media pack, then an empty library.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "hardware/clocks.h"
#include "hardware/spi.h"
#if PIPOD_PROTON_USB_DIAGNOSTICS
#include "hardware/i2c.h"
#endif
#if PIPOD_PICO_CLOCK_TEST || (PIPOD_PROTON_NO_DAC && PIPOD_PROTON_USB_DIAGNOSTICS)
#include "hardware/watchdog.h"
#endif
#include "pico/critical_section.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "pico/time.h"

#include "pipod_pins.h" /* must precede the driver headers: board pin map */

#include "display.h"
#include "gfx_render.h"
#include "fonts.h"
#include "media_library.h"
#include "storage.h"
#include "ui.h"
#include "flash_layout.h"

#include "i2s_out.h"
#include "tlv320dac3100.h"
#include "audio_output.h"
#include "input_buttons.h"
#include "input_mpr121.h"
#include "input_clickwheel.h"
#include "player.h"
#if PIPOD_PROTON_DOOM
#include "proton_doom.h"
#endif

#if PIPOD_DISPLAY_ST7796
#define UI_TARGET_FPS   60u
#else
#define UI_TARGET_FPS   30u
#endif
#define POLL_INTERVAL_US 5000u /**< 200 Hz input poll cadence */
#define REPORT_INTERVAL_US 5000000u
#define FRAME_INTERVAL_US (1000000u / UI_TARGET_FPS)

#if PIPOD_PICO_CLOCK_TEST
/* Scratch registers 4–7 belong to the boot ROM. Consume our selection on
 * boot so an ordinary power cycle returns to 150 MHz. */
static const uint32_t clock_test_magic = 0x50495043u;
static bool clock_test_fast;
static bool wheel_trace;
static uint32_t requested_lcd_hz;

static void clock_test_init(void) {
    const bool boost = watchdog_caused_reboot() && watchdog_hw->scratch[0] == clock_test_magic;
    watchdog_hw->scratch[0] = 0;
    clock_test_fast = boost && set_sys_clock_khz(180000, false);
    if (!clock_test_fast) set_sys_clock_khz(150000, true);
    /* Keep SPI and I2C clocks identical across both CPU settings. */
    clock_configure_undivided(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLKSRC_PLL_USB,
                              clock_get_hz(clk_usb));
}

static void clock_test_toggle(void) {
    watchdog_hw->scratch[0] = clock_test_fast ? 0 : clock_test_magic;
    printf("[clock test] rebooting at %u MHz\n", clock_test_fast ? 150u : 180u);
    stdio_flush();
    watchdog_reboot(0, 0, 100);
    for (;;) tight_loop_contents();
}
#endif

#if PIPOD_PROTON_NO_DAC && PIPOD_PROTON_USB_DIAGNOSTICS
static const uint32_t proton_spi_test_magic = 0x53504938u;
static bool proton_spi_fast, proton_touch_trace;

static void proton_spi_test_init(void) {
    const bool requested = watchdog_caused_reboot() && watchdog_hw->scratch[0] == proton_spi_test_magic;
    watchdog_hw->scratch[0] = 0;
    if (!requested || !set_sys_clock_khz(160000, false)) return;
    clock_configure_undivided(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS,
                              clock_get_hz(clk_sys));
    proton_spi_fast = true;
}

static void proton_spi_test_toggle(void) {
    watchdog_hw->scratch[0] = proton_spi_fast ? 0 : proton_spi_test_magic;
    printf("[LCD] rebooting at %u MHz SPI\n", proton_spi_fast ? 75u : 80u);
    stdio_flush();
    watchdog_reboot(0, 0, 100);
    for (;;) tight_loop_contents();
}
#endif

/** Snapshot of UI-core-only counters, copied to core 0 under a critical
 *  section. */
typedef struct {
    bool               valid;
    ui_perf_t          ui;
    gfx_render_stats_t gfx;
    display_stats_t    panel;
} demo_perf_t;

static demo_perf_t      g_perf;
static critical_section_t g_perf_cs;
static volatile bool    s_ui_ready;

/* The media library lives either on the SD card, in the flash pack or in the
 * demo tables. Whichever provider is ready is set before core 1 starts. */
static media_library_t       g_media_lib;
static const ui_library_t   *g_library;
static bool                  g_media_active;
static uint32_t empty_count(ui_list_kind_t list, uint32_t parent, void *ctx) {
    (void)list; (void)parent; (void)ctx; return 0;
}
static bool empty_item(ui_list_kind_t list, uint32_t parent, uint32_t index,
                       ui_list_item_t *out, void *ctx) {
    (void)list; (void)parent; (void)index; (void)out; (void)ctx; return false;
}
static const gfx_image_t *empty_art(uint32_t album, void *ctx) {
    (void)album; (void)ctx; return NULL;
}
static const ui_library_t empty_library = {empty_count, empty_item, empty_art, NULL};
#ifndef PIPOD_TOUCH_DEBUG
#define PIPOD_TOUCH_DEBUG 0
#endif

/* --- board input maps --------------------------------------------------- */

/* Only on-board buttons remain; GP8/GP9 now belong to microSD.
 * Never use the legacy library default map on this wiring. */
static const input_button_map_t k_breadboard_buttons[] = {
    { .gpio = PIPOD_PIN_BTN_ONBOARD_SELECT, .ui_button = UI_BTN_SELECT, .active_high = true },
    { .gpio = PIPOD_PIN_BTN_ONBOARD_MENU, .ui_button = UI_BTN_MENU, .active_high = true },
};

static input_clickwheel_t s_clickwheel;
#if PIPOD_PICO_RECOVERY
static uint16_t last_touch_mask, last_active_touch;
static unsigned touch_changes, wheel_events, button_events;
static uint32_t max_touch_poll_us;
#endif
static void clickwheel_ticks(int16_t ticks, void *user) {
    (void)user;
#if PIPOD_PICO_RECOVERY
    ++wheel_events;
#endif
    (void)ui_post_wheel(ticks);
}
static void clickwheel_button(input_clickwheel_button_t button, bool down, void *user) {
    (void)user;
    static const ui_button_t map[] = {UI_BTN_COUNT, UI_BTN_MENU, UI_BTN_NEXT,
        UI_BTN_WHEEL_BOTTOM, UI_BTN_PREV, UI_BTN_WHEEL_CENTRE};
#if PIPOD_PROTON_NO_DAC && PIPOD_PROTON_USB_DIAGNOSTICS
    if (proton_touch_trace) printf("[wheel button] %u %s\n", (unsigned)button, down ? "down" : "up");
#endif
#if PIPOD_PICO_RECOVERY
    if (down) ++button_events;
#endif
    if ((unsigned)button < count_of(map)) (void)ui_post_button(map[button], down);
}

static void init_mpr121(void) {
    input_mpr121_config_t cfg;
    input_mpr121_default_config(&cfg);
    cfg.i2c = PIPOD_MPR121_I2C;
    cfg.sda_gpio = PIPOD_PIN_MPR121_SDA;
    cfg.scl_gpio = PIPOD_PIN_MPR121_SCL;
    cfg.irq_gpio = PIPOD_PIN_MPR121_IRQ;
    cfg.touch_threshold = PIPOD_MPR121_TOUCH_THRESHOLD;
    cfg.release_threshold = PIPOD_MPR121_RELEASE_THRESHOLD;
    cfg.poll_interval_us = 5000;
    input_clickwheel_config_t wheel;
    input_clickwheel_dfrobot_config(&wheel);
#if PIPOD_PICO_RECOVERY
    cfg.i2c_baud = 100000;
#endif
#if PIPOD_PICO_RECOVERY || PIPOD_PROTON_NO_DAC
    wheel.tap_ms = wheel.hold_ms;
#endif
#if PIPOD_PROTON_NO_DAC
    /* A stationary finger can briefly overlap an adjacent 45-degree sector. */
    wheel.move_deg10 = 400;
    /* Pad 4 is left and pad 0 is right in the current Proton orientation. */
    wheel.swipe_left_mask = 1u << wheel.ring[6];
    wheel.swipe_right_mask = 1u << wheel.ring[2];
    /* A top tap can peak on either of the sectors next to pad 6. */
    wheel.function[wheel.ring[7]] = CLICKWHEEL_MENU;
    wheel.keep_menu_on_adjacent_pads = true;
#endif
    input_clickwheel_init(&s_clickwheel, &wheel, clickwheel_ticks, clickwheel_button, NULL);
#if PIPOD_PICO_RECOVERY
    (void)input_mpr121_init(&cfg);
#else
    if (!input_mpr121_init(&cfg)) {
        cfg.i2c_baud = 100000;
        (void)input_mpr121_init(&cfg);
    }
#endif
    if (!input_mpr121_present()) {
#if PIPOD_PICO_WHEEL_ONLY
        printf("[input] WARNING: MPR121 not found/configured (I2C %d)\n",
               input_mpr121_last_i2c_error());
#else
        printf("[input] WARNING: MPR121 not found/configured (I2C %d); "
               "on-board buttons remain available\n",
               input_mpr121_last_i2c_error());
#endif
    } else {
        printf("[input] MPR121 found at 0x%02X, %u kHz, touch %u/release %u\n",
               (unsigned)input_mpr121_found_address(), (unsigned)(cfg.i2c_baud / 1000),
               (unsigned)cfg.touch_threshold, (unsigned)cfg.release_threshold);
    }
    printf("[input] DFRobot wheel, reversed cable; pad %u MENU, pad %u NEXT, pad %u PREV\n",
           11u - wheel.ring[0], 11u - wheel.ring[2], 11u - wheel.ring[6]);
#if PIPOD_PICO_WHEEL_ONLY || PIPOD_PROTON_NO_DAC
    printf("[input] bottom: SELECT in menus, SCRUB in Now Playing; hold bottom to pause/resume\n");
#else
    printf("[input] menus: centre SELECT, bottom PLAY/PAUSE; Now Playing: centre PLAY/PAUSE, bottom SCRUB\n");
#endif
    printf("[input] tap <=%u ms; hold starts at %u ms; %u ticks/rev\n",
           (unsigned)wheel.tap_ms, (unsigned)wheel.hold_ms, (unsigned)wheel.ticks_per_rev);
}

static void poll_mpr121(void) {
#if PIPOD_PICO_RECOVERY
    const uint32_t start = time_us_32();
#endif
    input_mpr121_poll();
    const uint16_t mask = input_mpr121_present() ? input_mpr121_touched_mask() : 0;
#if PIPOD_TOUCH_DEBUG
    static uint16_t previous;
    if (mask != previous) {
        printf("[touch] ch mask 0x%04X pads {", mask);
        bool comma = false;
        for (unsigned ch=0; ch<12; ++ch) if (mask & (1u << ch)) {
            printf("%s%u", comma ? "," : "", 11-ch); comma = true;
        }
        printf("}\n"); previous = mask;
    }
#endif
#if PIPOD_PICO_RECOVERY
    if (mask != last_touch_mask) {
        last_touch_mask = mask;
        if (mask) last_active_touch = mask;
        ++touch_changes;
    }
    input_clickwheel_feed(&s_clickwheel, NULL, mask, (uint32_t)(time_us_64() / 1000u));
    const uint32_t elapsed = time_us_32() - start;
    if (elapsed > max_touch_poll_us) max_touch_poll_us = elapsed;
#else
    uint16_t delta[12];
    if (mask && !input_mpr121_read_deltas(delta)) return;
    input_clickwheel_feed(&s_clickwheel, mask ? delta : NULL, mask,
                          (uint32_t)(time_us_64() / 1000u));
#endif
}

#if PIPOD_PICO_CLOCK_TEST || PIPOD_PROTON_USB_DIAGNOSTICS
static void print_wheel_trace(void) {
    uint16_t delta[INPUT_MPR121_ELECTRODES];
    if (!input_mpr121_read_deltas(delta)) {
        printf("[wheel raw] unavailable, I2C %d\n", input_mpr121_last_i2c_error());
        return;
    }
    printf("[wheel raw] mask 0x%03X delta ELE11..0: %u %u %u %u %u %u %u %u | %u %u %u %u\n",
           (unsigned)input_mpr121_touched_mask(),
           delta[11], delta[10], delta[9], delta[8], delta[7], delta[6], delta[5], delta[4],
           delta[3], delta[2], delta[1], delta[0]);
}
#endif

/* --- core 1: display + UI ---------------------------------------------- */

static void collect_perf(void) {
    ui_perf_t p;
    ui_get_perf(&p, true);

    gfx_render_stats_t gs;
    gfx_render_get_stats(&gs);
    gfx_render_reset_stats();

    display_stats_t ds;
    display_get_stats(&ds);
    display_reset_stats();

    critical_section_enter_blocking(&g_perf_cs);
    g_perf.ui = p;
    g_perf.gfx = gs;
    g_perf.panel = ds;
    g_perf.valid = true;
    critical_section_exit(&g_perf_cs);
}

static void ui_core_entry(void) {
    const ui_config_t cfg = {
        .library = g_library,
        .target_fps = UI_TARGET_FPS,
        .initial_volume = PLAYER_INITIAL_VOLUME,
        .long_press_ms = 600,
#if PIPOD_PROTON_DOOM
        .doom_available = proton_doom_available(),
#endif
    };
    ui_init(&cfg);
    s_ui_ready = true;

    absolute_time_t last_stats = get_absolute_time();

    for (;;) {
        const absolute_time_t frame_start = get_absolute_time();
#if PIPOD_PICO_CLOCK_TEST
        critical_section_enter_blocking(&g_perf_cs);
        const uint32_t lcd_hz = requested_lcd_hz;
        requested_lcd_hz = 0;
        critical_section_exit(&g_perf_cs);
        if (lcd_hz) {
            const uint32_t actual = display_set_spi_clock(lcd_hz);
            printf("[LCD] SPI %lu Hz\n", (unsigned long)actual);
        }
#endif
        ui_task();
        sleep_until(delayed_by_us(frame_start, FRAME_INTERVAL_US));

        const absolute_time_t now = get_absolute_time();
        if (absolute_time_diff_us(last_stats, now) >= (int64_t)REPORT_INTERVAL_US) {
            collect_perf();
            last_stats = now;
        }
    }
}

/* --- core 0: reporting -------------------------------------------------- */

static void print_perf_report(void) {
    demo_perf_t p;
    critical_section_enter_blocking(&g_perf_cs);
    p = g_perf;
    const bool valid = g_perf.valid;
    critical_section_exit(&g_perf_cs);

    if (!valid) {
        printf("[perf] UI counters not ready yet\n");
    } else {
        uint32_t slots = p.ui.frames + p.ui.idle_frames;
        uint32_t fps10 = p.ui.elapsed_ms ? slots * 10000u / p.ui.elapsed_ms : 0;
        /* Compact UART report: the old multi-line dump could starve audio
         * for longer than the PCM queue at 115200 baud. */
        printf("[perf] UI %lu.%lu/%u fps cpu %lu%% max %lu us drop %lu; "
               "panel %lu B DMA %lu us\n",
               (unsigned long)(fps10/10), (unsigned long)(fps10%10), UI_TARGET_FPS,
               (unsigned long)p.ui.cpu_load_pct, (unsigned long)p.ui.max_frame_us,
               (unsigned long)p.ui.dropped_inputs, (unsigned long)p.panel.bytes_sent,
               (unsigned long)p.panel.dma_busy_us);
    }
    /* Player report is emitted separately by the main loop after a refill. */
}

/* --- media library scan report ----------------------------------------- */

static const char *art_type_name(const media_meta_t *meta) {
    switch (meta->art.type) {
        case MEDIA_ART_JPEG:
            return "jpeg";
        case MEDIA_ART_PNG:
            return "png";
        case MEDIA_ART_OTHER:
            return "other";
        default:
            return "none";
    }
}

static const char *art_result_name(uint8_t state) {
    switch (state) {
        case MEDIA_LIB_ART_DECODED:
            return "decoded";
        case MEDIA_LIB_ART_PLACEHOLDER:
            return "placeholder";
        default:
            return "not cached";
    }
}

/** Called once per file during a full scan (never on a cache hit). */
static void scan_report(const media_scan_report_t *r) {
    if (r == NULL) {
        return;
    }
    if (r->meta == NULL) {
        printf("[scan] %2u/%u %-30s SKIPPED (status %d)\n", (unsigned)(r->index + 1u),
               (unsigned)r->count, r->name != NULL ? r->name : "?",
               (int)r->meta_status);
        return;
    }
    const media_meta_t *m = r->meta;
    const unsigned secs = m->duration_ms / 1000u;
    printf("[scan] %2u/%u %-26s %-5s %-24s %-22s %-22s %u:%02u %5lu Hz %uch "
           "%4lu kbps  art %s/%s\n",
           (unsigned)(r->index + 1u), (unsigned)r->count,
           r->name != NULL ? r->name : "?", media_format_name(m->format),
           m->title[0] != '\0' ? m->title : "(untitled)",
           m->artist[0] != '\0' ? m->artist : "(no artist)",
           m->album[0] != '\0' ? m->album : "(no album)", secs / 60u, secs % 60u,
           (unsigned long)m->sample_rate, (unsigned)m->channels,
           (unsigned long)m->bitrate_kbps, art_type_name(m),
           art_result_name(r->album_art));
}

/** Per-track report when the index came from the cache (no file is parsed). */
static void print_cached_tracks(void) {
    const media_scan_stats_t *st = media_library_stats(&g_media_lib);
    const ui_library_t *lib = media_library_ui(&g_media_lib);
    for (uint16_t i = 0; i < st->tracks; i++) {
        media_track_info_t ti;
        if (!media_library_track(&g_media_lib, MEDIA_LIB_TRACK_ID_BASE + i, &ti)) {
            continue;
        }
        const unsigned secs = ti.duration_ms / 1000u;
        const bool art = lib != NULL &&
                         lib->get_album_art(ti.album_id, lib->ctx) != NULL;
        printf("[scan] %2u/%u %-26s %-5s %-24s %-22s %-22s %u:%02u %5lu Hz %uch "
               "%4lu kbps  art %s\n",
               (unsigned)(i + 1u), (unsigned)st->tracks, "(cache)",
               media_format_name(ti.format),
               ti.title[0] != '\0' ? ti.title : "(untitled)",
               ti.artist[0] != '\0' ? ti.artist : "(no artist)",
               ti.album[0] != '\0' ? ti.album : "(no album)", secs / 60u, secs % 60u,
               (unsigned long)ti.sample_rate, (unsigned)ti.channels,
               (unsigned long)ti.bitrate_kbps, art ? "cached" : "none");
    }
}

/** Print the counts of whichever source just built the index. */
static void report_library(const char *source, uint32_t scan_ms) {
    const media_scan_stats_t *st = media_library_stats(&g_media_lib);
    printf("[media] %s%s: %u tracks, %u albums, %u artists from %u files\n", source,
           st->cache_hit ? " (cache hit)" : "", (unsigned)st->tracks,
           (unsigned)st->albums, (unsigned)st->artists, (unsigned)st->files);
    printf("[media] scan time %lu ms (UART report included), parses %lu, "
           "art decodes %lu, cached covers %u (%u placeholders), cache %lu B\n",
           (unsigned long)scan_ms, (unsigned long)st->parse_calls,
           (unsigned long)st->art_decodes, (unsigned)st->art_albums,
           (unsigned)st->art_placeholders, (unsigned long)st->cache_bytes);
}

/**
 * Pick the library source. Runs on core 0 before core 1 exists: flash cache
 * writes (SD and pack scans alike) stall XIP and must not overlap the UI.
 *
 *   1. microSD card (metadata only, never audio bytes), if mounted and it has
 *      at least one playable track;
 *   2. the flash media pack at 0x00100000;
 *   3. the built-in demo tables.
 */
static void init_media_library(void) {
    if (storage_mount()) {
        const storage_info_t *info = storage_info();
        const unsigned long mb = (unsigned long)(info->capacity_bytes / (1024ull * 1024ull));
        printf("[sd] %s card, %lu MB, SPI %lu Hz, product \"%s\"\n",
               storage_card_type_str(info->card_type), mb,
               (unsigned long)info->spi_hz, info->product);

        const absolute_time_t t0 = get_absolute_time();
        const bool scanned = media_library_scan_sd(&g_media_lib, STORAGE_ROOT, scan_report);
        const uint32_t scan_ms =
            (uint32_t)(absolute_time_diff_us(t0, get_absolute_time()) / 1000);
        const media_scan_stats_t *st = media_library_stats(&g_media_lib);

        if (scanned && st->valid && media_library_ready(&g_media_lib)) {
            if (st->cache_hit) {
                print_cached_tracks();
            }
            g_library = media_library_ui(&g_media_lib);
            g_media_active = true;
            report_library("SD card", scan_ms);
            return;
        }
        printf("[media] SD card: no usable tracks (%u files, %u skipped)\n",
               (unsigned)st->files, (unsigned)st->skipped);
    } else {
        printf("[sd] no card / mount failed (SPI1 MISO GP%u CS GP%u SCK GP%u MOSI GP%u)\n",
               PIPOD_PIN_SD_MISO, PIPOD_PIN_SD_CS, PIPOD_PIN_SD_SCK, PIPOD_PIN_SD_MOSI);
    }

#if !PIPOD_PICO_SD_ONLY && !PIPOD_PROTON_DOOM
    const absolute_time_t t0 = get_absolute_time();
    const bool scanned = media_library_scan(&g_media_lib, scan_report);
    const uint32_t scan_ms =
        (uint32_t)(absolute_time_diff_us(t0, get_absolute_time()) / 1000);

    const media_scan_stats_t *st = media_library_stats(&g_media_lib);
    if (scanned && st->valid && media_library_ready(&g_media_lib)) {
        if (st->cache_hit) {
            print_cached_tracks();
        }
        g_library = media_library_ui(&g_media_lib);
        g_media_active = true;
        report_library("flash media pack", scan_ms);
        return;
    }

    g_library = &empty_library;
    g_media_active = false;
    if (st->files == 0u) {
        printf("[media] no media pack; using an EMPTY library\n");
        printf("[media] (flash dist/test_songs.uf2 or insert a card, then rerun)\n");
    } else {
        printf("[media] pack has no usable tracks (%u files, %u skipped); "
               "using an EMPTY library\n",
               (unsigned)st->files, (unsigned)st->skipped);
    }
#else
    g_library = &empty_library;
    g_media_active = false;
    printf("[media] no usable SD music; using an EMPTY library\n");
#endif
}

/* --- boot banner -------------------------------------------------------- */

static void print_banner(void) {
#if PIPOD_PICO_SD_ONLY
    printf("\n=== PiPod: Raspberry Pi Pico RP2040 / SD music ===\n");
#if PIPOD_PICO_RECOVERY
    puts("[build] Pico playback diagnostics: USB t toggles a built-in 1 kHz tone");
#endif
#else
    printf("\n=== PiPod: music player UI on the Purdue Proton (RP2350B) ===\n");
#endif
    printf("firmware: %s  %ux%u landscape\n", display_name(), (unsigned)display_width(),
           (unsigned)display_height());
    printf("clk_sys: %lu Hz\n", (unsigned long)clock_get_hz(clk_sys));
    printf("core 0: input + WAV/MP3 audio; core 1: display + UI\n");
#if PIPOD_PICO_SD_ONLY
    printf("USB serial diagnostics; wheel-only controls\n");
#else
    printf("uart0: GP0 TX / GP1 RX, 115200 8N1 (debug probe)\n");
    printf("buttons (active high): GP%u select, GP%u menu\n",
           PIPOD_PIN_BTN_ONBOARD_SELECT, PIPOD_PIN_BTN_ONBOARD_MENU);
#endif
    printf("display: CS GP%u SCK GP%u MOSI GP%u DC GP%u RST GP%u "
           "(BL tied to 3V3, no MISO)\n", PIPOD_PIN_DISPLAY_CS,
           PIPOD_PIN_DISPLAY_SCK, PIPOD_PIN_DISPLAY_MOSI,
           PIPOD_PIN_DISPLAY_DC, PIPOD_PIN_DISPLAY_RST);
    printf("microSD: SPI1 MISO GP%u CS GP%u SCK GP%u MOSI GP%u\n",
           PIPOD_PIN_SD_MISO, PIPOD_PIN_SD_CS, PIPOD_PIN_SD_SCK, PIPOD_PIN_SD_MOSI);
}

/* --- input setup -------------------------------------------------------- */

static void init_buttons(void) {
#if !PIPOD_PICO_WHEEL_ONLY
    input_buttons_init(k_breadboard_buttons,
                       sizeof(k_breadboard_buttons) / sizeof(k_breadboard_buttons[0]), 5);
#else
    (void)k_breadboard_buttons;
#endif
}

/* --- main --------------------------------------------------------------- */

static void draw_boot(gfx_canvas_t *canvas, void *user) {
    const char *status = user;
    const int center = GFX_SCREEN_W / 2;
    const int base = GFX_SCREEN_H / 2;
    const gfx_color_t accent = GFX_RGB(116, 196, 252);
    gfx_fill(canvas, GFX_RGB(13, 25, 42));
    gfx_fill_round_rect(canvas, center - 18, base - 53, 36, 4, 2, accent);
    gfx_draw_text(canvas, &font_inter_28b,
                  center - gfx_text_width(&font_inter_28b, "PiPod") / 2,
                  base, "PiPod", GFX_RGB(247, 250, 255));
    gfx_draw_text(canvas, &font_inter_14,
                  center - gfx_text_width(&font_inter_14, status) / 2,
                  base + 28, status, accent);
}

static void show_boot(const char *status) {
    gfx_direct_begin_frame();
    gfx_invalidate_all();
    gfx_render(draw_boot, (void *)status);
    display_wait_idle();
}

int main(void) {
#if PIPOD_PROTON_DOOM
    const uint32_t doom_last_stage = proton_doom_last_stage();
#endif
#if PIPOD_PICO_CLOCK_TEST
    clock_test_init();
#elif PIPOD_PROTON_NO_DAC && PIPOD_PROTON_USB_DIAGNOSTICS
    proton_spi_test_init();
#elif PIPOD_PICO_SD_ONLY
    set_sys_clock_khz(150000, true);
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS,
                    clock_get_hz(clk_sys), clock_get_hz(clk_sys));
#endif
    stdio_init_all();
    sleep_ms(100);
#if PIPOD_PROTON_DOOM
    if (doom_last_stage) printf("[DOOM] last stage %lu\n", (unsigned long)doom_last_stage);
#endif

    print_banner();

    /* Display: pins come from the board header and override the driver's
     * compile-time defaults through the runtime config. */
    display_config_t dcfg;
    display_default_config(&dcfg);
    dcfg.pin_cs = (uint)PIPOD_PIN_DISPLAY_CS;
    dcfg.pin_sck = (uint)PIPOD_PIN_DISPLAY_SCK;
    dcfg.pin_mosi = (uint)PIPOD_PIN_DISPLAY_MOSI;
    dcfg.pin_dc = (uint)PIPOD_PIN_DISPLAY_DC;
    dcfg.pin_rst = (uint)PIPOD_PIN_DISPLAY_RST;
#if !PIPOD_DISPLAY_ST7796 && defined(PIPOD_PIN_DISPLAY_MISO)
    dcfg.pin_miso = (uint)PIPOD_PIN_DISPLAY_MISO;
#endif
#if !PIPOD_DISPLAY_ST7796 && defined(PIPOD_PIN_DISPLAY_BL)
    dcfg.pin_bl = (uint)PIPOD_PIN_DISPLAY_BL;
#endif
    const bool display_ok = display_init(&dcfg);
    if (display_ok) {
#if PIPOD_PROTON_NO_DAC
        display_set_rotation(DISPLAY_LANDSCAPE_FLIPPED);
#endif
#if PIPOD_PROTON_NO_DAC && PIPOD_PROTON_USB_DIAGNOSTICS
        if (proton_spi_fast) display_set_spi_clock(80000000u);
#endif
        gfx_render_init();
#if PIPOD_PICO_RECOVERY
        gfx_direct_set_enabled(false);
#endif
        show_boot("Starting up");
    }
    display_selftest_t st = {0};
    const display_selftest_result_t selftest = display_self_test(&st);

    printf("[display] %s init %s  SPI %lu Hz  %ux%u landscape\n", display_name(),
           display_ok ? "PASS" : "FAIL", (unsigned long)display_get_spi_clock(),
           (unsigned)display_width(), (unsigned)display_height());
    if (selftest == DISPLAY_SELFTEST_UNSUPPORTED) {
        printf("[display] no readback: the module has no MISO, write-only run\n");
    } else {
        printf("[display] self-test %s  id 0x%06lX  miso_alive=%u madctl_ok=%u "
               "pixfmt_ok=%u display_on=%u\n",
               selftest == DISPLAY_SELFTEST_OK ? "PASS" : "FAIL",
               (unsigned long)st.rddid, (unsigned)st.miso_alive,
               (unsigned)st.madctl_ok, (unsigned)st.pixfmt_ok,
               (unsigned)st.display_on);
    }

    critical_section_init(&g_perf_cs);

    init_buttons();
    init_mpr121();
#if PIPOD_PICO_WHEEL_ONLY
    printf("[input] eight-sector wheel controls armed\n");
#else
    printf("[input] buttons armed\n");
#endif

    /* Try the card and then the pack. Scan before core 1 starts so the
     * library can write its flash cache safely. */
    if (display_ok) show_boot("Loading music library");
    init_media_library();
    /* Read the independent hardware dividers after SD mounting/fallback.
     * A missing card can leave SPI1 at its low initialisation clock. */
    printf("[clocks] spi_get_baudrate: SPI0 display %lu Hz; SPI1 SD %lu Hz "
           "(SD target %lu Hz; mount fallback allowed)\n",
           (unsigned long)spi_get_baudrate(spi0),
           (unsigned long)spi_get_baudrate(spi1), (unsigned long)STORAGE_SD_SPI_HZ);
    player_set_library(g_library, g_media_active ? &g_media_lib : NULL);

    if (display_ok) show_boot("Starting audio");
    const bool i2s_ok = i2s_out_init(); /* supply BCLK before enabling DAC PLL */
#if PIPOD_PROTON_NO_DAC
    const bool dac_ok = true; /* No external codec is required in this build. */
    printf("[audio] I2S %s; external DAC disabled\n", i2s_ok ? "ready" : "failed");
#else
    const bool dac_ok = tlv_init();
    audio_output_init();
    printf("[audio] I2S %s; TLV320DAC3100 %s (0x18, BCLK PLL, 32-bit slots)\n",
           i2s_ok ? "ready" : "failed", dac_ok ? "ready" : "failed");
#endif

    multicore_launch_core1(ui_core_entry);

    /* The player publishes through ui_set_*() after the UI has initialized. */
    uint32_t waited_ms = 0;
    while (!s_ui_ready) {
        sleep_ms(1);
        waited_ms++;
        if (waited_ms == 3000u) {
            printf("[ui] still waiting for core 1 to finish ui_init...\n");
        }
    }
    player_init(i2s_ok, dac_ok);
    printf("[ui] core 1 ready; library: %u artists, %u albums, %u songs, "
           "%u playlists (%s)\n",
           (unsigned)g_library->count(UI_LIST_ARTISTS, UI_ID_ALL, g_library->ctx),
           (unsigned)g_library->count(UI_LIST_ALBUMS, UI_ID_ALL, g_library->ctx),
           (unsigned)g_library->count(UI_LIST_SONGS, UI_ID_ALL, g_library->ctx),
           (unsigned)g_library->count(UI_LIST_PLAYLISTS, UI_ID_ALL, g_library->ctx),
           g_media_active ? "media library" : "empty library");

    absolute_time_t next_poll = get_absolute_time();
    absolute_time_t last_report = get_absolute_time();
    bool player_report_pending = false;

    for (;;) {
        if (time_reached(next_poll)) {
            const absolute_time_t sample_start = get_absolute_time();
            input_buttons_poll();
            poll_mpr121();
            next_poll = delayed_by_us(sample_start, POLL_INTERVAL_US);
        }
        player_update();
#if PIPOD_PICO_RECOVERY
        const int key = getchar_timeout_us(0);
        if (key == 't') player_toggle_test_tone();
#if PIPOD_PICO_CLOCK_TEST
        if (key == 'o') clock_test_toggle();
        if (key == 'p') player_test_first_track();
        if (key == 'w') player_test_pcm();
        if (key == 'q') player_test_stop();
        if (key == 'v') player_print_status();
        if (key >= '0' && key <= '2') {
            static const uint32_t lcd_hz[] = {8000000, 12000000, 24000000};
            critical_section_enter_blocking(&g_perf_cs);
            requested_lcd_hz = lcd_hz[key - '0'];
            critical_section_exit(&g_perf_cs);
        }
        if (key == 'x') {
            wheel_trace = !wheel_trace;
            printf("[wheel raw] %s\n", wheel_trace ? "on" : "off");
        }
        static absolute_time_t next_wheel_trace;
        if (wheel_trace && time_reached(next_wheel_trace)) {
            print_wheel_trace();
            next_wheel_trace = make_timeout_time_ms(100);
        }
        if (key == 'h') {
            printf("[clock test] CPU %lu Hz, LCD %lu Hz, SD %lu Hz. o=switch CPU, t=tone, p=first track, w=next WAV, v=status, q=stop\n",
                   (unsigned long)clock_get_hz(clk_sys), (unsigned long)spi_get_baudrate(spi0),
                   (unsigned long)spi_get_baudrate(spi1));
            puts("[clock test] 0=LCD 8 MHz, 1=LCD 12 MHz, 2=LCD 24 MHz, x=raw wheel trace");
        }
#endif
#endif
#if PIPOD_PROTON_USB_DIAGNOSTICS
        const int diagnostic_key = getchar_timeout_us(0);
#if !PIPOD_PROTON_NO_DAC
        if (diagnostic_key == 'd') {
            printf("[dac] boot init %s\n", dac_ok ? "PASS" : "FAIL");
            tlv_print_i2c_probe();
        }
#endif
        if (diagnostic_key == 'm') {
            printf("[mpr121] init %s address 0x%02X I2C %d\n",
                   input_mpr121_present() ? "PASS" : "FAIL",
                   (unsigned)input_mpr121_found_address(), input_mpr121_last_i2c_error());
            print_wheel_trace();
        }
#if !PIPOD_PROTON_NO_DAC
        if (diagnostic_key == 'i') {
            const uint8_t status_reg = 0x00;
            uint8_t status[2] = {0};
            const int index = i2c_write_timeout_us(i2c0, 0x5A, &status_reg, 1, true, 3000);
            const int count = index == 1 ?
                i2c_read_timeout_us(i2c0, 0x5A, status, sizeof status, false, 3000) : 0;
            printf("[I2C0] MPR121 0x5A index %d read %d status 0x%02X%02X\n",
                   index, count, (unsigned)status[1], (unsigned)status[0]);
        }
#endif
        if (diagnostic_key == 'p') player_test_first_track();
        if (diagnostic_key == 'v') player_print_status();
#if PIPOD_PROTON_DOOM
        if (diagnostic_key == 'g' && proton_doom_available()) proton_doom_launch();
        if (diagnostic_key == 'l') printf("[DOOM] available %u; last stage %lu\n",
            (unsigned)proton_doom_available(), (unsigned long)doom_last_stage);
#endif
#if PIPOD_PROTON_NO_DAC
        if (diagnostic_key == 'o') proton_spi_test_toggle();
        if (diagnostic_key == 'h') {
            printf("[clocks] CPU %lu Hz; LCD SPI %lu Hz; SD SPI %lu Hz\n",
                   (unsigned long)clock_get_hz(clk_sys), (unsigned long)display_get_spi_clock(),
                   (unsigned long)spi_get_baudrate(spi1));
        }
        if (diagnostic_key == 'x') proton_touch_trace = !proton_touch_trace;
        static absolute_time_t next_touch_trace;
        if (proton_touch_trace && time_reached(next_touch_trace)) {
            print_wheel_trace();
            next_touch_trace = make_timeout_time_ms(200);
        }
#endif
#endif

        const absolute_time_t now = get_absolute_time();
        if (absolute_time_diff_us(last_report, now) >= (int64_t)REPORT_INTERVAL_US) {
            last_report = now;
            print_perf_report();
            player_report_pending = true;
        } else if (player_report_pending && (i2s_out_free_frames() == 0 ||
                   absolute_time_diff_us(last_report, now) > 100000)) {
            player_print_status();
            player_report_pending = false;
#if PIPOD_PICO_RECOVERY
            printf("[wheel] mask 0x%03X last active 0x%03X changes %u scroll %u buttons %u poll max %lu us I2C %d\n",
                   (unsigned)last_touch_mask, (unsigned)last_active_touch, touch_changes, wheel_events, button_events,
                   (unsigned long)max_touch_poll_us, input_mpr121_last_i2c_error());
            max_touch_poll_us = 0;
#endif
        }

        sleep_us(200); /* audio producer runs faster than the 200Hz input poll */
    }
}
