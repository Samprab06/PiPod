/**
 * @file ui_core.c
 * @brief UI lifecycle, frame loop, input derivation, screen stack, perf.
 *
 * ui_task() is one frame: apply the cross-core snapshot, drain and derive input
 * (click / long-press / hold-repeat), step time-based animations, then render
 * only the dirty rectangles through gfx_render(). The scene callback paints the
 * status bar and the current screen; during a push/pop it paints both screens
 * with a horizontal offset so the renderer's strip clip does the rest.
 *
 * The navigation stack is at most 8 levels deep and each level keeps its own
 * selection and scroll state, so popping back restores the previous view.
 */

#include "ui_internal.h"

#include <string.h>

#include "gfx_render.h"
#include "display.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include "ui_anim.h"
#include "ui_assets_sel.h"
#include "ui_widgets.h"

#define UI_FPS_DEFAULT 30u
#define UI_LONG_PRESS_DEFAULT_MS 600u
#define UI_TRANSITION_S 0.220f

/* ------------------------------------------------------------------------- */
/* State                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    bool down;        /**< Button is currently held. */
    bool long_fired;  /**< Long press already emitted for this hold. */
    uint32_t down_us; /**< Time of the press. */
    uint32_t repeat_us;/**< Next hold-repeat deadline (NEXT/PREV). */
    int32_t seek_base;/**< Position the hold-repeat seeks from. */
} ui_btn_state_t;

static struct {
    const ui_library_t *lib;
    uint8_t fps;
    uint16_t long_press_ms;
    bool ready;
#if UI_ENABLE_DOOM
    bool doom_available;
#endif
} s_cfg;

#if UI_ENABLE_DOOM
bool ui_doom_available(void) { return s_cfg.doom_available; }
#endif

static ui_screen_t s_stack[UI_MAX_DEPTH];
static uint8_t s_depth;

static struct {
    bool active;
    uint8_t dir; /**< 1 = push, 0 = pop. */
    float t;     /**< 0..1 progress. */
    ui_screen_t from;
} s_tr;

static ui_btn_state_t s_btn[UI_BTN_COUNT];

static ui_np_t s_np;
static ui_np_t s_prev;

static uint32_t s_last_frame_us;
static bool s_last_frame_valid;
static float s_dt;

static uint32_t s_last_tick_us;
static bool s_tick_valid;

static struct {
    uint32_t frames;
    uint32_t idle;
    uint64_t busy_us;
    uint64_t render_busy_us;
    uint64_t wall_us;
    uint64_t pixels;
    uint64_t dma_us;
    uint32_t max_frame_us;
} s_perf;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static gfx_rect_t content_rect(void) {
    gfx_rect_t r = {0, UI_CONTENT_Y, UI_SCREEN_W, UI_CONTENT_H};
    return r;
}

const ui_library_t *ui_library(void) {
    return s_cfg.lib;
}

uint16_t ui_long_press_ms(void) {
    return s_cfg.long_press_ms;
}

void ui_invalidate(gfx_rect_t r) {
    gfx_invalidate(r);
}

void ui_invalidate_exact(gfx_rect_t r) {
    gfx_invalidate_exact(r);
}

static void invalidate_content_view(void);

static void transition_finish(void) {
    if (!s_tr.active) {
        return;
    }
    s_tr.active = false;
    s_tr.t = 1.0f;
    ui_invalidate(content_rect());
}

/* ------------------------------------------------------------------------- */
/* Cross-core snapshot                                                       */
/* ------------------------------------------------------------------------- */

static void apply_snapshot(void) {
    ui_shared_snapshot(&s_np);
    if (s_np.seq == s_prev.seq && s_np.track_seq == s_prev.track_seq) {
        return;
    }

    /* Track changes on Now Playing are invalidated piecewise by
     * ui_nowplaying_step() (title, art, reflection, progress), which keeps the
     * art rectangle separate so it can be sent from flash. Every other screen
     * only needs the content repainted. */
    const bool np_top = (s_depth > 0u) && (s_stack[s_depth - 1u].kind == UI_SCR_NOW_PLAYING);
    const bool track_changed = (s_np.track_seq != s_prev.track_seq);
    if (track_changed) {
        ui_nowplaying_reset();
    }
    if ((track_changed && !np_top) || s_np.has_track != s_prev.has_track ||
        (np_top && (s_np.notice != s_prev.notice || (!s_np.has_track && track_changed)))) {
        invalidate_content_view();
    }
    if (np_top && s_np.has_track &&
        (track_changed || strcmp(s_np.lyric, s_prev.lyric) != 0)) {
        ui_nowplaying_invalidate_lyric();
    }
    if (s_np.play != s_prev.play) {
        ui_invalidate(ui_rect_play_glyph());
    }
    if (s_np.battery != s_prev.battery || s_np.charging != s_prev.charging) {
        ui_invalidate(ui_rect_battery());
    }
    if (s_np.shuffle != s_prev.shuffle || s_np.repeat != s_prev.repeat) {
        ui_invalidate(ui_rect_mode_icons());
    }
    s_prev = s_np;
}

/* ------------------------------------------------------------------------- */
/* Input                                                                     */
/* ------------------------------------------------------------------------- */

static void on_click(ui_button_t button, uint32_t now);
static void on_long(ui_button_t button, uint32_t now);

static void seek_step(ui_button_t button) {
    ui_btn_state_t *st = &s_btn[button];
    const int32_t delta = (button == UI_BTN_NEXT) ? 3000 : -3000;
    int32_t next = st->seek_base + delta;
    if (next < 0) {
        next = 0;
    }
    if (s_np.track.duration_ms > 0u && (uint32_t)next > s_np.track.duration_ms) {
        next = (int32_t)s_np.track.duration_ms;
    }
    st->seek_base = next;
    ui_shared_post_simple(UI_CMD_SEEK, next);
}

static void on_down(ui_button_t button, uint32_t now) {
    if (button >= UI_BTN_COUNT) {
        return;
    }
    ui_btn_state_t *st = &s_btn[button];
    st->down = true;
    st->long_fired = false;
    st->down_us = now;
}

static void on_up(ui_button_t button, uint32_t now) {
    if (button >= UI_BTN_COUNT) {
        return;
    }
    ui_btn_state_t *st = &s_btn[button];
    if (!st->down) {
        return;
    }
    st->down = false;
    const uint32_t held = now - st->down_us;
    if (!st->long_fired) {
        if (held >= (uint32_t)ui_long_press_ms() * 1000u) {
            on_long(button, now);
        } else {
            on_click(button, now);
        }
    }
    st->long_fired = false;
}

#if UI_ENABLE_GAMES
static bool brickbreaker_action_button(ui_button_t button) {
    return button == UI_BTN_SELECT || button == UI_BTN_PLAY_PAUSE ||
           button == UI_BTN_WHEEL_CENTRE || button == UI_BTN_WHEEL_BOTTOM;
}
#endif

static void on_long(ui_button_t button, uint32_t now) {
#if UI_ENABLE_GAMES
    if (s_stack[s_depth-1].kind == UI_SCR_BRICKBREAKER) {
        if (button == UI_BTN_NEXT || button == UI_BTN_PREV) {
            ui_brickbreaker_wheel(button == UI_BTN_NEXT ? 2 : -2);
            s_btn[button].repeat_us = now + 200000;
            return;
        }
        if (brickbreaker_action_button(button)) {
            ui_brickbreaker_action(true);
            return;
        }
    }
#endif
    switch (button) {
#if PIPOD_PICO_WHEEL_ONLY || PIPOD_WHEEL_BOTTOM_SELECT
    case UI_BTN_WHEEL_BOTTOM:
        if (s_stack[s_depth-1].kind == UI_SCR_NOW_PLAYING)
            ui_shared_post_simple(UI_CMD_TOGGLE_PAUSE, 0);
        break;
#endif
    case UI_BTN_MENU:
        ui_nav_home();
        break;
    case UI_BTN_NEXT:
    case UI_BTN_PREV: {
        ui_btn_state_t *st = &s_btn[button];
        st->seek_base = (int32_t)s_np.position_ms;
        st->repeat_us = now + 200000u;
        seek_step(button);
        break;
    }
    default:
        break;
    }
}

static void on_click(ui_button_t button, uint32_t now) {
    ui_screen_t *top = &s_stack[s_depth - 1u];
#if UI_ENABLE_GAMES
    if (top->kind == UI_SCR_BRICKBREAKER) {
        if (button == UI_BTN_MENU) ui_nav_back();
        else if (button == UI_BTN_NEXT) ui_brickbreaker_wheel(2);
        else if (button == UI_BTN_PREV) ui_brickbreaker_wheel(-2);
        else if (brickbreaker_action_button(button)) ui_brickbreaker_action(false);
        return;
    }
#endif
    const bool now_playing = top->kind == UI_SCR_NOW_PLAYING;
    if (button == UI_BTN_WHEEL_CENTRE) {
        button = now_playing ? UI_BTN_PLAY_PAUSE : UI_BTN_SELECT;
    } else if (button == UI_BTN_WHEEL_BOTTOM) {
#if PIPOD_PICO_WHEEL_ONLY || PIPOD_WHEEL_BOTTOM_SELECT
        button = UI_BTN_SELECT;
#else
        button = now_playing ? UI_BTN_SELECT : UI_BTN_PLAY_PAUSE;
#endif
    }
    if (s_tr.active && (button == UI_BTN_SELECT || button == UI_BTN_MENU)) {
        return;
    }
    switch (button) {
    case UI_BTN_SELECT:
        if (now_playing) {
            ui_nowplaying_click(&s_np, now);
        } else {
            ui_menu_activate(&s_np, top);
        }
        break;
    case UI_BTN_MENU:
        ui_nav_back();
        break;
    case UI_BTN_PLAY_PAUSE:
        ui_shared_post_simple(UI_CMD_TOGGLE_PAUSE, 0);
        break;
    case UI_BTN_NEXT:
        ui_shared_post_simple(UI_CMD_NEXT, 0);
        break;
    case UI_BTN_PREV:
        ui_shared_post_simple(UI_CMD_PREV, 0);
        break;
    default:
        break;
    }
}

static void process_holds(uint32_t now) {
    const uint32_t hold_us = (uint32_t)ui_long_press_ms() * 1000u;
    for (int b = 0; b < UI_BTN_COUNT; b++) {
        ui_btn_state_t *st = &s_btn[b];
        if (!st->down) {
            continue;
        }
        if (!st->long_fired) {
            if ((uint32_t)(now - st->down_us) >= hold_us) {
                st->long_fired = true;
                on_long((ui_button_t)b, now);
            }
        } else if (b == UI_BTN_NEXT || b == UI_BTN_PREV) {
            if ((int32_t)(now - st->repeat_us) >= 0) {
#if UI_ENABLE_GAMES
                if (s_stack[s_depth-1].kind == UI_SCR_BRICKBREAKER)
                    ui_brickbreaker_wheel(b == UI_BTN_NEXT ? 2 : -2);
                else
#endif
                seek_step((ui_button_t)b);
                st->repeat_us += 200000u;
            }
        }
    }
}

static void on_wheel(int16_t delta, uint32_t captured_us, uint32_t frame_us) {
    if (delta == 0 || s_depth == 0u) {
        return;
    }
    ui_screen_t *top = &s_stack[s_depth - 1u];
    static int16_t last_delta;
    const uint32_t tick_dt = captured_us - s_last_tick_us;
    int step = 1;
    if (s_tick_valid && tick_dt && (delta > 0) == (last_delta > 0)) {
        const uint32_t count = ui_menu_count(&s_np, top);
        if (count >= 50u) {
            if (tick_dt < 20000u) {
                step = 4;
            } else if (tick_dt < 40000u) {
                step = 2;
            }
        }
    }
    last_delta = delta;
    s_last_tick_us = captured_us;
    s_tick_valid = true;

    switch (top->kind) {
    case UI_SCR_NOW_PLAYING:
        ui_nowplaying_wheel(&s_np, delta, captured_us, frame_us);
        break;
    case UI_SCR_MAIN:
    case UI_SCR_MUSIC:
#if UI_ENABLE_GAMES
    case UI_SCR_GAMES:
#endif
    case UI_SCR_LIST:
        ui_menu_wheel(&s_np, top, (int)delta, step);
        break;
#if UI_ENABLE_GAMES
    case UI_SCR_BRICKBREAKER:
        ui_brickbreaker_wheel(delta);
        break;
#endif
    default:
        break;
    }
}

static void drain_input(uint32_t now) {
    ui_input_event_t ev;
    while (ui_shared_pop_input(&ev)) {
        switch (ev.type) {
        case UI_INPUT_WHEEL:
            on_wheel(ev.delta, ev.wheel_us, now);
            break;
        case UI_INPUT_BUTTON_DOWN:
            on_down((ui_button_t)ev.button, now);
            break;
        case UI_INPUT_BUTTON_UP:
            on_up((ui_button_t)ev.button, now);
            break;
        case UI_EV_NAV_HOME:
            ui_nav_home();
            break;
        case UI_EV_NAV_BACK:
            ui_nav_back();
            break;
        case UI_EV_NAV_NOW_PLAYING:
            ui_nav_push_now_playing();
            break;
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Navigation                                                                */
/* ------------------------------------------------------------------------- */

ui_screen_t *ui_nav_push(ui_screen_kind_t kind) {
    if (s_depth >= UI_MAX_DEPTH) {
        return NULL;
    }
    transition_finish();
    s_tr.from = s_stack[s_depth - 1u];
    s_tr.dir = 1;
    s_tr.t = 0.0f;
    s_tr.active = true;

    ui_screen_t *s = &s_stack[s_depth++];
    memset(s, 0, sizeof *s);
    s->kind = (uint8_t)kind;
    s->parent_id = UI_ID_ALL;
    ui_menu_screen_reset(s);

    ui_invalidate(content_rect());
    gfx_invalidate_exact(ui_rect_title());
    return s;
}

void ui_nav_push_list(ui_list_kind_t list, uint32_t parent_id) {
    ui_screen_t *s = ui_nav_push(UI_SCR_LIST);
    if (s != NULL) {
        ui_menu_screen_init(s, UI_SCR_LIST, list, parent_id);
    }
}

void ui_nav_push_now_playing(void) {
    if (s_depth > 0u && s_stack[s_depth - 1u].kind == UI_SCR_NOW_PLAYING) {
        return;
    }
    ui_screen_t *s = ui_nav_push(UI_SCR_NOW_PLAYING);
    if (s != NULL) {
        ui_nowplaying_reset();
    }
}

void ui_nav_back(void) {
    if (s_depth <= 1u) {
        return;
    }
    transition_finish();
    s_tr.from = s_stack[s_depth - 1u];
    s_tr.dir = 0;
    s_tr.t = 0.0f;
    s_tr.active = true;
    s_depth--;

    ui_invalidate(content_rect());
    gfx_invalidate_exact(ui_rect_title());
}

void ui_nav_home(void) {
    if (s_depth <= 1u) {
        return;
    }
    transition_finish();
    s_tr.from = s_stack[s_depth - 1u];
    s_tr.dir = 0;
    s_tr.t = 0.0f;
    s_tr.active = true;
    s_depth = 1;

    ui_invalidate(content_rect());
    gfx_invalidate_exact(ui_rect_title());
}

/* ------------------------------------------------------------------------- */
/* Animation and rendering                                                   */
/* ------------------------------------------------------------------------- */

static void step_animations(uint32_t now) {
    ui_screen_t *top = &s_stack[s_depth - 1u];
    switch (top->kind) {
    case UI_SCR_NOW_PLAYING:
        ui_nowplaying_step(&s_np, top, s_dt, now);
        break;
#if UI_ENABLE_GAMES
    case UI_SCR_BRICKBREAKER:
        ui_brickbreaker_step(s_dt);
        break;
#endif
    default:
        ui_menu_step(&s_np, top, s_dt);
        break;
    }

    if (s_tr.active) {
        const bool before = s_tr.t < 0.5f;
        s_tr.t += s_dt / UI_TRANSITION_S;
        if (s_tr.t >= 1.0f) {
            s_tr.t = 1.0f;
            s_tr.active = false;
        }
        if ((s_tr.t < 0.5f) != before) {
            gfx_invalidate_exact(ui_rect_title());
        }
        if (s_tr.active) {
            ui_invalidate(content_rect());
        } else {
            /* The slide ended exactly at x offset 0: repaint the settled screen
             * with its direct layers instead of one big strip rectangle. */
            invalidate_content_view();
        }
    }
}

static void screen_draw(gfx_canvas_t *c, const ui_screen_t *s, int x_off) {
    switch (s->kind) {
    case UI_SCR_NOW_PLAYING:
        ui_nowplaying_draw(c, &s_np, s, x_off);
        break;
#if UI_ENABLE_GAMES
    case UI_SCR_BRICKBREAKER:
        ui_brickbreaker_draw(c, x_off);
        break;
#endif
    default:
        ui_menu_draw(c, &s_np, s, x_off);
        break;
    }
}

static void draw_content(gfx_canvas_t *c) {
    const ui_screen_t *top = &s_stack[s_depth - 1u];
    if (!s_tr.active) {
        screen_draw(c, top, 0);
        return;
    }
    const int span = UI_SCREEN_W;
    const int off = (int)(ui_ease_out_cubic(s_tr.t) * (float)span + 0.5f);
    int off_from;
    int off_to;
    if (s_tr.dir != 0u) {
        off_from = -off;
        off_to = span - off;
    } else {
        off_from = off;
        off_to = -span + off;
    }
    screen_draw(c, &s_tr.from, off_from);
    screen_draw(c, top, off_to);
}

static const char *current_title(void) {
    if (s_tr.active && s_tr.t < 0.5f) {
        return ui_screen_title(&s_np, &s_tr.from);
    }
    return ui_screen_title(&s_np, &s_stack[s_depth - 1u]);
}

static void build_status(ui_status_t *st) {
    memset(st, 0, sizeof *st);
    st->title = current_title();
    st->play = s_np.play;
    st->has_track = s_np.has_track;
    st->battery = s_np.battery;
    st->charging = s_np.charging;
    st->shuffle = s_np.shuffle;
    st->repeat = s_np.repeat;
}

/**
 * @brief Scene callback handed to gfx_render(): paints one strip band.
 * @param c Band canvas (area == clip == the band being rendered).
 * @param user Unused.
 */
static void scene_draw(gfx_canvas_t *c, void *user) {
    (void)user;
    const gfx_rect_t saved = c->clip;

    /* Decide what to draw from the band alone. Testing ui_visible() after the
     * clip has been narrowed to the status bar would hide the content whenever
     * a 16-row band straddles y = 22 (status overlap only, content starts at
     * the band edge): the top rows of a menu would keep stale pixels, e.g. the
     * first row at boot or the first frame after a push. */
    const gfx_rect_t band = ui_band(c);
    const gfx_rect_t status = gfx_rect_intersect(band, ui_rect_status());
    const gfx_rect_t content = gfx_rect_intersect(band, content_rect());

    if (!gfx_rect_empty(status)) {
        ui_status_t st;
        build_status(&st);
        gfx_set_clip(c, gfx_rect_intersect(saved, ui_rect_status()));
        ui_draw_status_bar(c, &st);
    }

    if (!gfx_rect_empty(content)) {
        gfx_set_clip(c, gfx_rect_intersect(saved, content_rect()));
        draw_content(c);
    }

    gfx_set_clip(c, saved);
}

/* ------------------------------------------------------------------------- */
/* Direct layers (flash -> panel DMA)                                        */
/* ------------------------------------------------------------------------- */

/* Invalidate the content area of the settled top screen. Static menu rows and
 * the album art are invalidated exactly so gfx_render() can send them from
 * flash; everything that animates keeps the plain content rectangle. */
static void invalidate_content_view(void) {
    const ui_screen_t *top = &s_stack[s_depth - 1u];
    switch (top->kind) {
    case UI_SCR_NOW_PLAYING:
        ui_nowplaying_invalidate_view(&s_np, top);
        break;
#if UI_ENABLE_GAMES
    case UI_SCR_BRICKBREAKER:
        ui_invalidate(content_rect());
        break;
#endif
    default:
        ui_menu_invalidate_view(&s_np, top);
        break;
    }
}

void ui_invalidate_view_all(void) {
    ui_invalidate_status();
    if (s_tr.active) {
        /* Both screens are on screen, offset horizontally: no direct layers. */
        ui_invalidate(content_rect());
        return;
    }
    invalidate_content_view();
}

void ui_build_direct_layers(void) {
    gfx_direct_begin_frame();
    if (!s_cfg.ready) {
        return;
    }

    const gfx_image_t *img = ui_asset_status_title(current_title());
    if (img != NULL) {
        gfx_rect_t r = {UI_ASSET_TITLE_X, UI_ASSET_TITLE_Y, (int16_t)img->width,
                        (int16_t)img->height};
        (void)gfx_direct_add(r, img->pixels, img->width);
    }

    /* Content: nothing may move, or the layer would not match the scene drawn
     * at a horizontal offset. */
    if (s_tr.active) {
        return;
    }
    const ui_screen_t *top = &s_stack[s_depth - 1u];
    switch (top->kind) {
    case UI_SCR_NOW_PLAYING:
        ui_nowplaying_direct_layers(&s_np, top);
        break;
    default:
        ui_menu_direct_layers(&s_np, top);
        break;
    }
}

void ui_render_now(void) {
    if (!s_cfg.ready) {
        return;
    }
    ui_build_direct_layers();
    gfx_render(scene_draw, NULL);
    display_wait_idle();
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

bool ui_post_input(const ui_input_event_t *ev) {
    if (ev == NULL || ev->type > (uint8_t)UI_INPUT_BUTTON_UP) {
        return false;
    }
    ui_input_event_t captured = {
        .type = ev->type, .button = ev->button, .delta = ev->delta,
        .wheel_us = ev->type == UI_INPUT_WHEEL ? time_us_32() : 0,
    };
    return ui_shared_post_event(&captured);
}

bool ui_post_wheel(int16_t ticks) {
    ui_input_event_t ev = {0};
    ev.type = (uint8_t)UI_INPUT_WHEEL;
    ev.button = 0;
    ev.delta = ticks;
    return ui_post_input(&ev);
}

bool ui_post_button(ui_button_t button, bool down) {
    if (button >= UI_BTN_COUNT) {
        return false;
    }
    ui_input_event_t ev = {0};
    ev.type = (uint8_t)(down ? UI_INPUT_BUTTON_DOWN : UI_INPUT_BUTTON_UP);
    ev.button = (uint8_t)button;
    ev.delta = 0;
    return ui_post_input(&ev);
}

static void post_nav(uint8_t type) {
    ui_input_event_t ev = {0};
    ev.type = type;
    ev.button = 0;
    ev.delta = 0;
    (void)ui_shared_post_event(&ev);
}

void ui_go_home(void) {
    post_nav((uint8_t)UI_EV_NAV_HOME);
}

void ui_go_back(void) {
    post_nav((uint8_t)UI_EV_NAV_BACK);
}

void ui_show_now_playing(void) {
    post_nav((uint8_t)UI_EV_NAV_NOW_PLAYING);
}

void ui_init(const ui_config_t *cfg) {
    memset(&s_cfg, 0, sizeof s_cfg);
    s_cfg.fps = UI_FPS_DEFAULT;
    s_cfg.long_press_ms = UI_LONG_PRESS_DEFAULT_MS;
    uint8_t volume = 50u;
    if (cfg != NULL) {
        s_cfg.lib = cfg->library;
#if UI_ENABLE_DOOM
        s_cfg.doom_available = cfg->doom_available;
#endif
        if (cfg->target_fps != 0u) {
            s_cfg.fps = cfg->target_fps;
        }
        if (cfg->long_press_ms != 0u) {
            s_cfg.long_press_ms = cfg->long_press_ms;
        }
        volume = cfg->initial_volume;
    }
    if (s_cfg.fps < 1u) {
        s_cfg.fps = 1u;
    }
    if (s_cfg.fps > 100u) {
        s_cfg.fps = 100u;
    }
    if (volume > 100u) {
        volume = 100u;
    }

    gfx_render_init();
    ui_shared_init(volume);
    ui_nowplaying_reset();

    memset(s_btn, 0, sizeof s_btn);
    memset(&s_tr, 0, sizeof s_tr);
    memset(s_stack, 0, sizeof s_stack);
    s_depth = 1;
    s_stack[0].kind = (uint8_t)UI_SCR_MAIN;
    s_stack[0].parent_id = UI_ID_ALL;
    ui_menu_screen_reset(&s_stack[0]);

    memset(&s_perf, 0, sizeof s_perf);
    s_last_frame_valid = false;
    s_dt = 0.0f;
    s_tick_valid = false;
    s_last_tick_us = 0;

    s_cfg.ready = true;

    /* Paint the initial screen so the panel is usable before ui_run(). */
    ui_invalidate_view_all();
    ui_task();
}

void ui_task(void) {
    if (!s_cfg.ready) {
        return;
    }
    const uint32_t now = time_us_32();

    if (s_last_frame_valid) {
        const uint32_t wall = now - s_last_frame_us;
        s_perf.wall_us += wall;
        s_dt = (float)wall * 1.0e-6f;
        if (s_dt > 0.1f) {
            s_dt = 0.1f;
        }
    } else {
        s_dt = 0.0f;
    }
    s_last_frame_us = now;
    s_last_frame_valid = true;

    const uint32_t work_start = now;

    apply_snapshot();
    drain_input(now);
    process_holds(now);
    step_animations(now);

    bool rendered = false;
    if (gfx_has_dirty()) {
        display_stats_t disp0;
        display_stats_t disp1;
        gfx_render_stats_t g0;
        gfx_render_stats_t g1;
        display_get_stats(&disp0);
        gfx_render_get_stats(&g0);

        ui_build_direct_layers();
        gfx_render(scene_draw, NULL);
        display_wait_idle();

        display_get_stats(&disp1);
        gfx_render_get_stats(&g1);
        s_perf.frames++;
        s_perf.pixels += (uint64_t)(g1.pixels - g0.pixels);
        s_perf.dma_us += (uint64_t)(disp1.dma_busy_us - disp0.dma_busy_us);
        rendered = true;
    } else {
        s_perf.idle++;
    }

    const uint32_t spent = time_us_32() - work_start;
    s_perf.busy_us += spent;
    if (rendered) {
        s_perf.render_busy_us += spent;
        if (spent > s_perf.max_frame_us) {
            s_perf.max_frame_us = spent;
        }
    }
}

void ui_run(void) {
    if (!s_cfg.ready) {
        for (;;) {
            sleep_ms(1000);
        }
    }
    const uint32_t period_us = 1000000u / (uint32_t)s_cfg.fps;
    for (;;) {
        const absolute_time_t start = get_absolute_time();
        ui_task();
        sleep_until(delayed_by_us(start, period_us));
    }
}

void ui_get_perf(ui_perf_t *out, bool reset) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
    out->frames = s_perf.frames;
    out->idle_frames = s_perf.idle;
    out->avg_frame_us =
        (s_perf.frames > 0u) ? (uint32_t)(s_perf.render_busy_us / (uint64_t)s_perf.frames) : 0u;
    out->max_frame_us = s_perf.max_frame_us;
    out->avg_pixels =
        (s_perf.frames > 0u) ? (uint32_t)(s_perf.pixels / (uint64_t)s_perf.frames) : 0u;
    out->dma_wait_us = (s_perf.dma_us > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)s_perf.dma_us;
    out->cpu_load_pct =
        (s_perf.wall_us > 0u) ? (uint32_t)((s_perf.busy_us * 100ull) / s_perf.wall_us) : 0u;
    if (out->cpu_load_pct > 100u) {
        out->cpu_load_pct = 100u;
    }
    out->elapsed_ms = (uint32_t)(s_perf.wall_us / 1000ull);
    out->dropped_inputs = ui_shared_dropped_inputs();

    if (reset) {
        memset(&s_perf, 0, sizeof s_perf);
        ui_shared_reset_dropped_inputs();
        s_last_frame_valid = false;
        s_dt = 0.0f;
    }
}
