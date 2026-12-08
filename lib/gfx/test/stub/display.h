/*
 * Host stub of the display abstraction (lib/display/display.h).
 *
 * lib/gfx compiles against display_* names. On the host there is no Pico SDK
 * and no panel: this header maps the abstraction onto the stub ILI9341 driver
 * whose implementation lives in host_test.c and writes into a
 * GFX_SCREEN_W x GFX_SCREEN_H RGB565 array.
 */

#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

#include "gfx_config.h"
#include "ili9341.h"

typedef struct {
    int unused; /**< The host stub has no panel configuration. */
} display_config_t;

typedef enum {
    DISPLAY_LANDSCAPE = 0,
    DISPLAY_LANDSCAPE_FLIPPED = 1,
    DISPLAY_PORTRAIT = 2,
    DISPLAY_PORTRAIT_FLIPPED = 3,
} display_rotation_t;

static inline uint16_t display_width(void) {
    return (uint16_t)GFX_SCREEN_W;
}

static inline uint16_t display_height(void) {
    return (uint16_t)GFX_SCREEN_H;
}

static inline void display_blit_async(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                      const uint16_t *px) {
    ili9341_blit_async(x, y, w, h, px);
}

static inline bool display_blit_flash_async(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                            const uint16_t *px) {
    return ili9341_blit_flash_async(x, y, w, h, px);
}

static inline void display_wait_idle(void) {
    ili9341_wait_idle();
}

#endif /* DISPLAY_H */
