#ifndef I2S_OUT_H
#define I2S_OUT_H
#include <stdbool.h>
#include <stdint.h>
typedef struct {
    uint32_t underruns, queued_frames, rate, completed_frames, fifo_stalls;
} i2s_out_stats_t;
bool i2s_out_init(void);
bool i2s_out_set_rate(uint32_t rate);
uint32_t i2s_out_write(const int16_t *stereo, uint32_t frames);
uint32_t i2s_out_free_frames(void);
i2s_out_stats_t i2s_out_stats(void);
void i2s_out_flush(void);
/* Pause discards queued PCM on the pause edge; clocks continue with silence.
 * Resume therefore never replays samples from before the pause. */
void i2s_out_pause(bool paused);
#endif
