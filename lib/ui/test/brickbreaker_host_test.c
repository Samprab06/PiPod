#include "brickbreaker_logic.h"
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
int main(void) {
    brickbreaker_t g;
    brickbreaker_reset(&g);
    assert(g.lives == 3 && g.remaining == 32 && !g.playing);
    brickbreaker_move(&g, -1000);
    assert(g.paddle == 30 && g.x == 30);
    brickbreaker_move(&g, 1000);
    assert(g.paddle == 290 && g.x == 290);
    brickbreaker_action(&g);
    assert(g.playing && !g.paused);
    brickbreaker_step(&g, 1.0f/30);
    float y=g.y;
    float paddle = g.paddle;
    brickbreaker_action(&g);
    brickbreaker_step(&g, 1);
    brickbreaker_move(&g, -2);
    assert(g.paused && g.y == y && g.paddle == paddle);
    brickbreaker_action(&g);
    brickbreaker_move(&g, -2);
    assert(!g.paused && g.paddle == paddle - 32);
    g.x=4; g.vx=-100; g.y=150;
    brickbreaker_step(&g, 0.01f);
    assert(g.x >= 5 && g.vx > 0);
    g.x=g.paddle; g.y=216; g.vy=145;
    brickbreaker_step(&g, 0.02f);
    assert(g.vy < 0 && g.y < 220);
    g.x=20; g.y=62; g.vx=0; g.vy=125;
    brickbreaker_step(&g, 0.03f);
    assert(g.remaining == 31 && g.score == 10 && !g.bricks[0][0]);
    for (unsigned life=2; ; --life) {
        g.x=100; g.y=244;
        brickbreaker_step(&g, 0.01f);
        assert(g.lives == life && !g.playing);
        if (!life) break;
        brickbreaker_action(&g);
    }
    brickbreaker_action(&g);
    assert(g.lives == 3 && g.remaining == 32 && g.playing && !g.paused);
    memset(g.bricks, 0, sizeof g.bricks);
    g.bricks[0][0]=1; g.remaining=1;
    g.x=20; g.y=62; g.vx=0; g.vy=125;
    brickbreaker_step(&g,0.03f);
    assert(!g.remaining && !g.playing);
    brickbreaker_action(&g);
    assert(g.remaining==32 && g.playing);
    puts("PASS brick breaker bounds, launch/pause, wall/paddle/brick collisions, lives and restart");
    return 0;
}
