#include "brickbreaker_logic.h"
#include <string.h>
#include <math.h>

static void attach_ball(brickbreaker_t *g) {
    g->x = g->paddle;
    g->y = 213;
    g->vx = 80;
    g->vy = -125;
    g->playing = false;
    g->paused = false;
}

void brickbreaker_reset(brickbreaker_t *g) {
    memset(g, 0, sizeof *g);
    memset(g->bricks, 1, sizeof g->bricks);
    g->paddle = 160;
    g->lives = 3;
    g->remaining = BRICKBREAKER_ROWS * BRICKBREAKER_COLS;
    attach_ball(g);
}

void brickbreaker_move(brickbreaker_t *g, int ticks) {
    if (g->paused) return;
    g->paddle += ticks * 12.0f;
    if (g->paddle < 30) g->paddle = 30;
    if (g->paddle > 290) g->paddle = 290;
    if (!g->playing) g->x = g->paddle;
}

void brickbreaker_action(brickbreaker_t *g) {
    if (!g->lives || !g->remaining) brickbreaker_reset(g);
    if (!g->playing) g->playing = true;
    else g->paused = !g->paused;
}

static void advance(brickbreaker_t *g, float dt) {
    float old_y = g->y;
    g->x += g->vx * dt;
    g->y += g->vy * dt;
    if (g->x < 5) { g->x = 5; g->vx = fabsf(g->vx); }
    if (g->x > 315) { g->x = 315; g->vx = -fabsf(g->vx); }
    if (g->y < 49) { g->y = 49; g->vy = fabsf(g->vy); }
    if (g->vy > 0 && old_y <= 217 && g->y >= 217 &&
        fabsf(g->x - g->paddle) <= 31) {
        float offset = (g->x - g->paddle) / 28.0f;
        g->y = 217;
        g->vx = offset * 135;
        g->vy = -145;
    }
    for (unsigned row=0; row<BRICKBREAKER_ROWS; ++row) {
        for (unsigned col=0; col<BRICKBREAKER_COLS; ++col) {
            float left = 6 + col*39;
            float top = 66 + row*17;
            if (g->bricks[row][col] && g->x+3 >= left && g->x-3 <= left+35 &&
                g->y+3 >= top && g->y-3 <= top+12) {
                g->bricks[row][col] = 0;
                --g->remaining;
                g->score += 10;
                g->vy = -g->vy;
                g->y = g->vy < 0 ? top-4 : top+16;
                if (!g->remaining) g->playing = false;
                return;
            }
        }
    }
    if (g->y > 243) {
        if (g->lives) --g->lives;
        attach_ball(g);
    }
}

void brickbreaker_step(brickbreaker_t *g, float seconds) {
    if (!g->playing || g->paused || seconds <= 0) return;
    if (seconds > 0.05f) seconds = 0.05f;
    for (unsigned i=0; i<4 && g->playing; ++i) advance(g, seconds/4);
}
