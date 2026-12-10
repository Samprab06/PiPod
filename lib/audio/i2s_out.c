#include "i2s_out.h"
#include "wav.h"
#include PIPOD_PINS_HEADER
#include "i2s_out.pio.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/sync.h"
#include <string.h>
#define BLOCK 512u
#if PIPOD_PICO_RECOVERY
#define BUFFERS 8u
#else
#define BUFFERS 4u
#endif
static uint32_t pcm[BUFFERS][BLOCK*2];
static uint16_t lengths[BUFFERS];
static const uint32_t silence[BLOCK*2];
static volatile uint32_t head, tail, underruns;
static uint32_t completed_frames, active_frames;
static uint32_t fifo_stalls;
static volatile bool paused = true;
static bool active_pcm, ready;
static uint32_t rate = 48000;
static PIO pio = pio0;
static int sm, dma;
static uint program_offset;
static void start_dma(void) {
    active_pcm = !paused && tail != head;
    if (!active_pcm && !paused) ++underruns;
    dma_channel_set_read_addr((uint)dma, active_pcm ? pcm[tail%BUFFERS] : silence, false);
    active_frames = active_pcm ? lengths[tail%BUFFERS] : BLOCK;
    dma_channel_set_trans_count((uint)dma, active_frames * 2u, true);
}
static void dma_irq(void) {
    if (!(dma_hw->ints1 & (1u << dma))) return;
    dma_hw->ints1 = 1u << dma;
    const uint32_t stalled = 1u << (PIO_FDEBUG_TXSTALL_LSB + sm);
    if (pio->fdebug & stalled) {
        pio->fdebug = stalled;
        ++fifo_stalls;
    }
    completed_frames += active_frames;
    if (active_pcm) ++tail;
    start_dma();
}
bool i2s_out_init(void) {
    _Static_assert(PIPOD_PIN_DAC_I2S_BCLK == PIPOD_PIN_DAC_I2S_WCLK+1,
                   "I2S side-set pins must be consecutive");
    sm = pio_claim_unused_sm(pio, true);
    program_offset = pio_add_program(pio, &i2s_out_program);
    pio_gpio_init(pio, PIPOD_PIN_DAC_I2S_DIN);
    pio_gpio_init(pio, PIPOD_PIN_DAC_I2S_WCLK);
    pio_gpio_init(pio, PIPOD_PIN_DAC_I2S_BCLK);
    pio_sm_set_consecutive_pindirs(pio, sm, PIPOD_PIN_DAC_I2S_DIN, 3, true);
    pio_sm_config c = i2s_out_program_get_default_config(program_offset);
    sm_config_set_out_pins(&c, PIPOD_PIN_DAC_I2S_DIN, 1);
    sm_config_set_sideset_pins(&c, PIPOD_PIN_DAC_I2S_WCLK);
    sm_config_set_out_shift(&c, false, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&c, (float)clock_get_hz(clk_sys)/(128.0f*rate));
    pio_sm_init(pio, sm, program_offset, &c);
    dma = dma_claim_unused_channel(true);
    dma_channel_config dc = dma_channel_get_default_config((uint)dma);
    channel_config_set_transfer_data_size(&dc, DMA_SIZE_32);
    channel_config_set_read_increment(&dc, true);
    channel_config_set_write_increment(&dc, false);
#if PIPOD_PICO_RECOVERY
    channel_config_set_high_priority(&dc, true);
#endif
    channel_config_set_dreq(&dc, pio_get_dreq(pio, sm, true));
    dma_channel_configure((uint)dma, &dc, &pio->txf[sm], silence, BLOCK*2, false);
    irq_add_shared_handler(DMA_IRQ_1, dma_irq, PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    dma_channel_set_irq1_enabled((uint)dma, true);
#if PIPOD_PICO_RECOVERY
    irq_set_priority(DMA_IRQ_1, PICO_DEFAULT_IRQ_PRIORITY / 2);
#endif
    irq_set_enabled(DMA_IRQ_1, true);
    ready = true;
    start_dma();
    pio_sm_set_enabled(pio, sm, true);
    return true;
}
void i2s_out_flush(void) {
    if (!ready) return;
    uint32_t ints = save_and_disable_interrupts();
    dma_channel_set_irq1_enabled((uint)dma, false);
    dma_channel_abort((uint)dma);
    dma_hw->ints1 = 1u << dma;
    pio_sm_set_enabled(pio, sm, false);
    pio_sm_clear_fifos(pio, sm);
    pio->fdebug = 1u << (PIO_FDEBUG_TXSTALL_LSB + sm);
    pio_sm_restart(pio, sm);
    pio_sm_exec(pio, sm, pio_encode_jmp(program_offset));
    head = tail = 0;
    start_dma();
    dma_channel_set_irq1_enabled((uint)dma, true);
    pio_sm_set_enabled(pio, sm, true);
    restore_interrupts(ints);
}
bool i2s_out_set_rate(uint32_t r) {
    if (!ready || !audio_rate_supported(r)) return false;
    rate = r;
    i2s_out_flush();
    pio_sm_set_clkdiv(pio, sm, (float)clock_get_hz(clk_sys)/(128.0f*r));
    return true;
}
void i2s_out_pause(bool p) {
    if (p && !paused) {
        /* Discard the ring on the pause edge. Otherwise the queued PCM from
         * before the pause would be replayed on resume (stale audio). The
         * player drops its partial decode quantum too. */
        paused = true;
        i2s_out_flush();
    } else {
        paused = p;
    }
}
uint32_t i2s_out_free_frames(void) { return (BUFFERS-(head-tail))*BLOCK; }
uint32_t i2s_out_write(const int16_t *in, uint32_t n) {
    /* Publish independently sized blocks; no padding between MP3 frames. */
    uint32_t accepted = 0;
    while (n && head-tail < BUFFERS) {
        uint32_t count = n < BLOCK ? n : BLOCK;
        uint32_t *out = pcm[head%BUFFERS];
        for (uint32_t i=0; i<count*2; ++i) out[i] = (uint32_t)(uint16_t)in[i] << 16;
        lengths[head%BUFFERS] = (uint16_t)count;
        __dmb(); ++head;
        in += count*2; n -= count; accepted += count;
    }
    return accepted;
}
i2s_out_stats_t i2s_out_stats(void) {
    uint32_t ints = save_and_disable_interrupts();
    uint32_t queued = 0;
    for (uint32_t i=tail; i!=head; ++i) queued += lengths[i%BUFFERS];
    i2s_out_stats_t stats = {underruns, queued, rate, completed_frames, fifo_stalls};
    restore_interrupts(ints);
    return stats;
}
