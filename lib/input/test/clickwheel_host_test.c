#include "input_clickwheel.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

static input_clickwheel_t w;
static int total, edges;
static input_clickwheel_button_t last;
static bool last_down;
static void wheel(int16_t ticks, void *user) { (void)user; total += ticks; }
static void button(input_clickwheel_button_t b, bool down, void *user) {
    (void)user; ++edges; last = b; last_down = down;
}
static void reset(void) {
    total = edges = 0;
    input_clickwheel_init(&w, NULL, wheel, button, NULL);
}
static void pad(unsigned e, uint32_t ms) {
    uint16_t d[12] = {0};
    if (e < 12) d[e] = 100;
    input_clickwheel_feed(&w, d, e < 12 ? (uint16_t)(1u << e) : 0, ms);
}
/* Interpolated adjacent-pad strengths giving a precise circular angle. */
static void angle(float deg, uint32_t ms) {
    float pos = deg * 11 / 360;
    unsigned a = (unsigned)pos % 11, b = (a + 1) % 11;
    float f = pos - floorf(pos), step = 6.28318530718f / 11;
    uint16_t d[12] = {0};
    d[a] = (uint16_t)lroundf(10000 * sinf((1-f)*step));
    d[b] = (uint16_t)lroundf(10000 * sinf(f*step));
    input_clickwheel_feed(&w, d, (uint16_t)((1u << a) | (1u << b)), ms);
}
int main(void) {
    reset();
    for (unsigned k = 0; k <= 22; ++k) pad(k % 11, k * 20);
    pad(12, 500);
    assert(total > 40 && edges == 0);
    reset();
    for (unsigned k = 0; k <= 22; ++k) pad((22-k) % 11, k * 20);
    pad(12, 500);
    assert(total < -40 && edges == 0);
    reset(); pad(0, 0); pad(0, 100); pad(12, 200);
    assert(edges == 2 && last == CLICKWHEEL_MENU && !last_down && total == 0);
    reset(); pad(3, 100); pad(3, 599); assert(edges == 0);
    pad(3, 600); assert(edges == 1 && last == CLICKWHEEL_NEXT && last_down);
    pad(3, 1500); assert(edges == 1); pad(12, 1600);
    assert(edges == 2 && !last_down && total == 0);
    reset(); pad(0, 0); angle(20, 20); assert(total == 0 && edges == 0);
    angle(30, 40); assert(total == 2 && edges == 0);
    pad(12, 80); assert(edges == 0);
    reset(); pad(11, 0); assert(edges == 1 && last == CLICKWHEEL_SELECT && last_down);
    uint16_t d[12] = {100};
    input_clickwheel_feed(&w, d, (1u << 11) | 1u, 40);
    assert(total == 0); pad(12, 60); assert(edges == 2 && !last_down);
    reset(); angle(359, 0); assert(w.angle_deg10 >= 3589);
    angle(0, 10); assert(w.angle_deg10 == 0 && total == 0);
    angle(20, 20); angle(30, 30); assert(total > 0);
    pad(12, 40); assert(edges == 0);
    reset(); pad(0, 0); pad(12, 400); assert(edges == 0); /* tap/hold gap */
    reset(); pad(5, 0); pad(12, 350); assert(last == CLICKWHEEL_PLAY_PAUSE && edges == 2);
    reset(); pad(6, 0); pad(12, 350); assert(last == CLICKWHEEL_PLAY_PAUSE && edges == 2);
    reset(); pad(8, 0); pad(12, 350); assert(last == CLICKWHEEL_PREV && edges == 2);
    reset(); pad(0, UINT32_MAX - 100); pad(12, 100); assert(edges == 2);
    reset(); /* centre cancels a candidate, never turns it into a click */
    pad(0, 0); pad(11, 100); pad(12, 200); assert(edges == 2 && last == CLICKWHEEL_SELECT);
    reset(); input_clickwheel_feed(&w, NULL, 1u << 1, 0);
    input_clickwheel_feed(&w, NULL, 1u << 2, 50); assert(total > 0);
    reset(); /* resting jitter cannot accidentally scroll or lose the tap */
    pad(0, 0); angle(2, 20); angle(358, 40); angle(1, 60); pad(12, 100);
    assert(total == 0 && edges == 2 && last == CLICKWHEEL_MENU);
    reset(); /* long stationary non-compass contact never becomes a button */
    pad(1, 0); pad(1, 1000); pad(12, 2000); assert(edges == 0 && total == 0);
    reset(); /* two independent instances + remapped clockwise electrodes */
    input_clickwheel_t second;
    input_clickwheel_config_t cfg;
    input_clickwheel_default_config(&cfg);
    cfg.ring[0] = 1; cfg.ring[1] = 0;
    cfg.function[0] = CLICKWHEEL_NONE; cfg.function[1] = CLICKWHEEL_MENU;
    cfg.tap_ms = 100; cfg.hold_ms = 200; cfg.threshold = 10;
    input_clickwheel_init(&second, &cfg, wheel, button, NULL);
    uint16_t low[12] = {0, 9};
    input_clickwheel_feed(&second, low, 2, 0); assert(second.angle_deg10 == -1);
    low[1] = 100;
    input_clickwheel_feed(&second, low, 2, 10); assert(second.angle_deg10 == 0);
    pad(3, 10); /* unrelated first-instance touch must not disturb second */
    input_clickwheel_feed(&second, low, 2, 210);
    assert(edges == 1 && last == CLICKWHEEL_MENU && last_down);
    input_clickwheel_feed(&second, NULL, 0, 220); assert(edges == 2 && !last_down);
    input_clickwheel_dfrobot_config(&cfg);
    assert(cfg.ring_count == 8 && cfg.centre == 3);
    assert(cfg.ticks_per_rev == 10);
    for (unsigned k = 0; k < cfg.ring_count; ++k) assert(cfg.ring[k] == 11 - k);
    total = edges = 0;
    input_clickwheel_init(&w, &cfg, wheel, button, NULL);
    for (unsigned k = 0; k <= 16; ++k) pad(cfg.ring[k % 8], k * 20);
    pad(12, 400);
    assert(total == 20 && edges == 0);
    total = edges = 0;
    input_clickwheel_init(&w, &cfg, wheel, button, NULL);
    pad(cfg.ring[0], 0);
    pad(12, 15); /* a brief break between pads should keep the gesture */
    pad(cfg.ring[1], 30);
    assert(total == 1 && edges == 0);
    pad(12, 40);
    pad(cfg.ring[2], 60);
    assert(total == 2 && edges == 0);
    pad(12, 70);
    pad(12, 95);
    assert(!w.active && edges == 0);
    const unsigned taps[] = {11, 5, 9, 7, 3, 4, 10, 8, 6};
    const input_clickwheel_button_t expected[] = {CLICKWHEEL_MENU, CLICKWHEEL_PREV,
        CLICKWHEEL_NEXT, CLICKWHEEL_PLAY_PAUSE, CLICKWHEEL_SELECT,
        CLICKWHEEL_NONE, CLICKWHEEL_NONE, CLICKWHEEL_NONE, CLICKWHEEL_NONE};
    for (unsigned k = 0; k < sizeof(taps)/sizeof(taps[0]); ++k) {
        total = edges = 0;
        input_clickwheel_init(&w, &cfg, wheel, button, NULL);
        pad(taps[k], 0); pad(12, 100);
        if (taps[k] != cfg.centre) assert(edges == 0);
        pad(12, 125);
        assert(edges == (expected[k] == CLICKWHEEL_NONE ? 0 : 2));
        if (edges) assert(last == expected[k] && !last_down);
        assert(total == 0);
    }
    cfg.centre = 0xFF;
    input_clickwheel_init(&w, &cfg, wheel, button, NULL);
    edges = 0; pad(3, 0); pad(12, 10); assert(edges == 0);
    puts("clickwheel host tests passed (11-pad + reversed 8-pad)");
    return 0;
}
