#ifndef BRICKBREAKER_LOGIC_H
#define BRICKBREAKER_LOGIC_H
#include <stdbool.h>
#include <stdint.h>
enum { BRICKBREAKER_ROWS=4, BRICKBREAKER_COLS=8, BRICKBREAKER_WIDTH=320 };
typedef struct {
    float paddle, x, y, vx, vy;
    uint8_t bricks[BRICKBREAKER_ROWS][BRICKBREAKER_COLS];
    unsigned score, lives, remaining;
    bool playing, paused;
} brickbreaker_t;
void brickbreaker_reset(brickbreaker_t *game);
void brickbreaker_move(brickbreaker_t *game, int ticks);
void brickbreaker_action(brickbreaker_t *game);
void brickbreaker_step(brickbreaker_t *game, float seconds);
#endif
