#include <stdio.h>
#include "pico/stdlib.h"
#include PIPOD_PINS_HEADER
#include "display.h"
#include "gfx.h"
#include "fonts/fonts.h"
#include "input_mpr121.h"

#define WIDTH 480
#define HEIGHT 320
#define BAND_HEIGHT 48
#define BG GFX_RGB(12, 18, 28)
#define CARD GFX_RGB(30, 43, 58)
#define ACTIVE GFX_RGB(0, 110, 85)
#define FG GFX_RGB(240, 246, 252)
#define SECONDARY GFX_RGB(177, 200, 222)
#define ALERT GFX_RGB(255, 190, 105)

static uint16_t pixels[WIDTH * BAND_HEIGHT];
static char last_edge[48] = "Tap a pad and look for a lit tile";

static gfx_canvas_t band(int16_t y, int16_t h) {
    const gfx_rect_t rect = {0, y, WIDTH, h};
    gfx_canvas_t c = {pixels, rect, rect};
    gfx_fill(&c, BG);
    return c;
}

static void present(const gfx_canvas_t *c) {
    display_blit_async(0, (uint16_t)c->area.y, WIDTH, (uint16_t)c->area.h, c->buf);
    display_wait_idle();
}

static void line(int16_t y, const char *text, uint16_t color) {
    gfx_canvas_t c = band(y, 27);
    gfx_draw_text_clipped(&c, &font_inter_16, 12, y + 20, WIDTH - 24, text, color);
    present(&c);
}

static void draw_electrodes(const uint16_t *deltas, uint16_t mask) {
    for (unsigned row = 0; row < 3; ++row) {
        const int y = 88 + (int)row * 55;
        gfx_canvas_t c = band(y, BAND_HEIGHT);
        for (unsigned col = 0; col < 4; ++col) {
            const unsigned electrode = row * 4 + col;
            const int x = 12 + (int)col * 115;
            const bool touched = (mask & (1u << electrode)) != 0;
            gfx_fill_rect(&c, x, y, 110, BAND_HEIGHT, touched ? ACTIVE : CARD);
            char text[32];
            snprintf(text, sizeof(text), "ELE%u  Pad %u", electrode, 11 - electrode);
            gfx_draw_text(&c, &font_inter_16sb, x + 8, y + 19, text, FG);
            if (deltas) snprintf(text, sizeof(text), "Delta %u", (unsigned)deltas[electrode]);
            else snprintf(text, sizeof(text), "Delta --");
            gfx_draw_text(&c, &font_inter_14, x + 8, y + 39, text, touched ? FG : SECONDARY);
        }
        present(&c);
    }
}

static void touch_edge(uint8_t electrode, bool pressed, void *user) {
    (void)user;
    snprintf(last_edge, sizeof(last_edge), "ELE%u (pad %u) %s", (unsigned)electrode,
             11u - electrode, pressed ? "touched" : "released");
    puts(last_edge);
}

int main(void) {
    stdio_init_all();
    display_config_t panel;
    display_default_config(&panel);
    if (!display_init(&panel)) {
        puts("ST7796 init failed");
        return 1;
    }

    for (int16_t y = 0; y < HEIGHT; y += 32) {
        gfx_canvas_t c = band(y, 32);
        present(&c);
    }
    gfx_canvas_t title = band(4, 41);
    gfx_draw_text(&title, &font_inter_28b, 12, 34, "MPR121 touch tester", FG);
    present(&title);
    line(289, "UART 115200   B switch thresholds   D dump readings", SECONDARY);

    input_mpr121_config_t touch;
    input_mpr121_default_config(&touch);
    touch.i2c = PIPOD_MPR121_I2C;
    touch.sda_gpio = PIPOD_PIN_MPR121_SDA;
    touch.scl_gpio = PIPOD_PIN_MPR121_SCL;
    touch.irq_gpio = PIPOD_PIN_MPR121_IRQ;
    touch.poll_interval_us = 5000;
    touch.event_cb = touch_edge;

    bool trial = true;
    for (;;) {
        char status[80];
        touch.touch_threshold = trial ? PIPOD_MPR121_TOUCH_THRESHOLD : 12;
        touch.release_threshold = trial ? PIPOD_MPR121_RELEASE_THRESHOLD : 6;
        line(49, "Scanning 0x5A to 0x5D", FG);
        draw_electrodes(NULL, 0);
        touch.i2c_baud = 400000;
        if (!input_mpr121_init(&touch)) {
            touch.i2c_baud = 100000;
            (void)input_mpr121_init(&touch);
        }
        if (!input_mpr121_present()) {
            if (input_mpr121_found_address()) {
                snprintf(status, sizeof(status), "ACK at 0x%02X, setup error %d",
                         (unsigned)input_mpr121_found_address(), input_mpr121_last_i2c_error());
            } else {
                snprintf(status, sizeof(status), "No response at 0x5A to 0x5D");
            }
            line(49, status, ALERT);
            line(254, "Check 3.3 V, GND, SDA and SCL. Retrying...", SECONDARY);
            puts(status);
            sleep_ms(1500);
            continue;
        }
        snprintf(status, sizeof(status), "0x%02X  %u kHz  |  Touch %u  Release %u",
                 (unsigned)input_mpr121_found_address(), (unsigned)(touch.i2c_baud / 1000),
                 (unsigned)touch.touch_threshold, (unsigned)touch.release_threshold);
        line(49, status, FG);
        puts(status);
        puts("B switches threshold profiles and recalibrates. D dumps all electrodes.");
        snprintf(last_edge, sizeof(last_edge), "Tap a pad and look for a lit tile");
        uint16_t shown_mask = UINT16_MAX;
        uint64_t repaint_at = 0;
        bool switch_profile = false;
        while (input_mpr121_present()) {
            input_mpr121_poll();
            const uint16_t mask = input_mpr121_touched_mask();
            const int command = getchar_timeout_us(0);
            if (command == 'b' || command == 'B') {
                switch_profile = true;
                break;
            }
            if (command == 'd' || command == 'D') {
                printf("Touch %u Release %u Mask 0x%03X\n", (unsigned)touch.touch_threshold,
                       (unsigned)touch.release_threshold, (unsigned)mask);
                input_mpr121_debug_print();
            }
            const uint64_t now = time_us_64();
            if (mask != shown_mask || now >= repaint_at) {
                uint16_t deltas[INPUT_MPR121_ELECTRODES];
                if (!input_mpr121_read_deltas(deltas)) break;
                draw_electrodes(deltas, mask);
                line(254, last_edge, SECONDARY);
                shown_mask = mask;
                repaint_at = now + 100000;
            }
            sleep_ms(5);
        }
        if (switch_profile) {
            trial = !trial;
            line(254, "Hands off the wheel while recalibrating", ALERT);
            sleep_ms(1000);
            continue;
        }
        snprintf(status, sizeof(status), "Touch read failed (%d). Retrying...",
                 input_mpr121_last_i2c_error());
        line(49, status, ALERT);
        puts(status);
        sleep_ms(1000);
    }
}
