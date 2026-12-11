#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include "display.h"
#include "gfx.h"
#include "gfx_render.h"
#include "ui.h"
#include "pico/time.h"
#include "sim_display.h"

static void frames(unsigned count) {
    for (unsigned i=0; i<count; ++i) { sim_time_advance_us(33333); ui_task(); }
}
static void click(ui_button_t button) {
    assert(ui_post_button(button,true)); frames(1);
    assert(ui_post_button(button,false)); frames(12);
}
static uint32_t capture(const char *path) {
    display_wait_idle();
    FILE *f=fopen(path,"wb"); assert(f);
    fprintf(f,"P6\n320 240\n255\n");
    const uint16_t *pixels=sim_display_framebuffer();
    uint32_t hash=2166136261u;
    for (unsigned i=0; i<320*240; ++i) {
        uint16_t p=pixels[i]; hash=(hash^p)*16777619u;
        fputc(((p>>11)&31)*255/31,f);
        fputc(((p>>5)&63)*255/63,f);
        fputc((p&31)*255/31,f);
    }
    assert(fclose(f)==0); return hash;
}
int main(void) {
    display_config_t panel; display_default_config(&panel);
    assert(display_init(&panel)); gfx_render_init();
    ui_config_t cfg={0}; cfg.target_fps=30; cfg.initial_volume=50; cfg.long_press_ms=600;
    ui_init(&cfg); frames(15);
    capture("main_menu.ppm");
    assert(ui_post_wheel(2)); frames(15); click(UI_BTN_WHEEL_BOTTOM);
    capture("games_menu.ppm");
    click(UI_BTN_WHEEL_BOTTOM);
    uint32_t ready=capture("brickbreaker_ready.ppm");
    const uint16_t colors[]={GFX_RGB(255,116,125),GFX_RGB(255,186,95),GFX_RGB(110,216,176),GFX_RGB(111,178,255)};
    const uint16_t *pixels=sim_display_framebuffer();
    unsigned bricks=0;
    for (unsigned i=0; i<320*240; ++i)
        for (unsigned color=0; color<4; ++color) bricks+=pixels[i]==colors[color];
    assert(bricks>6000);
    click(UI_BTN_WHEEL_BOTTOM);
    uint32_t playing=capture("brickbreaker_playing.ppm");
    assert(ready!=playing);
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM,true)); frames(1);
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM,false)); frames(1);
    uint32_t tapped=capture("brickbreaker_quick_tap.ppm");
    frames(3);
    assert(tapped!=capture("brickbreaker_after_tap.ppm"));
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM,true)); frames(22);
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM,false)); frames(2);
    uint32_t paused=capture("brickbreaker_paused.ppm");
    assert(ui_post_wheel(-2)); frames(6);
    assert(paused==capture("brickbreaker_paused_after_wheel.ppm"));
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM,true)); frames(22);
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM,false)); frames(2);
    assert(paused!=capture("brickbreaker_resumed.ppm"));
    assert(ui_post_wheel(-6)); frames(6);
    capture("brickbreaker_moved.ppm");
    assert(ui_post_button(UI_BTN_NEXT,true)); frames(28);
    assert(ui_post_button(UI_BTN_NEXT,false)); frames(2);
    click(UI_BTN_MENU);
    capture("games_return.ppm");
    click(UI_BTN_MENU);
    capture("main_return.ppm");
    ui_command_t command;
    while (ui_poll_command(&command)) assert(command.type!=UI_CMD_NEXT && command.type!=UI_CMD_SEEK);
    ui_track_info_t track={0}; track.duration_ms=180000;
    ui_set_now_playing(&track); ui_show_now_playing(); frames(15);
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM,true)); frames(22);
    assert(ui_post_button(UI_BTN_WHEEL_BOTTOM,false)); frames(2);
    unsigned toggles=0;
    while (ui_poll_command(&command)) {
        toggles+=command.type==UI_CMD_TOGGLE_PAUSE;
        assert(command.type!=UI_CMD_SEEK);
    }
    assert(toggles==1);
    puts("PASS public wheel/bottom/menu input navigates Games, launches brick breaker, moves and exits");
#if UI_ENABLE_DOOM
    for (unsigned installed = 0; installed < 2; ++installed) {
        cfg.doom_available = installed;
        ui_set_track_notice(UI_PLAYBACK_NOTICE_NONE, NULL);
        ui_init(&cfg); frames(15);
        assert(ui_post_wheel(2)); frames(15); click(UI_BTN_WHEEL_BOTTOM);
        assert(ui_post_wheel(1)); frames(10); click(UI_BTN_WHEEL_BOTTOM);
        assert(ui_poll_command(&command) == (bool)installed);
        if (installed) assert(command.type == UI_CMD_LAUNCH_DOOM);
    }
    puts("PASS Games > DOOM launches only when installed");
#endif
    return 0;
}
