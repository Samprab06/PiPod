/* Scripted host captures of the current UI using the simulator framebuffer. */
#include <assert.h>
#include <stdio.h>
#include "display.h"
#include "gfx_render.h"
#include "ui.h"
#include "sim_display.h"
#include "sim_library.h"
#include "pico/time.h"

static FILE *frames;
static unsigned frame_number;

static void advance(unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        sim_time_advance_us(33333);
        ui_task();
        if (frames && frame_number++ % 3 == 0) {
            const uint16_t *pixels = sim_display_framebuffer();
            fprintf(frames, "P6\n320 240\n255\n");
            for (unsigned p = 0; p < 320 * 240; ++p) {
                const uint16_t color = pixels[p];
                fputc(((color >> 11) & 31) * 255 / 31, frames);
                fputc(((color >> 5) & 63) * 255 / 63, frames);
                fputc((color & 31) * 255 / 31, frames);
            }
        }
        ui_command_t command;
        while (ui_poll_command(&command)) {}
    }
}

static void tap(ui_button_t button) {
    assert(ui_post_button(button, true)); advance(1);
    assert(ui_post_button(button, false)); advance(12);
}

static void turn(int ticks) {
    assert(ui_post_wheel(ticks)); advance(12);
}

static void start(const char *path) {
    frames = fopen(path, "wb"); assert(frames);
    frame_number = 0;
}

static void finish(void) { assert(fclose(frames) == 0); frames = NULL; }

int main(void) {
    display_config_t panel;
    display_default_config(&panel); assert(display_init(&panel));
    ui_config_t config = {.library = sim_library_get(), .target_fps = 30,
        .initial_volume = 60, .long_press_ms = 600, .doom_available = true};
    ui_init(&config); advance(15);

    start("library.ppm");
    advance(15); tap(UI_BTN_WHEEL_BOTTOM); /* Music */
    turn(1); tap(UI_BTN_WHEEL_BOTTOM); /* Artists */
    turn(1); turn(1); turn(-1); tap(UI_BTN_WHEEL_BOTTOM); /* Albums */
    advance(18); tap(UI_BTN_WHEEL_BOTTOM); /* Tracks */
    turn(1); turn(1); advance(20);
    finish();

    ui_track_info_t track;
    assert(sim_song_info(SIM_FIRST_SONG_ID, &track));
    track.queue_index = 1; track.queue_length = 12;
    ui_set_now_playing(&track); ui_set_play_state(UI_PLAY_PLAYING);
    ui_set_position(42000); ui_show_now_playing(); advance(15);
    start("now-playing.ppm");
    for (unsigned i = 0; i < 48; ++i) {
        ui_set_position(42000 + i * 100);
        if (i == 14) ui_set_lyric("Follow the light along the coast");
        if (i == 32) ui_set_lyric("Carry the evening home");
        advance(3);
    }
    finish();

    ui_go_home(); advance(15);
    start("brick-breaker.ppm");
    turn(3); tap(UI_BTN_WHEEL_BOTTOM); /* Games */
    advance(15); tap(UI_BTN_WHEEL_BOTTOM); /* Brick Breaker */
    advance(15); tap(UI_BTN_WHEEL_BOTTOM); /* Launch */
    for (unsigned i = 0; i < 60; ++i) {
        const uint16_t *pixels = sim_display_framebuffer();
        int ball = 160, paddle = 160;
        for (unsigned y = 49; y < 217; ++y) {
            for (unsigned x = 0; x < 320; ++x) {
                if (pixels[y * 320 + x] == GFX_RGB(255, 244, 190)) ball = (int)x;
            }
        }
        int first = -1, last = -1;
        for (unsigned x = 0; x < 320; ++x) {
            if (pixels[222 * 320 + x] == GFX_RGB(225, 240, 255)) {
                if (first < 0) first = (int)x;
                last = (int)x;
            }
        }
        if (first >= 0) paddle = (first + last) / 2;
        const int movement = (ball - paddle) / 16;
        if (movement) assert(ui_post_wheel(movement));
        advance(3);
    }
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM, true)); advance(22);
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM, false)); advance(15);
    finish();
    return 0;
}
