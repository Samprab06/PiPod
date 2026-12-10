#include "tlv320dac3100.h"
#include PIPOD_PINS_HEADER
#include "hardware/i2c.h"
#include "pico/stdlib.h"
#include <stdio.h>
#define ADDRESS 0x18
#define I2C_TIMEOUT_US 3000u
/* SLAS671C §6.3.4: PLL_CLK is typically available 10 ms after P0 R5 D7=1.
 * §6.3.10.14 step 4 / Table 6-101: P1 R33=0x4E gives a 15.3 ms driver
 * power-on time plus a 3.9 ms ramp; wait for that after powering outputs
 * before releasing the digital mute. */
#define PLL_LOCK_US      10000u
#define DRIVER_SETTLE_US 30000u
#define OUTPUT_SETTLE_US 20000u
#define SPK_GAIN_6_DB     0x00
#define SPK_UNMUTE        0x04
/* TI SLAS671C §6.3.11/6.3.11.1, Tables 6-27/6-28 and PLL register
 * Tables 6-41..44. PLL = BCLK*R*(J+D/10000)/P, fs=PLL/NDAC/MDAC/DOSR.
 * P=1,D=0 throughout. Integer PLL permits R>1; 4<=R*J<=259.
 * BCLK >=512kHz, PLL 80..110MHz, DAC_CLK<=49.152MHz;
 * 2.8MHz < fs*DOSR < 6.2MHz, MDAC*DOSR/32>=RC (PRB_P1 RC=8).
 * fs     BCLK       P R J D NDAC MDAC DOSR PLL MHz  MOD MHz
 *  8000   512000    1 3 56 0  7    4   384  86.016   3.072
 * 16000  1024000    1 3 30 0  5    6   192  92.160   3.072
 * 22050  1411200    1 1 60 0  6    5   128  84.672   2.8224
 * 24000  1536000    1 1 56 0  7    4   128  86.016   3.072
 * 32000  2048000    1 1 40 0  5    4   128  81.920   4.096
 * 44100  2822400    1 1 32 0  8    2   128  90.3168  5.6448
 * 48000  3072000    1 1 32 0  8    2   128  98.304   6.144
 * Fractional PIO clock error scales BCLK, PLL and fs together. */
static const struct { uint32_t fs; uint16_t dosr; uint8_t r,j,n,m; } rates[] = {
    {8000,384,3,56,7,4}, {16000,192,3,30,5,6}, {22050,128,1,60,6,5},
    {24000,128,1,56,7,4}, {32000,128,1,40,5,4},
    {44100,128,1,32,8,2}, {48000,128,1,32,8,2}
};
static bool ready, desired_mute = true;
static tlv_output_fault_t fault;
static uint8_t volume = 60, page = 255, mute_reg = 255;
static tlv_output_t output = TLV_OUT_SPEAKER;
static uint64_t settle_until;
static uint64_t dac_ready_at;
static uint64_t driver_ready_at;
static bool dac_power_pending;
static bool select_page(uint8_t p) {
    if (page == p) return true;
    uint8_t select[] = {0,p};
    if (i2c_write_timeout_us(i2c0, ADDRESS, select, 2, false, I2C_TIMEOUT_US) != 2)
        return false;
    page = p;
    return true;
}

static bool write_reg(uint8_t p, uint8_t reg, uint8_t val) {
    if (fault == TLV_OUTPUT_I2C_ERROR) return false;
    uint8_t data[] = {reg,val};
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (select_page(p) &&
            i2c_write_timeout_us(i2c0, ADDRESS, data, 2, false, I2C_TIMEOUT_US) == 2)
            return true;
        page = 255;
    }
    fault = TLV_OUTPUT_I2C_ERROR;
    printf("[audio] DAC I2C write failed at page %u register %u\n",
           (unsigned)p, (unsigned)reg);
    return false;
}
static bool read_reg(uint8_t p, uint8_t reg, uint8_t *val) {
    if (fault == TLV_OUTPUT_I2C_ERROR) return false;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (select_page(p) &&
            i2c_write_timeout_us(i2c0, ADDRESS, &reg, 1, true, I2C_TIMEOUT_US) == 1 &&
            i2c_read_timeout_us(i2c0, ADDRESS, val, 1, false, I2C_TIMEOUT_US) == 1)
            return true;
        page = 255;
    }
    return false;
}
bool tlv_output_settled(void) {
    return fault == TLV_OUTPUT_OK && !dac_power_pending && time_us_64() >= settle_until;
}
tlv_output_fault_t tlv_output_fault(void) { return fault; }

static void update_mute(void) {
    uint8_t v = desired_mute || !volume || !tlv_output_settled() ? 0x0C : 0;
    if (ready && mute_reg != v) { if (write_reg(0,64,v)) mute_reg = v; }
}
void tlv_soft_mute(bool mute) { desired_mute = mute; update_mute(); }
void tlv_service(void) {
    if (fault != TLV_OUTPUT_OK) return;
    const uint64_t now = time_us_64();
    if (dac_power_pending && now >= dac_ready_at && now >= driver_ready_at) {
        if (output == TLV_OUT_SPEAKER) {
            uint8_t speaker;
            if (!read_reg(1,32,&speaker)) {
                puts("[audio] could not read speaker power status");
                fault = TLV_OUTPUT_I2C_ERROR;
                return;
            }
            if ((speaker & 0x81) != 0x80) {
                if (!write_reg(1,32,0x06)) return;
                printf("[audio] speaker power fault 0x%02X, amplifier disabled\n",
                       (unsigned)speaker);
                fault = TLV_OUTPUT_SPEAKER_ERROR;
                dac_power_pending = false;
                return;
            }
        }
        if (!write_reg(0,63,output == TLV_OUT_SPEAKER ? 0xFC : 0xD4)) return;
        settle_until = time_us_64() + OUTPUT_SETTLE_US;
        dac_power_pending = false;
    }
    update_mute();
}
void tlv_set_volume(uint8_t v) {
    if (v > 100) v = 100;
    volume = v;
    /* Quadratic attenuation curve: -63dB near zero, -10dB at 60, 0dB at
     * 100. Signed DAC volume in 0.5dB steps. Zero additionally soft-mutes. */
    int attenuation = (126*(100-v)*(100-v)+5000)/10000;
    write_reg(0,65,(uint8_t)(-attenuation));
    write_reg(0,66,(uint8_t)(-attenuation));
    update_mute();
}
bool tlv_set_rate(uint32_t fs) {
    if (fault != TLV_OUTPUT_OK) return false;
    unsigned i;
    for (i=0; i<sizeof(rates)/sizeof(rates[0]); ++i) if (rates[i].fs == fs) break;
    if (i == sizeof(rates)/sizeof(rates[0])) {
        printf("[audio] unsupported sample rate %lu Hz\n", (unsigned long)fs); return false;
    }
    /* Keep the digital mute asserted across the PLL lock and the subsequent
     * output power-up; tlv_service extends it once the DACs are powered. */
    dac_power_pending = true;
    update_mute();
    write_reg(0,63,0x14); /* power down DACs before clock tree changes */
    write_reg(0,11,0); write_reg(0,12,0); write_reg(0,5,0x11);
    write_reg(0,4,0x07); /* BCLK -> PLL, PLL -> CODEC_CLKIN; no MCLK */
    write_reg(0,6,rates[i].j); write_reg(0,7,0); write_reg(0,8,0);
    write_reg(0,13,(uint8_t)(rates[i].dosr >> 8));
    write_reg(0,14,(uint8_t)rates[i].dosr);
    write_reg(0,5,(uint8_t)(0x90 | rates[i].r));
    /* SLAS671C §6.3.4: time the lock from the actual PLL power-up write. */
    dac_ready_at = time_us_64()+PLL_LOCK_US;
    write_reg(0,11,(uint8_t)(0x80 | rates[i].n));
    write_reg(0,12,(uint8_t)(0x80 | rates[i].m));
    return fault == TLV_OUTPUT_OK;
}
bool tlv_set_output(tlv_output_t out) {
    if (fault == TLV_OUTPUT_I2C_ERROR ||
        (out == TLV_OUT_SPEAKER && fault == TLV_OUTPUT_SPEAKER_ERROR) ||
        (out != TLV_OUT_HEADPHONES && out != TLV_OUT_SPEAKER)) return false;
    fault = TLV_OUTPUT_OK;
    /* SLAS671C §6.3.10.14: switch and settle the output driver before
     * powering the DAC channels and releasing digital mute in tlv_service(). */
    dac_power_pending = true;
    update_mute();
    write_reg(0,63,out == TLV_OUT_SPEAKER ? 0x3C : 0x14); /* DAC channels off */
    write_reg(1,40,0x02); write_reg(1,41,0x02); write_reg(1,42,SPK_GAIN_6_DB);
    /* SLAS671C Table 6-99: P1 R31 D2 must be written 1; D4-D3=10 selects
     * AVDD/2 (1.65 V) common mode with a 3.3 V AVDD. */
    write_reg(1,31,0x14); write_reg(1,32,0x06);
    write_reg(1,35,0x44); /* LDAC->left mixer, RDAC->right mixer */
    if (out == TLV_OUT_HEADPHONES) {
        write_reg(1,40,0x06); write_reg(1,41,0x06);
        write_reg(1,31,0xD4); /* HP drivers up, AVDD/2 CM, D2=1 */
    } else {
        /* DAC digital (L+R)/2 -> left mixer -> mono class D. */
        write_reg(1,42,SPK_GAIN_6_DB | SPK_UNMUTE);
        write_reg(1,32,0x86);
    }
    driver_ready_at = time_us_64() + DRIVER_SETTLE_US;
    output = out; return fault == TLV_OUTPUT_OK;
}
bool tlv_headphones_present(bool *present) {
    uint8_t status;
    /* §6.3.10.5/Table 6-79: R67[6:5] is the live headset type. */
    if (!ready || !read_reg(0,67,&status)) return false;
    *present = (status & 0x20) != 0; /* 01 or 11 in D6:D5 */
    return true;
}
void tlv_print_i2c_probe(void) {
    const bool sda = gpio_get(PIPOD_PIN_DAC_SDA);
    const bool scl = gpio_get(PIPOD_PIN_DAC_SCL);
    const bool reset = gpio_get(PIPOD_PIN_DAC_RST);
    /* Register 0 is the page selector on every page. Set the read pointer
     * without changing the page or enabling either output. */
    const uint8_t reg = 0;
    uint8_t value = 0;
    const int index = i2c_write_timeout_us(i2c0, ADDRESS, &reg, 1, true, I2C_TIMEOUT_US);
    const int read = index == 1 ? i2c_read_timeout_us(i2c0, ADDRESS, &value, 1, false, I2C_TIMEOUT_US) : 0;
    printf("[dac probe] RST %u SDA %u SCL %u; 0x%02X index %d read %d page %u; codec fault %u\n",
           (unsigned)reset, (unsigned)sda, (unsigned)scl, (unsigned)ADDRESS, index, read,
           (unsigned)value, (unsigned)fault);
}
bool tlv_init(void) {
    /* The breakout uses 10 kOhm pull-ups. Standard mode tolerates the slower
     * rise times of jumper wires and breadboard capacitance. */
    i2c_init(i2c0,100000);
    gpio_set_function(PIPOD_PIN_DAC_SDA,GPIO_FUNC_I2C);
    gpio_set_function(PIPOD_PIN_DAC_SCL,GPIO_FUNC_I2C);
    /* Replace the RP2350 pad reset pull-downs on the open-drain bus. The
     * breakout's external 10 kOhm pull-ups still provide the main pull-up. */
    gpio_pull_up(PIPOD_PIN_DAC_SDA);
    gpio_pull_up(PIPOD_PIN_DAC_SCL);
    gpio_init(PIPOD_PIN_DAC_RST); gpio_set_dir(PIPOD_PIN_DAC_RST,GPIO_OUT);
    gpio_put(PIPOD_PIN_DAC_RST,0); sleep_ms(2);
    gpio_put(PIPOD_PIN_DAC_RST,1); sleep_ms(2);
    fault = TLV_OUTPUT_OK; page = 255;
    if (!write_reg(0,1,1)) return false;
    sleep_ms(2); page = 255; /* SLAS671C §6.3.3: >=1 ms internal init after reset */
    /* SLAS671C §6.3.10.5 / Table 6-79 note 1 / Table 6-118: headset debounce,
     * depop and interrupt timers use the internal 8.2 MHz oscillator. The
     * power-on default selects MCLK for these timers, and MCLK is not wired. */
    write_reg(3,16,0x00);
    write_reg(0,27,0x30); /* I2S slave, 32-bit word, Philips 1-bit delay */
    write_reg(0,28,0); write_reg(0,60,1); /* PRB_P1 */
    write_reg(0,64,0x0C); mute_reg = 0x0C;
    write_reg(1,33,0x4E); /* HP depop ramp */
    write_reg(1,34,0x50); /* 19.8 ms speaker power-up wait */
    write_reg(1,36,0x80); write_reg(1,37,0x80); write_reg(1,38,0x80);
    write_reg(0,116,0); /* VOL/MICDET pin volume control off (Table 6-93) */
    write_reg(1,46,0x0B); /* MICBIAS enabled even without jack */
    write_reg(0,67,0x8C); /* enable; 128ms insertion debounce */
    ready = fault == TLV_OUTPUT_OK;
    tlv_set_volume(volume);
    return ready && tlv_set_rate(48000) && tlv_set_output(TLV_OUT_SPEAKER);
}
