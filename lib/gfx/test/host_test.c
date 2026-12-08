/*
 * Host unit test for lib/gfx.
 *
 * Build (MSYS2 UCRT64 gcc):
 *   gcc -std=c11 -O2 -Wall -Wextra -I lib/gfx -I lib/gfx/test/stub \
 *       lib/gfx/gfx.c lib/gfx/gfx_render.c lib/gfx/test/host_test.c \
 *       -o %TEMP%/gfx_host_test.exe
 *
 * The display driver is replaced by a stub that stores each blit in a
 * GFX_SCREEN_W x GFX_SCREEN_H RGB565 array. A transfer is only completed when
 * the next one starts (or wait_idle() is called), so the renderer's double
 * buffering is exercised for real: reusing the buffer that is still in flight
 * is detected.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "gfx_render.h"
#include "display.h"

/* The host test renders into the same geometry lib/gfx is configured for. */
#define SCR_W GFX_SCREEN_W
#define SCR_H GFX_SCREEN_H
#define POISON 0xDEADu

/* ------------------------------------------------------------------------- */
/* Check helpers                                                             */
/* ------------------------------------------------------------------------- */

static int g_checks;
static int g_failures;

#define CHECK(cond)                                                       \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(cond)) {                                                    \
            g_failures++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                 \
    } while (0)

#define CHECK_EQ(actual, expected)                                                           \
    do {                                                                                     \
        long a_ = (long)(actual);                                                            \
        long e_ = (long)(expected);                                                          \
        g_checks++;                                                                          \
        if (a_ != e_) {                                                                      \
            g_failures++;                                                                    \
            printf("FAIL %s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #actual, a_, \
                   e_);                                                                      \
        }                                                                                    \
    } while (0)

#define CHECK_NEAR(actual, expected, tol)                                                     \
    do {                                                                                      \
        long a_ = (long)(actual);                                                             \
        long e_ = (long)(expected);                                                           \
        g_checks++;                                                                           \
        if (a_ < e_ - (tol) || a_ > e_ + (tol)) {                                             \
            g_failures++;                                                                     \
            printf("FAIL %s:%d: %s == %ld, expected %ld +/- %d\n", __FILE__, __LINE__,        \
                   #actual, a_, e_, (int)(tol));                                              \
        }                                                                                     \
    } while (0)

/* ------------------------------------------------------------------------- */
/* ILI9341 stub                                                              */
/* ------------------------------------------------------------------------- */

static uint16_t g_disp[SCR_W * SCR_H];
static const uint16_t *g_pending;
static int g_pending_x;
static int g_pending_y;
static int g_pending_w;
static int g_pending_h;
static int g_stub_reuse_errors;
static int g_blit_count;

static void stub_complete(void) {
    if (g_pending == NULL) {
        return;
    }
    for (int row = 0; row < g_pending_h; row++) {
        memcpy(&g_disp[(size_t)(g_pending_y + row) * SCR_W + (size_t)g_pending_x],
               g_pending + (size_t)row * (size_t)g_pending_w,
               (size_t)g_pending_w * sizeof(uint16_t));
    }
    g_pending = NULL;
}

void ili9341_blit_async(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px) {
    /* The renderer must never render into (and then blit from) the buffer that
     * is still being transferred. */
    if (g_pending != NULL && px == g_pending) {
        g_stub_reuse_errors++;
    }
    stub_complete(); /* previous transfer finishes as this one starts */
    g_pending = px;
    g_pending_x = (int)x;
    g_pending_y = (int)y;
    g_pending_w = (int)w;
    g_pending_h = (int)h;
    g_blit_count++;
}

bool ili9341_blit_flash_async(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                              const uint16_t *px) {
    /* No XIP stream unit on the host; behave exactly like a strip blit. */
    ili9341_blit_async(x, y, w, h, px);
    return true;
}

void ili9341_wait_idle(void) {
    stub_complete();
}

uint16_t ili9341_width(void) {
    return SCR_W;
}

uint16_t ili9341_height(void) {
    return SCR_H;
}

/* ------------------------------------------------------------------------- */
/* Fixtures                                                                  */
/* ------------------------------------------------------------------------- */

static uint16_t g_scratch[SCR_W * SCR_H];

static gfx_canvas_t scratch_canvas(void) {
    gfx_canvas_t c;
    c.buf = g_scratch;
    c.area.x = 0;
    c.area.y = 0;
    c.area.w = SCR_W;
    c.area.h = SCR_H;
    c.clip = c.area;
    return c;
}

static int spx(int x, int y) {
    return g_scratch[(size_t)y * SCR_W + (size_t)x];
}

static int dpx(int x, int y) {
    return g_disp[(size_t)y * SCR_W + (size_t)x];
}

/*
 * Fake font, codepoints '.' (0x2E) .. 'B' (0x42), 21 entries. Only '.', 'A'
 * and 'B' have bitmaps; the rest are empty glyphs (skipped, no advance).
 *
 *   '.'  1 x 1, advance 2, baseline -1
 *   'A'  3 x 5, advance 4, baseline -5, row0 = F A 0 (nibbles)
 *   'B'  4 x 5, advance 6, baseline -5, row0 = F 0 0 0
 */
static const uint8_t g_font_bitmap[] = {
    0xF0,                                           /* '.' */
    0xFA, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xF0, 0x00, 0x90, 0x00, /* 'A' */
    0xF0, 0x00, 0xF0, 0x00, 0xF0, 0x00, 0xF0, 0x00, 0xF0, 0x00, /* 'B' */
};

static const gfx_glyph_t g_font_glyphs[] = {
    {0, 1, 1, 2, 0, -1}, /* '.'  index 0  */
    {0, 0, 0, 0, 0, 0},  /* '('  index 1  */
    {0, 0, 0, 0, 0, 0},  /* ')'  index 2  */
    {0, 0, 0, 0, 0, 0},  /* '*'  index 3  */
    {0, 0, 0, 0, 0, 0},  /* '+'  index 4  */
    {0, 0, 0, 0, 0, 0},  /* ','  index 5  */
    {0, 0, 0, 0, 0, 0},  /* '-'  index 6  */
    {0, 0, 0, 0, 0, 0},  /* '.'  index 7  (unused duplicate of 0x2E) */
    {0, 0, 0, 0, 0, 0},  /* '/'  index 8  */
    {0, 0, 0, 0, 0, 0},  /* '0'  index 9  */
    {0, 0, 0, 0, 0, 0},  /* '1'  index 10 */
    {0, 0, 0, 0, 0, 0},  /* '2'  index 11 */
    {0, 0, 0, 0, 0, 0},  /* '3'  index 12 */
    {0, 0, 0, 0, 0, 0},  /* '4'  index 13 */
    {0, 0, 0, 0, 0, 0},  /* '5'  index 14 */
    {0, 0, 0, 0, 0, 0},  /* '6'  index 15 */
    {0, 0, 0, 0, 0, 0},  /* '7'  index 16 */
    {0, 0, 0, 0, 0, 0},  /* '8'  index 17 */
    {0, 0, 0, 0, 0, 0},  /* '9'  index 18 */
    {1, 3, 5, 4, 0, -5}, /* 'A'  index 19 */
    {11, 4, 5, 6, 0, -5},/* 'B'  index 20 */
};

static const gfx_font_t g_font = {
    g_font_bitmap, g_font_glyphs, '.', 'B', 8, 6,
};

/* ------------------------------------------------------------------------- */
/* Scene draw callbacks                                                      */
/* ------------------------------------------------------------------------- */

static void scene_draw(gfx_canvas_t *c, void *user) {
    (void)user;

    /* Paint every row of the band deterministically from its screen y. */
    for (int y = c->area.y; y < c->area.y + c->area.h; y++) {
        gfx_hline(c, 0, y, SCR_W, GFX_RGB((y * 3) & 0xFF, (y * 5) & 0xFF, (y * 7) & 0xFF));
    }

    gfx_fill_rect(c, 0, 0, SCR_W, 8, GFX_RGB(0xF8, 0x00, 0x00));
    gfx_fill_rect_alpha(c, 20, 50, 80, 40, GFX_RGB(0x00, 0x00, 0xF8), 128);
    gfx_fill_gradient_v(c, 180, 30, 120, 60, GFX_RGB(0xF8, 0xF8, 0x00), GFX_RGB(0x00, 0x00, 0x00));
    gfx_fill_circle(c, 80, 120, 30, GFX_RGB(0x00, 0xF8, 0x00));
    gfx_fill_round_rect(c, 150, 120, 60, 40, 10, GFX_RGB(0xF8, 0x00, 0xF8));
    gfx_draw_round_rect(c, 230, 120, 70, 50, 12, GFX_RGB(0xFF, 0xFF, 0xFF));
    gfx_fill_triangle(c, 40, 180, 100, 180, 70, 220, GFX_RGB(0x00, 0xF8, 0xF8));
    gfx_draw_text(c, &g_font, 10, 230, "ABAB", GFX_RGB(0xFF, 0xFF, 0xFF));
    gfx_draw_text_clipped(c, &g_font, 150, 230, 90, "ABABABABABAB", GFX_RGB(0xFF, 0xFF, 0xFF));
    gfx_draw_image(c, 280, 190, NULL); /* NULL image must be a no-op */
}

static void row_pattern_draw(gfx_canvas_t *c, void *user) {
    (void)user;
    for (int y = c->area.y; y < c->area.y + c->area.h; y++) {
        gfx_hline(c, 0, y, SCR_W, GFX_RGB((y * 3) & 0xFF, (y * 5) & 0xFF, (y * 7) & 0xFF));
    }
}

static void fill_scene(gfx_canvas_t *c, void *user) {
    gfx_fill(c, *(const gfx_color_t *)user);
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                     */
/* ------------------------------------------------------------------------- */

static void test_rect_helpers(void) {
    gfx_rect_t a = {10, 10, 20, 20};
    gfx_rect_t b = {25, 25, 20, 20};
    gfx_rect_t i = gfx_rect_intersect(a, b);
    CHECK(!gfx_rect_empty(i));
    CHECK_EQ(i.x, 25);
    CHECK_EQ(i.y, 25);
    CHECK_EQ(i.w, 5);
    CHECK_EQ(i.h, 5);

    gfx_rect_t far = {100, 100, 5, 5};
    CHECK(gfx_rect_empty(gfx_rect_intersect(a, far)));
    CHECK(gfx_rect_empty(gfx_rect_union(a, far)) == false);

    gfx_rect_t zero = {0, 0, 0, 0};
    CHECK(gfx_rect_empty(zero));
    CHECK(gfx_rect_empty(gfx_rect_intersect(a, zero)));
    gfx_rect_t u = gfx_rect_union(zero, a);
    CHECK_EQ(u.x, a.x);
    CHECK_EQ(u.w, a.w);

    gfx_rect_t u2 = gfx_rect_union(a, b);
    CHECK_EQ(u2.x, 10);
    CHECK_EQ(u2.y, 10);
    CHECK_EQ(u2.w, 35);
    CHECK_EQ(u2.h, 35);
}

static void test_clipping(void) {
    gfx_canvas_t c = scratch_canvas();
    memset(g_scratch, 0, sizeof(g_scratch));

    /* Partially off the left edge. */
    gfx_fill_rect(&c, -10, 10, 20, 5, GFX_RGB(0xF8, 0, 0));
    CHECK_EQ(spx(0, 10), GFX_RGB(0xF8, 0, 0));
    CHECK_EQ(spx(9, 10), GFX_RGB(0xF8, 0, 0));
    CHECK_EQ(spx(9, 14), GFX_RGB(0xF8, 0, 0));
    CHECK_EQ(spx(10, 10), 0);
    CHECK_EQ(spx(0, 9), 0);
    CHECK_EQ(spx(0, 15), 0);

    /* Partially off the right/bottom edge. */
    gfx_fill_rect(&c, 315, 235, 10, 10, GFX_RGB(0, 0xF8, 0));
    CHECK_EQ(spx(315, 235), GFX_RGB(0, 0xF8, 0));
    CHECK_EQ(spx(319, 239), GFX_RGB(0, 0xF8, 0));
    CHECK_EQ(spx(314, 235), 0);
    CHECK_EQ(spx(315, 234), 0);

    /* Completely off-screen: nothing may change. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_rect(&c, -100, -100, 10, 10, 0xFFFF);
    gfx_fill_rect(&c, 400, 400, 10, 10, 0xFFFF);
    gfx_fill_rect(&c, 10, 10, 0, 10, 0xFFFF);
    gfx_fill_rect(&c, 10, 10, 10, -1, 0xFFFF);
    gfx_hline(&c, -5, 5, 3, 0xFFFF);
    gfx_vline(&c, 5, -5, 3, 0xFFFF);
    int changed = 0;
    for (int i = 0; i < SCR_W * SCR_H; i++) {
        if (g_scratch[i] != 0) {
            changed++;
        }
    }
    CHECK_EQ(changed, 0);

    /* Clip rectangle restricts drawing even inside the area. */
    gfx_set_clip(&c, (gfx_rect_t){0, 0, SCR_W, 5});
    gfx_fill(&c, GFX_RGB(0, 0, 0xF8));
    CHECK_EQ(spx(0, 0), GFX_RGB(0, 0, 0xF8));
    CHECK_EQ(spx(319, 4), GFX_RGB(0, 0, 0xF8));
    CHECK_EQ(spx(0, 5), 0);

    /* An empty clip suppresses everything. */
    gfx_set_clip(&c, (gfx_rect_t){0, 0, 0, 0});
    gfx_fill_rect(&c, 0, 0, 10, 10, 0xFFFF);
    CHECK_EQ(spx(0, 0), GFX_RGB(0, 0, 0xF8));
}

static void test_fill_alpha(void) {
    gfx_canvas_t c = scratch_canvas();
    memset(g_scratch, 0, sizeof(g_scratch));

    /* 50% white over black is the classic 0x8410. */
    gfx_fill_rect_alpha(&c, 0, 0, 4, 4, GFX_RGB(0xFF, 0xFF, 0xFF), 128);
    CHECK_EQ(spx(0, 0), 0x8410);
    CHECK_EQ(gfx_blend(0xFFFF, 0x0000, 128), 0x8410);
    CHECK_EQ(gfx_blend(0x1234, 0x5678, 0), 0x5678);
    CHECK_EQ(gfx_blend(0x1234, 0x5678, 255), 0x1234);

    /* alpha 0 is a no-op. */
    gfx_fill_rect_alpha(&c, 0, 0, 4, 4, 0xFFFF, 0);
    CHECK_EQ(spx(0, 0), 0x8410);
}

static void test_round_rect(void) {
    gfx_canvas_t c = scratch_canvas();
    const gfx_color_t white = GFX_RGB(0xFF, 0xFF, 0xFF);

    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_round_rect(&c, 10, 10, 60, 40, 8, white);

    CHECK_EQ(spx(40, 30), white); /* centre */
    CHECK_EQ(spx(10, 10), 0);     /* extreme corner is outside the arc */
    CHECK_EQ(spx(69, 49), 0);     /* same at the bottom-right corner */
    CHECK_EQ(spx(40, 10), white); /* straight top edge */
    CHECK_EQ(spx(10, 30), white); /* straight left edge */

    /* At least one pixel of the corner box must be partially covered. */
    int partial = 0;
    for (int y = 10; y < 18; y++) {
        for (int x = 10; x < 18; x++) {
            int v = spx(x, y);
            if (v != 0 && v != white) {
                partial++;
            }
        }
    }
    CHECK(partial > 0);

    /* r = 0 degenerates to a plain rectangle. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_round_rect(&c, 10, 10, 20, 20, 0, white);
    CHECK_EQ(spx(10, 10), white);
    CHECK_EQ(spx(29, 29), white);
    CHECK_EQ(spx(30, 29), 0);

    /* Outline: 1 px edges, empty interior. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_draw_round_rect(&c, 10, 10, 60, 40, 8, white);
    CHECK_EQ(spx(40, 10), white);
    CHECK_EQ(spx(40, 49), white);
    CHECK_EQ(spx(10, 30), white);
    CHECK_EQ(spx(69, 30), white);
    CHECK_EQ(spx(40, 30), 0);
    CHECK_EQ(spx(11, 11), 0);

    int arc_pixels = 0;
    for (int y = 10; y < 18; y++) {
        for (int x = 10; x < 18; x++) {
            if (spx(x, y) != 0) {
                arc_pixels++;
            }
        }
    }
    CHECK(arc_pixels > 0);
}

static void test_gradient(void) {
    gfx_canvas_t c = scratch_canvas();
    const gfx_color_t top = GFX_RGB(0xF8, 0x00, 0x00);
    const gfx_color_t bot = GFX_RGB(0x00, 0x00, 0xF8);

    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_gradient_v(&c, 10, 10, 20, 41, top, bot);
    CHECK_EQ(spx(10, 10), top);
    CHECK_EQ(spx(29, 10), top);
    CHECK_EQ(spx(10, 50), bot);
    CHECK_EQ(spx(29, 50), bot);
    CHECK(spx(10, 30) != top);
    CHECK(spx(10, 30) != bot);
    CHECK_EQ(spx(9, 10), 0);
    CHECK_EQ(spx(10, 51), 0);
}

static void test_lines_circle_triangle(void) {
    gfx_canvas_t c = scratch_canvas();
    const gfx_color_t white = GFX_RGB(0xFF, 0xFF, 0xFF);

    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_hline(&c, 10, 10, 30, white);
    CHECK_EQ(spx(10, 10), white);
    CHECK_EQ(spx(39, 10), white);
    CHECK_EQ(spx(40, 10), 0);
    CHECK_EQ(spx(10, 11), 0);

    gfx_vline(&c, 10, 20, 10, white);
    CHECK_EQ(spx(10, 20), white);
    CHECK_EQ(spx(10, 29), white);
    CHECK_EQ(spx(10, 30), 0);

    /* Clipped hline. */
    gfx_hline(&c, 300, 20, 100, white);
    CHECK_EQ(spx(319, 20), white);

    /* Circle: centre filled, corners empty, AA on the rim. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_circle(&c, 100, 100, 30, white);
    CHECK_EQ(spx(100, 100), white); /* centre */
    CHECK_EQ(spx(100, 90), white);  /* solid interior */
    CHECK(spx(100, 129) != 0);      /* bottom edge is covered (AA) */
    CHECK(spx(100, 130) == 0);      /* and the next row is not */
    CHECK_EQ(spx(70, 70), 0);       /* outside the bounding box corner */
    CHECK_EQ(spx(131, 100), 0);
    int rim_partial = 0;
    for (int y = 70; y <= 130; y++) {
        for (int x = 70; x <= 130; x++) {
            int v = spx(x, y);
            if (v != 0 && v != white) {
                rim_partial++;
            }
        }
    }
    CHECK(rim_partial > 0);

    /* Off-screen circle must be rejected. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_circle(&c, -100, -100, 20, white);
    CHECK_EQ(spx(0, 0), 0);

    /* Triangle. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_triangle(&c, 10, 10, 90, 10, 50, 90, GFX_RGB(0, 0xF8, 0));
    CHECK_EQ(spx(50, 50), GFX_RGB(0, 0xF8, 0));
    CHECK_EQ(spx(20, 15), GFX_RGB(0, 0xF8, 0));
    CHECK_EQ(spx(10, 50), 0);
    CHECK_EQ(spx(90, 50), 0);
    CHECK_EQ(spx(50, 95), 0);

    /* Degenerate triangle draws nothing. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_triangle(&c, 10, 10, 20, 20, 30, 30, white);
    CHECK_EQ(spx(20, 20), 0);

    /* Reversed winding still fills. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_fill_triangle(&c, 50, 90, 90, 10, 10, 10, GFX_RGB(0, 0xF8, 0));
    CHECK_EQ(spx(50, 50), GFX_RGB(0, 0xF8, 0));
}

static const uint16_t g_img_px[4] = {
    0xF800, 0x07E0, /* red, green */
    0x001F, 0xFFE0, /* blue, yellow */
};

static void test_images(void) {
    gfx_canvas_t c = scratch_canvas();
    gfx_image_t img = {2, 2, g_img_px};

    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_draw_image(&c, 5, 5, &img);
    CHECK_EQ(spx(5, 5), 0xF800);
    CHECK_EQ(spx(6, 5), 0x07E0);
    CHECK_EQ(spx(5, 6), 0x001F);
    CHECK_EQ(spx(6, 6), 0xFFE0);
    CHECK_EQ(spx(7, 5), 0);

    /* Clipped at the left/top edge. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_draw_image(&c, -1, 0, &img);
    CHECK_EQ(spx(0, 0), 0x07E0);
    CHECK_EQ(spx(0, 1), 0xFFE0);
    CHECK_EQ(spx(1, 0), 0);

    /* Nearest-neighbour scaling: 2x2 -> 4x4. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_draw_image_scaled(&c, 10, 10, 4, 4, &img);
    CHECK_EQ(spx(10, 10), 0xF800);
    CHECK_EQ(spx(11, 10), 0xF800);
    CHECK_EQ(spx(12, 10), 0x07E0);
    CHECK_EQ(spx(13, 13), 0xFFE0);
    CHECK_EQ(spx(10, 11), 0xF800);
    CHECK_EQ(spx(10, 12), 0x001F);
    CHECK_EQ(spx(14, 10), 0);

    /* Zero-sized destination is rejected. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_draw_image_scaled(&c, 10, 10, 0, 4, &img);
    CHECK_EQ(spx(10, 10), 0);
}

static void test_text(void) {
    gfx_canvas_t c = scratch_canvas();
    const gfx_color_t white = GFX_RGB(0xFF, 0xFF, 0xFF);

    CHECK_EQ(gfx_text_width(&g_font, "AB"), 10);
    CHECK_EQ(gfx_text_width(&g_font, "A?B"), 10); /* '?' is out of range: skipped */
    CHECK_EQ(gfx_text_width(&g_font, ""), 0);
    CHECK_EQ(gfx_text_width(NULL, "AB"), 0);
    CHECK_EQ(gfx_text_width(&g_font, NULL), 0);
    CHECK_EQ(gfx_text_width(&g_font, "..."), 6);

    memset(g_scratch, 0, sizeof(g_scratch));
    int end = gfx_draw_text(&c, &g_font, 10, 20, "AB", white);
    CHECK_EQ(end, 20);

    /* 'A' bitmap top = baseline 20 - 5 = 15. Row 0 nibbles are F, A, 0. */
    CHECK_EQ(spx(10, 15), white);   /* alpha 15 fast path */
    CHECK_EQ(spx(11, 15), 0xAD55);  /* alpha 10 -> 170/255 blend */
    CHECK_EQ(spx(12, 15), 0);
    CHECK_EQ(spx(10, 16), white);
    CHECK_EQ(spx(11, 16), white);
    CHECK_EQ(spx(12, 16), 0);

    /* 'A' occupies x 10..12, advance 4 -> 'B' starts at x 14. */
    CHECK_EQ(spx(14, 15), white);
    CHECK_EQ(spx(13, 15), 0);
    CHECK_EQ(spx(10, 14), 0);
    CHECK_EQ(spx(10, 20), 0);

    /* Out-of-range characters are skipped without advancing the pen. */
    memset(g_scratch, 0, sizeof(g_scratch));
    end = gfx_draw_text(&c, &g_font, 10, 20, "A?B", white);
    CHECK_EQ(end, 20);
    CHECK_EQ(spx(14, 15), white);

    /* Text clipped by the canvas. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_set_clip(&c, (gfx_rect_t){0, 0, 12, SCR_H});
    end = gfx_draw_text(&c, &g_font, 10, 20, "AB", white);
    CHECK_EQ(end, 20);
    CHECK_EQ(spx(10, 15), white);
    CHECK_EQ(spx(11, 15), 0xAD55);
    gfx_set_clip(&c, c.area);

    /* Truncation with "...". */
    memset(g_scratch, 0, sizeof(g_scratch));
    end = gfx_draw_text_clipped(&c, &g_font, 10, 20, 15, "ABAB", white);
    /* "B" (advance 6) does not fit before the 6 px ellipsis: "A..." = 10 px. */
    CHECK_EQ(end, 20);
    CHECK_EQ(spx(10, 15), white); /* A */
    CHECK_EQ(spx(16, 19), white); /* first ellipsis dot at pen 14, +1 y offset */

    memset(g_scratch, 0, sizeof(g_scratch));
    end = gfx_draw_text_clipped(&c, &g_font, 10, 20, 20, "AB", white);
    CHECK_EQ(end, 20); /* fits exactly, no ellipsis */
    CHECK_EQ(spx(14, 15), white);

    memset(g_scratch, 0, sizeof(g_scratch));
    end = gfx_draw_text_clipped(&c, &g_font, 10, 20, 5, "ABAB", white);
    CHECK_EQ(end, 10); /* even "..." does not fit */
    int drawn = 0;
    for (int i = 0; i < SCR_W * SCR_H; i++) {
        if (g_scratch[i] != 0) {
            drawn++;
        }
    }
    CHECK_EQ(drawn, 0);

    /* Nothing may spill past x + max_w. */
    memset(g_scratch, 0, sizeof(g_scratch));
    gfx_draw_text_clipped(&c, &g_font, 10, 20, 9, "ABAB", white);
    for (int x = 19; x < 30; x++) {
        CHECK_EQ(spx(x, 15), 0);
    }
}

/* A canvas whose buffer is smaller than the screen: the area must bound every
 * write, even when the clip rectangle is much larger. Sentinel words around
 * the buffer catch out-of-area writes. */
typedef struct {
    uint16_t pre[64];
    uint16_t buf[40 * 20];
    uint16_t post[64];
} guarded_canvas_t;

static guarded_canvas_t g_guarded;

static void test_area_clipping(void) {
    const gfx_color_t white = GFX_RGB(0xFF, 0xFF, 0xFF);
    const gfx_color_t bg = GFX_RGB(0x10, 0x20, 0x30);

    for (int i = 0; i < 64; i++) {
        g_guarded.pre[i] = 0xA5A5;
        g_guarded.post[i] = 0xA5A5;
    }
    for (int i = 0; i < 40 * 20; i++) {
        g_guarded.buf[i] = bg;
    }

    gfx_canvas_t c;
    c.buf = g_guarded.buf;
    c.area = (gfx_rect_t){100, 50, 40, 20};
    c.clip = (gfx_rect_t){0, 0, SCR_W, SCR_H}; /* bigger than the area */

    /* Full-screen operations must be confined to the area. */
    gfx_fill_rect(&c, 0, 0, SCR_W, SCR_H, white);
    for (int i = 0; i < 40 * 20; i++) {
        CHECK_EQ(g_guarded.buf[i], white);
    }

    /* Shapes that start far outside the area. */
    for (int i = 0; i < 40 * 20; i++) {
        g_guarded.buf[i] = bg;
    }
    gfx_fill_round_rect(&c, 60, 20, 120, 80, 16, white);
    gfx_fill_circle(&c, 120, 60, 40, white);
    gfx_fill_triangle(&c, -50, -50, 500, -50, 200, 500, white);
    gfx_draw_round_rect(&c, 60, 20, 120, 80, 16, white);
    gfx_draw_text(&c, &g_font, 90, 60, "ABAB", white);
    gfx_draw_image(&c, 130, 55, &(gfx_image_t){2, 2, g_img_px});

    int sentinel_broken = 0;
    for (int i = 0; i < 64; i++) {
        if (g_guarded.pre[i] != 0xA5A5 || g_guarded.post[i] != 0xA5A5) {
            sentinel_broken++;
        }
    }
    CHECK_EQ(sentinel_broken, 0);

    /* gfx_fill() covers (clip intersect area), not area alone. */
    for (int i = 0; i < 40 * 20; i++) {
        g_guarded.buf[i] = bg;
    }
    c.clip = (gfx_rect_t){110, 55, 5, 5};
    gfx_fill(&c, white);
    CHECK_EQ(g_guarded.buf[(55 - 50) * 40 + (110 - 100)], white);
    CHECK_EQ(g_guarded.buf[(55 - 50) * 40 + (115 - 100)], bg);
    CHECK_EQ(g_guarded.buf[(60 - 50) * 40 + (110 - 100)], bg);
}

static void test_invalidate_clamp(void) {
    const gfx_color_t col = GFX_RGB(0xF8, 0xF8, 0xF8);

    gfx_render_init();
    for (int i = 0; i < SCR_W * SCR_H; i++) {
        g_disp[i] = POISON;
    }
    gfx_invalidate((gfx_rect_t){-10, -10, 50, 50});
    CHECK(gfx_has_dirty());
    gfx_render(fill_scene, (void *)&col);
    ili9341_wait_idle();
    CHECK(!gfx_has_dirty());
    CHECK_EQ(g_stub_reuse_errors, 0);

    CHECK_EQ(dpx(0, 0), col);
    CHECK_EQ(dpx(39, 39), col);
    CHECK_EQ(dpx(40, 0), POISON);
    CHECK_EQ(dpx(0, 40), POISON);

    /* Entirely off-screen invalidation is dropped. */
    gfx_invalidate((gfx_rect_t){-50, -50, 40, 40});
    gfx_invalidate((gfx_rect_t){400, 400, 10, 10});
    CHECK(!gfx_has_dirty());
}

static void test_dirty_merge(void) {
    const gfx_color_t col = GFX_RGB(0x10, 0x20, 0x30);
    gfx_render_stats_t st;

    /* Two rects that touch vertically merge into one (union == sum). */
    gfx_render_init();
    gfx_render_reset_stats();
    gfx_invalidate((gfx_rect_t){10, 10, 20, 20});
    gfx_invalidate((gfx_rect_t){10, 30, 20, 20});
    gfx_render(fill_scene, (void *)&col);
    ili9341_wait_idle();
    gfx_render_get_stats(&st);
    CHECK_EQ(st.rects, 1);
    CHECK_EQ(st.bands, 3); /* 40 rows -> 16 + 16 + 8 */
    CHECK_EQ(st.pixels, 20 * 40);
    CHECK_EQ(st.frames, 1);

    /* A contained rect merges too. */
    gfx_render_reset_stats();
    gfx_invalidate((gfx_rect_t){10, 10, 40, 40});
    gfx_invalidate((gfx_rect_t){15, 15, 5, 5});
    gfx_render(fill_scene, (void *)&col);
    ili9341_wait_idle();
    gfx_render_get_stats(&st);
    CHECK_EQ(st.rects, 1);
    CHECK_EQ(st.pixels, 40 * 40);

    /* Far apart rects must NOT merge. */
    gfx_render_reset_stats();
    gfx_invalidate((gfx_rect_t){0, 0, 10, 10});
    gfx_invalidate((gfx_rect_t){300, 200, 10, 10});
    gfx_render(fill_scene, (void *)&col);
    ili9341_wait_idle();
    gfx_render_get_stats(&st);
    CHECK_EQ(st.rects, 2);

    /* Overflow: 12 scattered rects collapse into at most GFX_MAX_DIRTY. */
    gfx_render_reset_stats();
    for (int i = 0; i < 12; i++) {
        gfx_rect_t r;
        r.x = (int16_t)((i % 4) * 70 + 5);
        r.y = (int16_t)((i / 4) * 60 + 5);
        r.w = 20;
        r.h = 20;
        gfx_invalidate(r);
    }
    gfx_render(fill_scene, (void *)&col);
    ili9341_wait_idle();
    gfx_render_get_stats(&st);
    CHECK(st.rects <= GFX_MAX_DIRTY);
    CHECK(st.pixels >= 12 * 20 * 20); /* union of the rects is never smaller */

    /* gfx_invalidate_all is a single full-screen rect. */
    gfx_render_reset_stats();
    gfx_invalidate_all();
    gfx_render(fill_scene, (void *)&col);
    ili9341_wait_idle();
    gfx_render_get_stats(&st);
    CHECK_EQ(st.rects, 1);
    CHECK_EQ(st.bands, (SCR_H + GFX_STRIP_H - 1) / GFX_STRIP_H);
    CHECK_EQ(st.pixels, SCR_W * SCR_H);
}

static void test_band_stitching(void) {
    const gfx_rect_t r = {10, 5, 50, 40}; /* crosses y = 16 and y = 32 */

    gfx_render_init();
    gfx_render_reset_stats();
    for (int i = 0; i < SCR_W * SCR_H; i++) {
        g_disp[i] = POISON;
    }
    gfx_invalidate(r);
    gfx_render(row_pattern_draw, NULL);
    ili9341_wait_idle();
    CHECK_EQ(g_stub_reuse_errors, 0);

    int mismatched = 0;
    int leaks = 0;
    for (int y = 0; y < SCR_H; y++) {
        gfx_color_t expect = GFX_RGB((y * 3) & 0xFF, (y * 5) & 0xFF, (y * 7) & 0xFF);
        for (int x = 0; x < SCR_W; x++) {
            bool inside = x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
            if (inside) {
                if (dpx(x, y) != (int)expect) {
                    mismatched++;
                }
            } else if (dpx(x, y) != POISON) {
                leaks++;
            }
        }
    }
    CHECK_EQ(mismatched, 0);
    CHECK_EQ(leaks, 0);

    gfx_render_stats_t st;
    gfx_render_get_stats(&st);
    CHECK_EQ(st.bands, 3);
    CHECK_EQ(st.pixels, 50 * 40);
}

static void test_dirty_matches_full_render(void) {
    static uint16_t ref[SCR_W * SCR_H];
    const gfx_rect_t r1 = {0, 0, 320, 40};
    const gfx_rect_t r2 = {40, 60, 200, 60};
    const gfx_rect_t r3 = {250, 150, 60, 80};
    gfx_render_stats_t st;

    /* Reference: one full-screen render. */
    gfx_render_init();
    gfx_render_reset_stats();
    memset(g_disp, 0, sizeof(g_disp));
    gfx_invalidate_all();
    gfx_render(scene_draw, NULL);
    ili9341_wait_idle();
    CHECK_EQ(g_stub_reuse_errors, 0);
    gfx_render_get_stats(&st);
    CHECK_EQ(st.rects, 1);
    CHECK_EQ(st.bands, (SCR_H + GFX_STRIP_H - 1) / GFX_STRIP_H);
    CHECK_EQ(st.pixels, SCR_W * SCR_H);
    memcpy(ref, g_disp, sizeof(ref));

    /* Dirty render onto a poisoned screen: only the dirty rects may change and
     * they must match the full-screen render exactly. */
    gfx_render_reset_stats();
    for (int i = 0; i < SCR_W * SCR_H; i++) {
        g_disp[i] = POISON;
    }
    gfx_invalidate(r1);
    gfx_invalidate(r2);
    gfx_invalidate(r3);
    gfx_render(scene_draw, NULL);
    ili9341_wait_idle();
    CHECK_EQ(g_stub_reuse_errors, 0);
    gfx_render_get_stats(&st);
    CHECK_EQ(st.rects, 3);
    CHECK_EQ(st.bands, 12); /* 3 + 4 + 5 */
    CHECK_EQ(st.pixels, 320 * 40 + 200 * 60 + 60 * 80);

    int bad = 0;
    int outside = 0;
    for (int y = 0; y < SCR_H; y++) {
        for (int x = 0; x < SCR_W; x++) {
            bool in1 = x >= r1.x && x < r1.x + r1.w && y >= r1.y && y < r1.y + r1.h;
            bool in2 = x >= r2.x && x < r2.x + r2.w && y >= r2.y && y < r2.y + r2.h;
            bool in3 = x >= r3.x && x < r3.x + r3.w && y >= r3.y && y < r3.y + r3.h;
            if (in1 || in2 || in3) {
                if (dpx(x, y) != (int)ref[(size_t)y * SCR_W + (size_t)x]) {
                    bad++;
                }
            } else if (dpx(x, y) != POISON) {
                outside++;
            }
        }
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(outside, 0);

    /* The literal whole-screen comparison: replay the dirty render on top of the
     * full-screen result; the screen must be bit-identical. */
    memcpy(g_disp, ref, sizeof(ref));
    gfx_invalidate(r1);
    gfx_invalidate(r2);
    gfx_invalidate(r3);
    gfx_render(scene_draw, NULL);
    ili9341_wait_idle();
    CHECK(memcmp(g_disp, ref, sizeof(ref)) == 0);

    /* The last transfer must have been left in flight by gfx_render(). */
    memset(g_disp, 0, sizeof(g_disp));
    gfx_invalidate((gfx_rect_t){0, 0, 8, 4});
    gfx_render(fill_scene, (void *)&(gfx_color_t){GFX_RGB(0xFF, 0xFF, 0xFF)});
    CHECK_EQ(dpx(0, 0), 0); /* not delivered until the DMA completes */
    ili9341_wait_idle();
    CHECK_EQ(dpx(0, 0), GFX_RGB(0xFF, 0xFF, 0xFF));
}

static void test_render_stats_timing(void) {
    const gfx_color_t col = 0x1234;
    gfx_render_stats_t st;

    gfx_render_init();
    gfx_render_reset_stats();
    gfx_invalidate((gfx_rect_t){100, 100, 4, 4});
    gfx_render(fill_scene, (void *)&col);
    ili9341_wait_idle();
    gfx_render_get_stats(&st);
    CHECK_EQ(st.frames, 1);
    CHECK_EQ(st.last_render_us, st.max_render_us);
    CHECK(st.bands == 1);

    /* No dirty rects: gfx_render is a no-op and does not count a frame. */
    gfx_render(fill_scene, (void *)&col);
    gfx_render_get_stats(&st);
    CHECK_EQ(st.frames, 1);

    gfx_render_reset_stats();
    gfx_render_get_stats(&st);
    CHECK_EQ(st.frames, 0);
    CHECK_EQ(st.bands, 0);
    CHECK_EQ(st.pixels, 0);
}

/* ------------------------------------------------------------------------- */
/* PPM dump                                                                  */
/* ------------------------------------------------------------------------- */

static void write_ppm(void) {
    char path[512];
    const char *tmp = getenv("TEMP");
    if (tmp == NULL || tmp[0] == '\0') {
        tmp = getenv("TMP");
    }
    if (tmp == NULL || tmp[0] == '\0') {
        tmp = ".";
    }
    snprintf(path, sizeof(path), "%s%cgfx_host_test.ppm", tmp, '\\');

    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        snprintf(path, sizeof(path), "gfx_host_test.ppm");
        f = fopen(path, "wb");
    }
    if (f == NULL) {
        printf("warning: could not open PPM output\n");
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", SCR_W, SCR_H);
    for (int i = 0; i < SCR_W * SCR_H; i++) {
        uint16_t p = g_disp[i];
        uint32_t r = (p >> 11) & 0x1Fu;
        uint32_t g = (p >> 5) & 0x3Fu;
        uint32_t b = p & 0x1Fu;
        unsigned char rgb[3];
        rgb[0] = (unsigned char)((r << 3) | (r >> 2));
        rgb[1] = (unsigned char)((g << 2) | (g >> 4));
        rgb[2] = (unsigned char)((b << 3) | (b >> 2));
        if (fwrite(rgb, 1, 3, f) != 3) {
            break;
        }
    }
    fclose(f);
    printf("wrote %s\n", path);
}

/* ------------------------------------------------------------------------- */

int main(void) {
    test_rect_helpers();
    test_clipping();
    test_fill_alpha();
    test_round_rect();
    test_gradient();
    test_lines_circle_triangle();
    test_images();
    test_text();
    test_area_clipping();
    test_invalidate_clamp();
    test_dirty_merge();
    test_band_stitching();
    test_dirty_matches_full_render();
    test_render_stats_timing();

    /* Leave a representative frame in g_disp for visual inspection. */
    gfx_render_init();
    memset(g_disp, 0, sizeof(g_disp));
    gfx_invalidate_all();
    gfx_render(scene_draw, NULL);
    ili9341_wait_idle();
    write_ppm();

    CHECK_EQ(g_stub_reuse_errors, 0);
    printf("gfx host test: %d checks, %d failures (%d blits)\n", g_checks, g_failures, g_blit_count);
    return g_failures == 0 ? 0 : 1;
}
