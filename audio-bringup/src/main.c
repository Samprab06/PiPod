#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "hardware/clocks.h"
#include "hardware/i2c.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/pio_instructions.h"
#include "pico/stdlib.h"

#include "i2s_tx.pio.h"

// Audio pins. RP2350 Section 9.4, Table 677, PDF p. 541.
// RESET assignment: PiPod Audio design, p. 6.
#define DAC_I2C i2c0
#define DAC_SDA_PIN 16
#define DAC_SCL_PIN 17
#define DAC_I2S_DATA_PIN 18
#define DAC_I2S_WCLK_PIN 19
#define DAC_I2S_BCLK_PIN 20
#define DAC_RESET_PIN 21

#define AUDIO_PIO pio0
#define AUDIO_PIO_SM 0
#define AUDIO_SAMPLE_RATE 48000
#define TEST_TONE_LENGTH 48

// DAC I2C address. TI Section 6.3.13.3.1, p. 63.
#define DAC_I2C_ADDRESS 0x18

// DAC registers used by this test.
#define DAC_PAGE_REGISTER 0x00
#define DAC_CLOCK_MUX_REGISTER 0x04
#define DAC_PLL_P_R_REGISTER 0x05
#define DAC_PLL_J_REGISTER 0x06
#define DAC_PLL_D_MSB_REGISTER 0x07
#define DAC_PLL_D_LSB_REGISTER 0x08
#define DAC_NDAC_REGISTER 0x0b
#define DAC_MDAC_REGISTER 0x0c
#define DAC_DOSR_MSB_REGISTER 0x0d
#define DAC_DOSR_LSB_REGISTER 0x0e
#define DAC_INTERFACE_REGISTER 0x1b
#define DAC_POWER_STATUS_REGISTER 0x25
#define DAC_PROCESSING_BLOCK_REGISTER 0x3c
#define DAC_DATA_PATH_REGISTER 0x3f
#define DAC_VOLUME_CONTROL_REGISTER 0x40
#define DAC_LEFT_VOLUME_REGISTER 0x41
#define DAC_RIGHT_VOLUME_REGISTER 0x42

#define DAC_HEADPHONE_POWER_REGISTER 0x1f
#define DAC_OUTPUT_ROUTING_REGISTER 0x23
#define DAC_LEFT_ANALOG_VOLUME_REGISTER 0x24
#define DAC_RIGHT_ANALOG_VOLUME_REGISTER 0x25
#define DAC_LEFT_HEADPHONE_DRIVER_REGISTER 0x28
#define DAC_RIGHT_HEADPHONE_DRIVER_REGISTER 0x29

// Quiet 1-kHz sine wave at a 48-kHz sample rate.
static const int16_t test_tone[TEST_TONE_LENGTH] = {
    0, 1069, 2120, 3135, 4096, 4987, 5793, 6499,
    7094, 7568, 7913, 8122, 8192, 8122, 7913, 7568,
    7094, 6499, 5793, 4987, 4096, 3135, 2120, 1069,
    0, -1069, -2120, -3135, -4096, -4987, -5793, -6499,
    -7094, -7568, -7913, -8122, -8192, -8122, -7913, -7568,
    -7094, -6499, -5793, -4987, -4096, -3135, -2120, -1069,
};

static volatile bool send_test_tone = false;
static volatile int test_tone_index = 0;

// Reset the DAC and wait for initialization.
static void dac_reset(void) {
    gpio_init(DAC_RESET_PIN);
    gpio_put(DAC_RESET_PIN, 0);
    gpio_set_dir(DAC_RESET_PIN, GPIO_OUT);

    // RESET timing. TI Sections 6.3.2-6.3.3, p. 20.
    sleep_ms(1);
    gpio_put(DAC_RESET_PIN, 1);
    sleep_ms(2);
}

// Initialize I2C0 at 100 kHz.
static uint dac_i2c_init(void) {
    // Standard-mode I2C. TI Section 4.11, p. 11.
    uint actual_baudrate = i2c_init(DAC_I2C, 100000);

    gpio_set_function(DAC_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(DAC_SCL_PIN, GPIO_FUNC_I2C);

    // I2C pad pull-ups. RP2350 Section 12.2.1.3, PDF p. 893.
    gpio_pull_up(DAC_SDA_PIN);
    gpio_pull_up(DAC_SCL_PIN);
    return actual_baudrate;
}

// Write one DAC register.
static bool dac_write_register(uint8_t register_address, uint8_t value) {
    // I2C register write. TI Figure 6-34, p. 64.
    uint8_t data[2] = {register_address, value};
    int count = i2c_write_blocking(DAC_I2C, DAC_I2C_ADDRESS,
                                   data, 2, false);
    return count == 2;
}

// Read one DAC register.
static bool dac_read_register(uint8_t register_address, uint8_t *value) {
    // I2C register read. TI Figure 6-35, p. 64.
    int count = i2c_write_blocking(DAC_I2C, DAC_I2C_ADDRESS,
                                   &register_address, 1, true);
    if (count != 1) {
        return false;
    }

    count = i2c_read_blocking(DAC_I2C, DAC_I2C_ADDRESS,
                              value, 1, false);
    return count == 1;
}

// Check that the DAC responds over I2C.
static bool dac_test_communication(void) {
    // Page-control register. TI Table 6-31, p. 65.
    uint8_t page = 0;

    if (!dac_write_register(DAC_PAGE_REGISTER, 0x01)) {
        return false;
    }
    if (!dac_read_register(DAC_PAGE_REGISTER, &page)) {
        return false;
    }
    if (page != 0x01) {
        return false;
    }
    if (!dac_write_register(DAC_PAGE_REGISTER, 0x00)) {
        return false;
    }
    return true;
}

// Configure DAC clocks, I2S, routing, and safe starting volumes.
static bool dac_configure(void) {
    // Clock equations. TI Sections 6.3.10.14 and 6.3.11.1, pp. 47-49, 54-56.
    // PLL = 1.536-MHz BCLK * R=2 * J=32 / P=1 = 98.304 MHz.
    // DAC_fS = 98.304 MHz / (NDAC=8 * MDAC=2 * DOSR=128) = 48 kHz.
    if (!dac_write_register(DAC_PAGE_REGISTER, 0x00)) {
        return false;
    }

    // BCLK -> PLL -> CODEC clock; P=1, R=2, J=32, D=0.
    // TI Tables 6-35 through 6-39, p. 66.
    if (!dac_write_register(DAC_CLOCK_MUX_REGISTER, 0x07)) {
        return false;
    }
    if (!dac_write_register(DAC_PLL_P_R_REGISTER, 0x12)) {
        return false;
    }
    if (!dac_write_register(DAC_PLL_J_REGISTER, 0x20)) {
        return false;
    }
    // Register 8 must follow register 7. TI Table 6-39, p. 66.
    if (!dac_write_register(DAC_PLL_D_MSB_REGISTER, 0x00)) {
        return false;
    }
    if (!dac_write_register(DAC_PLL_D_LSB_REGISTER, 0x00)) {
        return false;
    }

    // NDAC=8, MDAC=2, DOSR=128; dividers stay off.
    // TI Tables 6-41 through 6-44, p. 67.
    if (!dac_write_register(DAC_NDAC_REGISTER, 0x08)) {
        return false;
    }
    if (!dac_write_register(DAC_MDAC_REGISTER, 0x02)) {
        return false;
    }
    if (!dac_write_register(DAC_DOSR_MSB_REGISTER, 0x00)) {
        return false;
    }
    if (!dac_write_register(DAC_DOSR_LSB_REGISTER, 0x80)) {
        return false;
    }

    // I2S, 16-bit, BCLK/WCLK inputs. TI Table 6-48, p. 68.
    if (!dac_write_register(DAC_INTERFACE_REGISTER, 0x00)) {
        return false;
    }

    // PRB_P1, RC=8. TI Table 6-73, p. 74; Table 6-11, pp. 25-26.
    if (!dac_write_register(DAC_PROCESSING_BLOCK_REGISTER, 0x01)) {
        return false;
    }

    // Stereo routing, DACs off, muted, -22 dB.
    // TI Tables 6-75 through 6-78, pp. 75-76.
    if (!dac_write_register(DAC_DATA_PATH_REGISTER, 0x14)) {
        return false;
    }
    if (!dac_write_register(DAC_VOLUME_CONTROL_REGISTER, 0x0c)) {
        return false;
    }
    if (!dac_write_register(DAC_LEFT_VOLUME_REGISTER, 0xd4)) {
        return false;
    }
    if (!dac_write_register(DAC_RIGHT_VOLUME_REGISTER, 0xd4)) {
        return false;
    }

    if (!dac_write_register(DAC_PAGE_REGISTER, 0x01)) {
        return false;
    }

    // Headphones off, 1.35-V common mode, D2=1. TI Table 6-99, p. 81.
    if (!dac_write_register(DAC_HEADPHONE_POWER_REGISTER, 0x04)) {
        return false;
    }

    // Route DAC_L/R to headphones at -9 dB.
    // TI Tables 6-103 through 6-105, pp. 82-83; Table 6-24, p. 45.
    if (!dac_write_register(DAC_OUTPUT_ROUTING_REGISTER, 0x44)) {
        return false;
    }
    if (!dac_write_register(DAC_LEFT_ANALOG_VOLUME_REGISTER, 0x92)) {
        return false;
    }
    if (!dac_write_register(DAC_RIGHT_ANALOG_VOLUME_REGISTER, 0x92)) {
        return false;
    }

    // Headphone drivers muted at 0 dB, D1=1.
    // TI Tables 6-108 and 6-109, pp. 83-84.
    if (!dac_write_register(DAC_LEFT_HEADPHONE_DRIVER_REGISTER, 0x02)) {
        return false;
    }
    if (!dac_write_register(DAC_RIGHT_HEADPHONE_DRIVER_REGISTER, 0x02)) {
        return false;
    }

    return dac_write_register(DAC_PAGE_REGISTER, 0x00);
}

static uint32_t make_stereo_frame(int16_t sample) {
    uint16_t sample_bits = (uint16_t)sample;
    uint32_t frame = (uint32_t)sample_bits << 16;
    return frame | sample_bits;
}

// Keep the PIO TX FIFO filled with silence or test-tone samples.
static void pio0_irq0_handler(void) {
    // SM0 TX-not-full interrupt. RP2350 Tables 1071-1072, PDF pp. 867-868.
    while (!pio_sm_is_tx_fifo_full(AUDIO_PIO, AUDIO_PIO_SM)) {
        int16_t sample = 0;

        if (send_test_tone) {
            sample = test_tone[test_tone_index];
            test_tone_index++;
            if (test_tone_index == TEST_TONE_LENGTH) {
                test_tone_index = 0;
            }
        }

        pio_sm_put(AUDIO_PIO, AUDIO_PIO_SM, make_stereo_frame(sample));
    }
}

// Configure PIO0 for continuous 16-bit stereo I2S output.
static void i2s_start(void) {
    // PIO timing and side-set. RP2350 Sections 11.2.2 and 11.5.1,
    // PDF pp. 795 and 815.
    // 48 kHz * 32 BCLK/frame * 2 instructions/BCLK = 3.072 MHz.
    float instruction_rate = AUDIO_SAMPLE_RATE * 64.0f;
    float clock_divider = (float)clock_get_hz(clk_sys) / instruction_rate;
    uint program_offset = pio_add_program(AUDIO_PIO, &i2s_stream_program);

    pio_sm_config config =
        i2s_stream_program_get_default_config(program_offset);
    sm_config_set_out_pins(&config, DAC_I2S_DATA_PIN, 1);
    sm_config_set_sideset_pins(&config, DAC_I2S_WCLK_PIN);

    // MSB-first, 32-bit autopull, 8-word TX FIFO.
    // RP2350 Sections 11.2.3.1 and 11.2.4, PDF pp. 796-797.
    sm_config_set_out_shift(&config, false, true, 32);
    sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&config, clock_divider);
    pio_sm_init(AUDIO_PIO, AUDIO_PIO_SM, program_offset, &config);

    // PIO pin mapping. RP2350 Sections 11.2.6 and 11.5.6,
    // PDF pp. 799 and 823-824.
    uint32_t pin_mask = (1u << DAC_I2S_DATA_PIN) |
                        (1u << DAC_I2S_WCLK_PIN) |
                        (1u << DAC_I2S_BCLK_PIN);
    pio_sm_set_pins_with_mask(AUDIO_PIO, AUDIO_PIO_SM, 0, pin_mask);
    pio_sm_set_consecutive_pindirs(AUDIO_PIO, AUDIO_PIO_SM,
                                   DAC_I2S_DATA_PIN, 3, true);
    pio_gpio_init(AUDIO_PIO, DAC_I2S_DATA_PIN);
    pio_gpio_init(AUDIO_PIO, DAC_I2S_WCLK_PIN);
    pio_gpio_init(AUDIO_PIO, DAC_I2S_BCLK_PIN);

    // X=14 gives 15 looped bits plus one LSB.
    // RP2350 Section 11.2.4.3, PDF p. 798.
    pio_sm_exec(AUDIO_PIO, AUDIO_PIO_SM, pio_encode_set(pio_x, 14));

    uint32_t silent_frame = make_stereo_frame(0);
    for (int index = 0; index < 8; index++) {
        pio_sm_put(AUDIO_PIO, AUDIO_PIO_SM, silent_frame);
    }

    // SM0 TX-not-full interrupt. RP2350 Tables 1071-1072, PDF pp. 867-868.
    irq_set_exclusive_handler(PIO0_IRQ_0, pio0_irq0_handler);
    pio_set_irq0_source_enabled(AUDIO_PIO,
                                pis_sm0_tx_fifo_not_full, true);
    irq_set_enabled(PIO0_IRQ_0, true);
    pio_sm_set_enabled(AUDIO_PIO, AUDIO_PIO_SM, true);
}

// Wait until both headphone drivers and their gain changes are ready.
static bool dac_wait_for_headphones(void) {
    // TI Section 6.3.10.14, p. 49; Table 6-57, p. 70;
    // Tables 6-108/6-109, pp. 83-84.
    for (int attempt = 0; attempt < 200; attempt++) {
        uint8_t power_flags = 0;
        uint8_t left_status = 0;
        uint8_t right_status = 0;

        if (!dac_write_register(DAC_PAGE_REGISTER, 0x00)) {
            return false;
        }
        if (!dac_read_register(DAC_POWER_STATUS_REGISTER, &power_flags)) {
            return false;
        }
        if (!dac_write_register(DAC_PAGE_REGISTER, 0x01)) {
            return false;
        }
        if (!dac_read_register(DAC_LEFT_HEADPHONE_DRIVER_REGISTER,
                               &left_status)) {
            return false;
        }
        if (!dac_read_register(DAC_RIGHT_HEADPHONE_DRIVER_REGISTER,
                               &right_status)) {
            return false;
        }

        bool powered = (power_flags & 0x22) == 0x22;
        bool gains_applied = (left_status & 0x01) && (right_status & 0x01);
        if (powered && gains_applied) {
            return dac_write_register(DAC_PAGE_REGISTER, 0x00);
        }
        sleep_ms(10);
    }

    dac_write_register(DAC_PAGE_REGISTER, 0x00);
    return false;
}

// Wait until both DAC channels are powered.
static bool dac_wait_for_dac_channels(void) {
    // DAC power flags, mask 0x88. TI Table 6-57, p. 70.
    for (int attempt = 0; attempt < 200; attempt++) {
        uint8_t power_flags = 0;
        if (!dac_read_register(DAC_POWER_STATUS_REGISTER, &power_flags)) {
            return false;
        }
        if ((power_flags & 0x88) == 0x88) {
            return true;
        }
        sleep_ms(10);
    }
    return false;
}

// Power the PLL, dividers, headphone drivers, and DAC channels in order.
static bool dac_power_up(void) {
    // Power-up order. TI Section 6.3.10.14, pp. 47-49.
    if (!dac_write_register(DAC_PAGE_REGISTER, 0x00)) {
        return false;
    }

    // Power PLL with P=1, R=2. TI Table 6-36, p. 66.
    if (!dac_write_register(DAC_PLL_P_R_REGISTER, 0x92)) {
        return false;
    }

    // PLL startup is about 10 ms. TI Section 6.3.4, p. 20.
    sleep_ms(20);

    // Power NDAC=8, then MDAC=2. TI Tables 6-41/6-42, p. 67.
    if (!dac_write_register(DAC_NDAC_REGISTER, 0x88)) {
        return false;
    }
    if (!dac_write_register(DAC_MDAC_REGISTER, 0x82)) {
        return false;
    }
    if (!dac_write_register(DAC_PAGE_REGISTER, 0x01)) {
        return false;
    }

    // Unmute headphone drivers at 0 dB. TI Tables 6-108/6-109, pp. 83-84.
    if (!dac_write_register(DAC_LEFT_HEADPHONE_DRIVER_REGISTER, 0x06)) {
        return false;
    }
    if (!dac_write_register(DAC_RIGHT_HEADPHONE_DRIVER_REGISTER, 0x06)) {
        return false;
    }

    // Power HPL/HPR, 1.35-V common mode, D2=1. TI Table 6-99, p. 81.
    if (!dac_write_register(DAC_HEADPHONE_POWER_REGISTER, 0xc4)) {
        return false;
    }
    if (!dac_wait_for_headphones()) {
        return false;
    }

    // Power both DAC channels. TI Table 6-75, p. 75.
    if (!dac_write_register(DAC_DATA_PATH_REGISTER, 0xd4)) {
        return false;
    }
    if (!dac_wait_for_dac_channels()) {
        return false;
    }

    // Unmute both digital channels. TI Table 6-76, p. 75.
    return dac_write_register(DAC_VOLUME_CONTROL_REGISTER, 0x00);
}

int main(void) {
    stdio_init_all();
    printf("\nTLV320DAC3100 audio bring-up\n");

    dac_reset();
    uint baudrate = dac_i2c_init();
    printf("I2C0 initialized at %u Hz\n", baudrate);

    if (!dac_test_communication()) {
        printf("DAC I2C communication failed\n");
        for (;;) {
            sleep_ms(1000);
        }
    }

    if (!dac_configure()) {
        printf("DAC register configuration failed\n");
        for (;;) {
            sleep_ms(1000);
        }
    }

    // Start continuous silent I2S clocks before powering the BCLK-based PLL.
    i2s_start();

    if (!dac_power_up()) {
        printf("DAC power-up or status check failed\n");
        dac_reset();
        for (;;) {
            sleep_ms(1000);
        }
    }

    test_tone_index = 0;
    send_test_tone = true;
    printf("Sending a quiet 1-kHz stereo tone at 48 kHz\n");
    printf("Hardware audio output has not been verified yet\n");

    for (;;) {
        sleep_ms(1000);
    }
}
