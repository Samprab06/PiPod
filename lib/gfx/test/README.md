# lib/gfx host test

Desktop unit test for the framebuffer-less RGB565 renderer. It compiles the
real `gfx.c` and `gfx_render.c` against a stub display layer; no Pico SDK and
no hardware are needed.

## Build and run (MSYS2 UCRT64)

```sh
gcc -std=c11 -O2 -Wall -Wextra -I lib/gfx -I lib/gfx/test/stub \
    lib/gfx/gfx.c lib/gfx/gfx_render.c lib/gfx/test/host_test.c \
    -o %TEMP%/gfx_host_test.exe
%TEMP%\gfx_host_test.exe
```

Bash / MSYS2 shell:

```sh
gcc -std=c11 -O2 -Wall -Wextra -I lib/gfx -I lib/gfx/test/stub \
    lib/gfx/gfx.c lib/gfx/gfx_render.c lib/gfx/test/host_test.c \
    -o "$TEMP/gfx_host_test.exe" && "$TEMP/gfx_host_test.exe"
```

The test is warning-free under `-Wall -Wextra` and exits non-zero when a check
fails. It prints the number of checks and failures, then writes
`%TEMP%/gfx_host_test.ppm` (GFX_SCREEN_W x GFX_SCREEN_H P6; 320x240 by default,
480x320 with `-DPIPOD_DISPLAY_ST7796=1`) with a representative frame for visual
inspection.

## Stub driver

`stub/display.h` maps the `display_*` names used by `lib/gfx` onto
`stub/ili9341.h`, which declares the four driver entry points;
`host_test.c` implements them over a GFX_SCREEN_W x GFX_SCREEN_H RGB565 array:

- `ili9341_blit_async()` does **not** copy immediately: it completes the
  *previous* transfer first and then holds the new source pointer, exactly like
  the real DMA path. `ili9341_wait_idle()` completes the pending transfer.
- Blitting from a buffer that is still in flight is recorded as a failure, so
  the renderer's double-buffer parity is actually exercised (a wrong parity
  would show up as a reuse error or corrupted pixels).

## Coverage

- rectangle helpers (`intersect`, `union`, `empty`)
- clipping: fully off-screen, partial edges, clip rectangle, empty clip
- canvas area smaller than the screen, with sentinel words around the buffer to
  catch out-of-area writes
- 50% alpha blending (`0x8410`), alpha 0/255 short circuits
- filled and outlined rounded rectangles (AA corners, radius clamp/0)
- vertical gradient endpoints, hline/vline
- anti-aliased circle, triangle (both windings, degenerate)
- image draw and nearest-neighbour scaling, clipped
- text: fake 2-glyph font (`A`, `B` plus `.` for the ellipsis), advance/width,
  alpha 15 fast path, alpha 10 exact blend (`0xAD55`), out-of-range characters,
  `"..."` truncation, no spill past `x + max_w`
- dirty rects: clamping, merge-threshold behaviour, containment, far-apart
  rects, list overflow (`<= GFX_MAX_DIRTY`), `gfx_invalidate_all()`
- strip boundaries: a dirty rect spanning three bands is stitched row-exactly
- several dirty rects vs one full-screen render: pixel-identical (checked both
  by poisoning the screen and by whole-screen `memcmp`), including the
  band/rect/pixel statistics
- `gfx_render()` leaves the last DMA transfer in flight (it is delivered by
  `ili9341_wait_idle()` or the next blit)
