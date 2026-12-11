#ifndef UI_BRICKBREAKER_H
#define UI_BRICKBREAKER_H
#include "gfx.h"
void ui_brickbreaker_reset(void);
void ui_brickbreaker_wheel(int ticks);
void ui_brickbreaker_action(bool held);
void ui_brickbreaker_step(float seconds);
void ui_brickbreaker_draw(gfx_canvas_t *canvas, int x_offset);
#endif
