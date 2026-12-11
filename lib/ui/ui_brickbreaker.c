#if UI_ENABLE_GAMES
#include "ui_internal.h"
#include "ui_brickbreaker.h"
#include "brickbreaker_logic.h"
#include "fonts.h"
#include <stdio.h>
static brickbreaker_t game;
void ui_brickbreaker_reset(void) { brickbreaker_reset(&game); }
void ui_brickbreaker_wheel(int ticks) { brickbreaker_move(&game, ticks); ui_invalidate_view_all(); }
void ui_brickbreaker_action(bool held) {
    if (held != game.playing) return;
    brickbreaker_action(&game);
    ui_invalidate_view_all();
}
void ui_brickbreaker_step(float seconds) {
    bool was_playing = game.playing && !game.paused;
    brickbreaker_step(&game, seconds);
    if (was_playing)
        ui_invalidate((gfx_rect_t){0, UI_CONTENT_Y, UI_SCREEN_W, UI_CONTENT_H});
}
void ui_brickbreaker_draw(gfx_canvas_t *c, int x) {
    gfx_fill_rect(c, x, UI_CONTENT_Y, UI_SCREEN_W, UI_CONTENT_H, GFX_RGB(8,17,29));
    char status[48];
    snprintf(status, sizeof status, "Score %u     Lives %u", game.score, game.lives);
    gfx_draw_text(c, &font_inter_14, x+8, 42, status, GFX_RGB(230,240,250));
    const gfx_color_t colors[] = {GFX_RGB(255,116,125),GFX_RGB(255,186,95),
        GFX_RGB(110,216,176),GFX_RGB(111,178,255)};
    for (unsigned row=0; row<BRICKBREAKER_ROWS; ++row)
        for (unsigned col=0; col<BRICKBREAKER_COLS; ++col)
            if (game.bricks[row][col])
                gfx_fill_round_rect(c,x+6+col*39,66+row*17,35,12,2,colors[row]);
    gfx_fill_round_rect(c, x+(int)game.paddle-28,220,56,6,3,GFX_RGB(225,240,255));
    gfx_fill_circle(c,x+(int)game.x,(int)game.y,3,GFX_RGB(255,244,190));
    const char *message = NULL;
    if (!game.lives) message = "Game over - tap bottom to restart";
    else if (!game.remaining) message = "Cleared! Tap bottom to restart";
    else if (game.paused) message = "Paused - hold bottom to resume";
    else if (!game.playing) message = "Turn wheel; tap bottom to launch";
    if (message) {
        int w=gfx_text_width(&font_inter_14,message);
        gfx_draw_text(c,&font_inter_14,x+(UI_SCREEN_W-w)/2,168,message,GFX_RGB(238,244,250));
        gfx_draw_text(c,&font_inter_12,x+66,188,"Top goes back to Games",GFX_RGB(135,162,190));
    }
}
#else
typedef int ui_brickbreaker_disabled_t;
#endif
