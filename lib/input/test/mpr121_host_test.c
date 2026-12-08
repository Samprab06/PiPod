#include "input_mpr121.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t regs[256], chip_address = 0x5A;
static uint64_t clock_us;
static bool irq_low, bad_defaults;
static int fault, reads, resets, events;
static uint16_t callback_mask;
static uint8_t written_reg[128], written_value[128];
static size_t writes;

int input_mpr121_host_read(uint8_t address, uint8_t reg, uint8_t *data, size_t n) {
    ++reads;
    if (fault) return fault;
    if (address != chip_address) return -1;
    memcpy(data, regs + reg, n);
    return (int)n;
}
int input_mpr121_host_write(uint8_t address, uint8_t reg, uint8_t value) {
    if (fault) return fault;
    if (address != chip_address) return -1;
    assert(writes < sizeof(written_reg));
    written_reg[writes] = reg;
    written_value[writes++] = value;
    if (reg == 0x80 && value == 0x63) {
        ++resets;
        memset(regs, 0, sizeof(regs));
        regs[0x5D] = bad_defaults ? 0 : 0x24;
    } else {
        /* All configuration writes must happen in stop mode. */
        assert(reg == 0x5E || regs[0x5E] == 0);
        regs[reg] = value;
    }
    return 2;
}
uint64_t input_mpr121_host_now_us(void) { return clock_us; }
bool input_mpr121_host_irq_low(void) { return irq_low; }
static void event(uint8_t electrode, bool pressed, void *user) {
    assert(user == &regs);
    ++events;
    if (pressed) callback_mask |= (uint16_t)(1u << electrode);
    else callback_mask &= (uint16_t)~(1u << electrode);
    /* The entire new mask is published before the first edge callback. */
    assert(((input_mpr121_touched_mask() >> electrode) & 1u) == pressed);
}
static void status(uint16_t value) {
    regs[0] = (uint8_t)value;
    regs[1] = (uint8_t)(value >> 8);
}
static input_mpr121_config_t config(void) {
    input_mpr121_config_t cfg;
    input_mpr121_default_config(&cfg);
    assert(cfg.i2c_baud == 400000 && cfg.electrode_count == 12);
    assert(cfg.touch_threshold == 12 && cfg.release_threshold == 6);
    cfg.sda_gpio = 6; cfg.scl_gpio = 7; cfg.irq_gpio = 12;
    cfg.event_cb = event; cfg.event_user = &regs;
    return cfg;
}
int main(void) {
    input_mpr121_edges_t e = input_mpr121_decode_status(0x801, 0x7002, 12);
    assert(e.touched == 2 && e.pressed == 2 && e.released == 0x801);
    e = input_mpr121_decode_status(3, 0xFFFF, 12);
    assert(e.over_current && e.touched == 3 && !e.pressed && !e.released);
    e = input_mpr121_decode_status(0, 0x7FFF, 3);
    assert(e.touched == 7);
    e = input_mpr121_decode_status(1, 0xFFFF, 0);
    assert(e.touched == 0);
    puts("PASS pure decode: press/release, reserved/proximity bits, count, OVC");

    input_mpr121_config_t cfg = config();
    chip_address = 0x5C;
    assert(input_mpr121_init(&cfg));
    assert(input_mpr121_found_address() == 0x5C && input_mpr121_present());
    assert(input_mpr121_last_i2c_error() == 0);
    assert(written_reg[0] == 0x80 && written_value[0] == 0x63);
    assert(written_reg[1] == 0x5E && written_value[1] == 0);
    assert(written_reg[writes-1] == 0x5E && written_value[writes-1] == 0x8C);
    const uint8_t filters[] = {1,1,0,0,1,1,255,2,0,0,0};
    assert(!memcmp(regs + 0x2B, filters, sizeof(filters)));
    for (unsigned i = 0; i < 12; ++i)
        assert(regs[0x41+2*i] == 12 && regs[0x42+2*i] == 6);
    assert(regs[0x5B] == 0 && regs[0x5C] == 0x10 && regs[0x5D] == 0x20);
    assert(regs[0x7B] == 0x0B && regs[0x7C] == 0);
    assert(regs[0x7D] == 201 && regs[0x7E] == 131 && regs[0x7F] == 181);
    puts("PASS auto probe and complete stop/configure/run register sequence");

    uint16_t deltas[12];
    regs[0x04] = 0xF0; regs[0x05] = 0xFD; regs[0x1E] = 128;
    regs[0x07] = 3; regs[0x1F] = 128;
    regs[0x29] = 42;
    int sample_reads = reads;
    assert(input_mpr121_read_deltas(deltas) && reads == sample_reads + 2);
    assert(deltas[0] == 16 && deltas[1] == 0 && deltas[11] == 168);
    fault = -1;
    assert(!input_mpr121_read_deltas(deltas) && deltas[0] == 16);
    fault = 0;
    puts("PASS burst electrode deltas, clamping and failed reads");

    status(0x801);
    int before = reads;
    input_mpr121_poll(); assert(reads == before);
    clock_us += 19999; input_mpr121_poll(); assert(reads == before);
    ++clock_us; input_mpr121_poll();
    assert(input_mpr121_touched_mask() == 0x801 && events == 2);
    input_mpr121_poll(); assert(events == 2);
    irq_low = true; status(1); input_mpr121_poll();
    assert(events == 3 && callback_mask == 1);
    input_mpr121_poll(); assert(events == 3);
    status(0); input_mpr121_poll(); assert(events == 4 && !callback_mask);
    puts("PASS IRQ/fallback timing, simultaneous edges, no duplicate callbacks");

    uint16_t value = 1234;
    regs[4] = 0xAB; regs[5] = 0xFE; regs[0x1E] = 200;
    assert(input_mpr121_filtered_data(0, &value) && value == 0x2AB);
    assert(input_mpr121_baseline(0, &value) && value == 800);
    regs[0x1A] = 42; regs[0x1B] = 1; regs[0x29] = 88;
    assert(input_mpr121_filtered_data(11, &value) && value == 298);
    assert(input_mpr121_baseline(11, &value) && value == 352);
    assert(!input_mpr121_baseline(12, &value));
    assert(!input_mpr121_filtered_data(0, NULL));
    fault = -2; status(1); input_mpr121_poll();
    assert(input_mpr121_last_i2c_error() == -2 && !input_mpr121_touched_mask());
    assert(!input_mpr121_filtered_data(0, &value) && value == 352);
    fault = 1; assert(!input_mpr121_filtered_data(0, &value));
    assert(input_mpr121_last_i2c_error() == -102);
    fault = 0;
    puts("PASS diagnostics scaling/bounds and failed/short transfer preserves state");

    status(1); input_mpr121_poll(); assert(callback_mask == 1);
    int old_resets = resets;
    writes = 0; status(0x8001); input_mpr121_poll();
    assert(resets == old_resets + 1 && input_mpr121_present());
    assert(!callback_mask && !input_mpr121_touched_mask() && regs[0x5E] == 0x8C);
    puts("PASS over-current releases held electrodes and reinitialises");

    writes = 0; cfg.address = chip_address; cfg.i2c_baud = 100000;
    cfg.electrode_count = 3; cfg.touch_threshold = 20; cfg.release_threshold = 10;
    assert(input_mpr121_init(&cfg));
    assert(regs[0x5E] == 0x83 && regs[0x41] == 20 && regs[0x42] == 10);
    status(0x0FFF); input_mpr121_poll(); assert(input_mpr121_touched_mask() == 7);
    writes = 0; cfg.poll_interval_us = 5000;
    assert(input_mpr121_init(&cfg));
    irq_low = false; status(1); before = reads;
    clock_us += 4999; input_mpr121_poll(); assert(reads == before);
    ++clock_us; input_mpr121_poll();
    assert(input_mpr121_touched_mask() == 1 && reads == before + 1);
    puts("PASS configurable 200 Hz fallback polling");
    writes = 0; bad_defaults = true;
    assert(!input_mpr121_init(&cfg) && !input_mpr121_present());
    assert(input_mpr121_last_i2c_error() == -101);
    bad_defaults = false; fault = -2;
    assert(!input_mpr121_init(&cfg) && input_mpr121_found_address() == 0);
    cfg.address = 0; assert(!input_mpr121_init(&cfg));
    fault = 0; cfg.electrode_count = 13;
    assert(!input_mpr121_init(&cfg) && input_mpr121_last_i2c_error() == -100);
    puts("PASS explicit address, 100kHz, custom thresholds/count, absent/bad chip/config");
    puts("mpr121_host_test: ALL PASS");
    return 0;
}
