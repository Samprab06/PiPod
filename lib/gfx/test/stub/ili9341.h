/*
 * Host stub of the ILI9341 driver (lib/display/ili9341.h).
 *
 * Only the four entry points lib/gfx uses are declared. The implementation
 * lives in host_test.c and writes into a GFX_SCREEN_W x GFX_SCREEN_H RGB565
 * array, delaying each copy until the next transfer starts (or
 * ili9341_wait_idle()), which models the real DMA behaviour and lets the test
 * verify the double-buffer invariant.
 */

#ifndef ILI9341_H
#define ILI9341_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Start (deferred) pixel transfer; completes the previous one. */
void ili9341_blit_async(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px);

/** Direct-layer transfer; the stub treats it like blit_async() and succeeds. */
bool ili9341_blit_flash_async(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                              const uint16_t *px);

/** Block until the pending transfer has completed. */
void ili9341_wait_idle(void);

/** Display width in pixels (GFX_SCREEN_W in the stub). */
uint16_t ili9341_width(void);

/** Display height in pixels (GFX_SCREEN_H in the stub). */
uint16_t ili9341_height(void);

#ifdef __cplusplus
}
#endif

#endif /* ILI9341_H */
