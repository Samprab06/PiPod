/* Included by the pinned Doom port's i_input.c after its key helpers. */
#include "input_mpr121.h"
#include "pico/time.h"
#include "pipod_breadboard_pins.h"
#include "doom_touch_hold.h"

enum { DOOM_UP, DOOM_DOWN, DOOM_LEFT, DOOM_RIGHT, DOOM_CENTRE, DOOM_SELECT, DOOM_BACK, DOOM_CONTROLS };

void magc_key_init(void)
{
    input_mpr121_config_t config;
    input_mpr121_default_config(&config);
    config.i2c = PIPOD_MPR121_I2C;
    config.sda_gpio = PIPOD_PIN_MPR121_SDA;
    config.scl_gpio = PIPOD_PIN_MPR121_SCL;
    config.irq_gpio = PIPOD_PIN_MPR121_IRQ;
    config.i2c_baud = 100000;
    config.poll_interval_us = 5000;
    config.touch_threshold = PIPOD_MPR121_TOUCH_THRESHOLD;
    config.release_threshold = PIPOD_MPR121_RELEASE_THRESHOLD;
    if (!input_mpr121_init(&config)) puts("[input] MPR121 not detected");

    gpio_init(PIPOD_PIN_BTN_ONBOARD_SELECT);
    gpio_init(PIPOD_PIN_BTN_ONBOARD_MENU);
    gpio_disable_pulls(PIPOD_PIN_BTN_ONBOARD_SELECT);
    gpio_disable_pulls(PIPOD_PIN_BTN_ONBOARD_MENU);
}

void magc_key_scan(void)
{
    static const uint8_t group[12] = {
        [3] = DOOM_CENTRE + 1, [4] = DOOM_UP + 1, [5] = DOOM_UP + 1,
        [6] = DOOM_UP + 1, [7] = DOOM_LEFT + 1, [9] = DOOM_DOWN + 1,
        [10] = DOOM_DOWN + 1, [11] = DOOM_RIGHT + 1,
    };
    static int previous[DOOM_CONTROLS];
    static doom_touch_hold_t centre_hold;
    const bool in_menu = menuactive || gamestate != GS_LEVEL;
    const int code[DOOM_CONTROLS] = {
        SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
        in_menu ? SDL_SCANCODE_RETURN : SDL_SCANCODE_RCTRL,
        in_menu ? SDL_SCANCODE_RETURN : SDL_SCANCODE_SPACE, SDL_SCANCODE_ESCAPE,
    };
    bool down[DOOM_CONTROLS] = {false};
    input_mpr121_poll();
    const uint16_t mask = input_mpr121_touched_mask();
    if (mask) {
        uint16_t delta[12];
        if (!input_mpr121_read_deltas(delta)) return;
        unsigned strongest = 0;
        uint16_t strength = 0;
        for (unsigned i = 0; i < 12; ++i) {
            if (group[i] && (mask & (1u << i)) && delta[i] > strength) {
                strongest = group[i];
                strength = delta[i];
            }
        }
        if (strongest) down[strongest - 1] = true;
    }
    const doom_touch_action_t centre_action = doom_touch_hold_update(
        &centre_hold, (mask & (1u << PIPOD_DFROBOT_CENTRE)) != 0,
        (uint32_t)(time_us_64() / 1000u));
    down[DOOM_CENTRE] = centre_action == DOOM_TOUCH_TAP ||
        (in_menu && centre_action == DOOM_TOUCH_USE);
    if (centre_hold.down || centre_action != DOOM_TOUCH_NONE) {
        down[DOOM_UP] = down[DOOM_DOWN] = down[DOOM_LEFT] = down[DOOM_RIGHT] = false;
    }
    down[DOOM_SELECT] = gpio_get(PIPOD_PIN_BTN_ONBOARD_SELECT) ||
        (!in_menu && centre_action == DOOM_TOUCH_USE);
    down[DOOM_BACK] = centre_action == DOOM_TOUCH_MENU || gpio_get(PIPOD_PIN_BTN_ONBOARD_MENU);
    if (in_menu && down[DOOM_SELECT]) down[DOOM_CENTRE] = false;

    for (unsigned i = 0; i < DOOM_CONTROLS; ++i) {
        const int next = down[i] ? code[i] : 0;
        if (previous[i] == next) continue;
        if (previous[i]) pico_key_up(previous[i], 0, 0);
        if (next) pico_key_down(next, 0, 0);
        previous[i] = next;
    }
}
