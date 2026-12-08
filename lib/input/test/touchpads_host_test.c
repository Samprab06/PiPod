/*
 * Host-side unit test for lib/input/input_touchpads.c (no Pico SDK needed).
 *
 * Build (MSYS2 UCRT64) from the repo root:
 *   C:/msys64/ucrt64/bin/gcc -std=c11 -Wall -Wextra -O2 \
 *       -DINPUT_TOUCHPADS_HOST -I lib/input -I lib/ui -I lib/gfx \
 *       lib/input/test/touchpads_host_test.c lib/input/input_touchpads.c \
 *       -o build_w3/touchpads_host_test.exe
 *   ./build_w3/touchpads_host_test.exe
 *
 * The test drives the driver's simulated pin levels and clock (see the
 * INPUT_TOUCHPADS_HOST hooks) and checks the wheel ticks / button edges it
 * would post. Exit code is 0 when every check passes.
 */

#include <stdio.h>
#include <string.h>

#include "input_touchpads.h"
#include "ui.h"

static int g_ticks;
static int g_wheel_posts;
static int g_failures;

static int g_btn_down[UI_BTN_COUNT];
static int g_btn_up[UI_BTN_COUNT];
static int g_btn_total;

static int g_cb_events;
static int g_cb_slides;
static int g_cb_last_ticks;
static int g_cb_user_ok;

static bool g_active_high = true;

bool ui_post_wheel(int16_t ticks) {
    g_ticks += ticks;
    g_wheel_posts++;
    return true;
}

bool ui_post_button(ui_button_t button, bool down) {
    if ((unsigned)button < (unsigned)UI_BTN_COUNT) {
        if (down) {
            g_btn_down[button]++;
        } else {
            g_btn_up[button]++;
        }
    }
    g_btn_total++;
    return true;
}

static void expect_eq(const char *what, long want, long got) {
    if (want == got) {
        printf("PASS  %-50s %ld\n", what, got);
    } else {
        printf("FAIL  %-50s want %ld got %ld\n", what, want, got);
        g_failures++;
    }
}

static void reset_stats(void) {
    g_ticks = 0;
    g_wheel_posts = 0;
    g_btn_total = 0;
    memset(g_btn_down, 0, sizeof(g_btn_down));
    memset(g_btn_up, 0, sizeof(g_btn_up));
    g_cb_events = 0;
    g_cb_slides = 0;
    g_cb_last_ticks = 0;
    g_cb_user_ok = 0;
}

static void feed_ms(unsigned ms) {
    for (unsigned i = 0; i < ms; i++) {
        input_touchpads_host_advance_us(1000);
        input_touchpads_poll();
    }
}

/* All raw outputs at the inactive level, then init at the current clock. */
static void begin(input_touchpads_config_t *cfg) {
    g_active_high = cfg->active_high;
    for (unsigned i = 0; i < (unsigned)INPUT_TOUCHPAD_COUNT; i++) {
        input_touchpads_host_set_raw((input_touchpad_id_t)i, !cfg->active_high);
    }
    reset_stats();
    input_touchpads_init(cfg);
    feed_ms(2);
}

static void press(input_touchpad_id_t pad) {
    input_touchpads_host_set_raw(pad, g_active_high);
}

static void release(input_touchpad_id_t pad) {
    input_touchpads_host_set_raw(pad, !g_active_high);
}

static void on_event(const input_touchpad_event_t *ev, void *user) {
    g_cb_events++;
    if (ev->type == INPUT_TOUCHPAD_EV_SLIDE) {
        g_cb_slides++;
        g_cb_last_ticks = ev->ticks;
    }
    if (user == (void *)&g_active_high) {
        g_cb_user_ok++;
    }
}

static void test_default_config(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    expect_eq("default LEFT pin", 2, cfg.slider_left_gpio);
    expect_eq("default MIDDLE pin", 3, cfg.slider_middle_gpio);
    expect_eq("default RIGHT pin", 4, cfg.slider_right_gpio);
    expect_eq("default SELECT pin", 5, cfg.button_select_gpio);
    expect_eq("default MENU pin", 6, cfg.button_menu_gpio);
    expect_eq("default PLAY/PAUSE pin", 7, cfg.button_play_pause_gpio);
    expect_eq("default active high", 1, cfg.active_high);
    expect_eq("default internal pulls", 1, cfg.internal_pulls);
    expect_eq("default debounce ms", 20, cfg.debounce_ms);
    expect_eq("default slide window ms", 400, cfg.slide_window_ms);
    expect_eq("default hold ms", 500, cfg.hold_before_repeat_ms);
    expect_eq("default repeat ms", 150, cfg.repeat_rate_ms);
    expect_eq("default ticks per step", 1, cfg.ticks_per_step);
    expect_eq("default callback is NULL", 1, cfg.event_cb == NULL);
}

static void test_button_click(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    begin(&cfg);

    press(INPUT_TOUCHPAD_SELECT);
    feed_ms(60);
    expect_eq("select click: one down", 1, g_btn_down[UI_BTN_SELECT]);
    expect_eq("select click: no up yet", 0, g_btn_up[UI_BTN_SELECT]);
    expect_eq("select click: no wheel tick", 0, g_ticks);

    release(INPUT_TOUCHPAD_SELECT);
    feed_ms(60);
    expect_eq("select click: one up", 1, g_btn_up[UI_BTN_SELECT]);
    expect_eq("select click: still one down", 1, g_btn_down[UI_BTN_SELECT]);
    expect_eq("select click: two button posts", 2, g_btn_total);

    press(INPUT_TOUCHPAD_MENU);
    feed_ms(60);
    release(INPUT_TOUCHPAD_MENU);
    feed_ms(60);
    expect_eq("menu click: one down", 1, g_btn_down[UI_BTN_MENU]);
    expect_eq("menu click: one up", 1, g_btn_up[UI_BTN_MENU]);

    /* Long press: same rules as input_buttons - one down edge, one up edge,
     * the UI turns the hold length into a long-press action. */
    press(INPUT_TOUCHPAD_PLAY_PAUSE);
    feed_ms(1000);
    expect_eq("play long press: one down", 1, g_btn_down[UI_BTN_PLAY_PAUSE]);
    expect_eq("play long press: no up while held", 0,
              g_btn_up[UI_BTN_PLAY_PAUSE]);
    expect_eq("play long press: no extra posts", 1, g_btn_total - 4);

    release(INPUT_TOUCHPAD_PLAY_PAUSE);
    feed_ms(60);
    expect_eq("play long press: one up after release", 1,
              g_btn_up[UI_BTN_PLAY_PAUSE]);
    expect_eq("button pads never post wheel ticks", 0, g_wheel_posts);
}

static void test_debounce(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    begin(&cfg);

    /* A 10 ms glitch is shorter than the 20 ms debounce. */
    press(INPUT_TOUCHPAD_SELECT);
    feed_ms(10);
    release(INPUT_TOUCHPAD_SELECT);
    feed_ms(50);
    expect_eq("debounce: 10ms pulse ignored", 0, g_btn_total);

    /* Repeated short pulses never accumulate to a press. */
    for (int i = 0; i < 5; i++) {
        press(INPUT_TOUCHPAD_SELECT);
        feed_ms(10);
        release(INPUT_TOUCHPAD_SELECT);
        feed_ms(10);
    }
    expect_eq("debounce: five 10ms pulses ignored", 0, g_btn_total);

    press(INPUT_TOUCHPAD_SELECT);
    feed_ms(30);
    expect_eq("debounce: stable press accepted", 1, g_btn_down[UI_BTN_SELECT]);

    release(INPUT_TOUCHPAD_SELECT);
    feed_ms(30);
    expect_eq("debounce: stable release accepted", 1, g_btn_up[UI_BTN_SELECT]);

    /* The slider debounces with the same window. */
    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(10);
    release(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    expect_eq("debounce: slider glitch posts nothing", 0, g_wheel_posts);

    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(30);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(30);
    expect_eq("debounce: stable slider slide works", 1, g_ticks);
}

static void test_slide_clockwise(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    begin(&cfg);

    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(50);
    expect_eq("CW: first pad posts nothing", 0, g_ticks);

    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(50);
    expect_eq("CW: LEFT->MIDDLE -> +1", 1, g_ticks);

    press(INPUT_TOUCHPAD_RIGHT);
    feed_ms(50);
    expect_eq("CW: MIDDLE->RIGHT -> +2", 2, g_ticks);
    expect_eq("CW: one wheel post per step", 2, g_wheel_posts);
    expect_eq("CW: no button posts", 0, g_btn_total);
}

static void test_slide_counter_clockwise(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    begin(&cfg);

    press(INPUT_TOUCHPAD_RIGHT);
    feed_ms(50);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(50);
    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(50);
    expect_eq("CCW: RIGHT->MIDDLE->LEFT -> -2", -2, g_ticks);
    expect_eq("CCW: two wheel posts", 2, g_wheel_posts);
}

static void test_single_pad(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    begin(&cfg);

    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(300);
    release(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(100);
    expect_eq("single tap: no slide", 0, g_ticks);
    expect_eq("single tap: no wheel post", 0, g_wheel_posts);

    /* Holding one pad with no preceding slide must not auto-repeat either. */
    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(1200);
    release(INPUT_TOUCHPAD_LEFT);
    feed_ms(60);
    expect_eq("single hold: no repeat without a slide", 0, g_ticks);
}

static void test_slow_transition(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    begin(&cfg);

    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(100);
    feed_ms(500); /* still on LEFT, now outside the 400 ms window */
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(50);
    expect_eq("slow LEFT->MIDDLE is ignored", 0, g_ticks);
}

static void test_skip(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);

    /* MIDDLE really fired just before LEFT->RIGHT: two steps. */
    begin(&cfg);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(40);
    release(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(40);
    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    press(INPUT_TOUCHPAD_RIGHT);
    feed_ms(40);
    expect_eq("skip with MIDDLE fired -> +2", 2, g_ticks);
    expect_eq("skip with MIDDLE: one post of two ticks", 1, g_wheel_posts);

    /* No MIDDLE at all: ignore the jump. */
    begin(&cfg);
    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    press(INPUT_TOUCHPAD_RIGHT);
    feed_ms(40);
    expect_eq("skip without MIDDLE -> ignored", 0, g_ticks);

    /* MIDDLE fired, but too long ago: ignore the jump. */
    begin(&cfg);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(40);
    release(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(500);
    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    press(INPUT_TOUCHPAD_RIGHT);
    feed_ms(40);
    expect_eq("skip with stale MIDDLE -> ignored", 0, g_ticks);
}

static void test_ticks_per_step(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    cfg.ticks_per_step = 3;
    begin(&cfg);

    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(40);
    expect_eq("ticks_per_step=3 -> +3", 3, g_ticks);
    expect_eq("ticks_per_step stays one wheel post", 1, g_wheel_posts);
}

static void test_repeat_clockwise(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    begin(&cfg);

    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(40);
    press(INPUT_TOUCHPAD_RIGHT);
    feed_ms(40);
    expect_eq("repeat: slide makes +2", 2, g_ticks);

    /* RIGHT was accepted 100 ms after the left press started and its own
     * step happened there; the repeat delay is 500 ms from that step. */
    feed_ms(400);
    expect_eq("repeat: nothing before 500 ms hold", 2, g_ticks);
    feed_ms(80);
    expect_eq("repeat: first repeat after hold", 3, g_ticks);
    feed_ms(150);
    expect_eq("repeat: second repeat after 150 ms", 4, g_ticks);
    feed_ms(150);
    expect_eq("repeat: third repeat after 150 ms", 5, g_ticks);
    expect_eq("repeat: same direction (positive)", 5, g_ticks);

    release(INPUT_TOUCHPAD_RIGHT);
    feed_ms(1000);
    expect_eq("repeat: stops when the end pad is released", 5, g_ticks);
}

static void test_repeat_counter_clockwise(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    begin(&cfg);

    press(INPUT_TOUCHPAD_RIGHT);
    feed_ms(40);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(40);
    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    expect_eq("repeat CCW: slide makes -2", -2, g_ticks);

    feed_ms(500);
    expect_eq("repeat CCW: first repeat is -3", -3, g_ticks);
    feed_ms(150);
    expect_eq("repeat CCW: second repeat is -4", -4, g_ticks);
}

static void test_active_low(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    cfg.active_high = false;
    cfg.internal_pulls = false;
    begin(&cfg);

    press(INPUT_TOUCHPAD_SELECT);
    feed_ms(40);
    expect_eq("active low: select down", 1, g_btn_down[UI_BTN_SELECT]);
    release(INPUT_TOUCHPAD_SELECT);
    feed_ms(40);
    expect_eq("active low: select up", 1, g_btn_up[UI_BTN_SELECT]);

    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(40);
    expect_eq("active low: slide LEFT->MIDDLE -> +1", 1, g_ticks);

    press(INPUT_TOUCHPAD_RIGHT);
    feed_ms(40);
    expect_eq("active low: slide MIDDLE->RIGHT -> +2", 2, g_ticks);
}

static void test_callback_and_debug(void) {
    input_touchpads_config_t cfg;

    input_touchpads_default_config(&cfg);
    cfg.event_cb = on_event;
    cfg.event_user = &g_active_high;
    begin(&cfg);

    press(INPUT_TOUCHPAD_LEFT);
    feed_ms(40);
    press(INPUT_TOUCHPAD_MIDDLE);
    feed_ms(40);

    expect_eq("callback: two pad-downs plus one slide", 3, g_cb_events);
    expect_eq("callback: one slide event", 1, g_cb_slides);
    expect_eq("callback: slide ticks", 1, g_cb_last_ticks);
    expect_eq("callback: user pointer passed", 3, g_cb_user_ok);

    printf("\n--- input_touchpads_debug_print() sample ---\n");
    input_touchpads_debug_print();
    printf("-------------------------------------------\n\n");
}

static void test_unused_pads(void) {
    for (unsigned low = 0; low < 2; ++low) {
        input_touchpads_config_t cfg;
        input_touchpads_default_config(&cfg);
        cfg.active_high = !low;
        cfg.slider_left_gpio = INPUT_TOUCHPADS_GPIO_UNUSED;
        cfg.slider_middle_gpio = INPUT_TOUCHPADS_GPIO_UNUSED;
        cfg.slider_right_gpio = INPUT_TOUCHPADS_GPIO_UNUSED;
        cfg.button_menu_gpio = INPUT_TOUCHPADS_GPIO_UNUSED;
        cfg.button_play_pause_gpio = INPUT_TOUCHPADS_GPIO_UNUSED;
        cfg.event_cb = on_event;
        begin(&cfg);
        for (unsigned i = 0; i < INPUT_TOUCHPAD_COUNT; ++i)
            press((input_touchpad_id_t)i);
        feed_ms(1000);
        expect_eq("unused pads: only SELECT button down", 1, g_btn_total);
        expect_eq("unused pads: no slider posts", 0, g_wheel_posts);
        expect_eq("unused pads: only SELECT pad/button callbacks", 2, g_cb_events);
        for (unsigned i = 0; i < INPUT_TOUCHPAD_COUNT; ++i)
            release((input_touchpad_id_t)i);
        feed_ms(60);
        expect_eq("unused pads: only SELECT button up", 2, g_btn_total);
    }
}

int main(void) {
    test_unused_pads();
    test_default_config();
    test_button_click();
    test_debounce();
    test_slide_clockwise();
    test_slide_counter_clockwise();
    test_single_pad();
    test_slow_transition();
    test_skip();
    test_ticks_per_step();
    test_repeat_clockwise();
    test_repeat_counter_clockwise();
    test_active_low();
    test_callback_and_debug();

    if (g_failures == 0) {
        printf("ALL TOUCHPAD TESTS PASSED\n");
        return 0;
    }
    printf("%d CHECK(S) FAILED\n", g_failures);
    return 1;
}
