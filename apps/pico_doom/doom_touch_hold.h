#ifndef DOOM_TOUCH_HOLD_H
#define DOOM_TOUCH_HOLD_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t started_ms;
    bool down, fired;
} doom_touch_hold_t;

typedef enum { DOOM_TOUCH_NONE, DOOM_TOUCH_TAP, DOOM_TOUCH_USE, DOOM_TOUCH_MENU } doom_touch_action_t;

static inline doom_touch_action_t doom_touch_hold_update(
    doom_touch_hold_t *state, bool down, uint32_t now_ms) {
    if (!down) {
        const bool tapped = state->down && !state->fired;
        const uint32_t duration = now_ms - state->started_ms;
        state->down = state->fired = false;
        if (!tapped) return DOOM_TOUCH_NONE;
        return duration >= 300u ? DOOM_TOUCH_USE : DOOM_TOUCH_TAP;
    }
    if (!state->down) {
        state->down = true;
        state->started_ms = now_ms;
    }
    if (!state->fired && now_ms - state->started_ms >= 1000u) {
        state->fired = true;
        return DOOM_TOUCH_MENU;
    }
    return DOOM_TOUCH_NONE;
}
#endif
