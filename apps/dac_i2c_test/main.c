#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/i2c.h"
#include PIPOD_PINS_HEADER
#include "display.h"
#include "gfx.h"
#include "fonts/fonts.h"

#define WIDTH 480
#define HEIGHT 320
#define BAND_HEIGHT 32
#define DAC_ADDRESS 0x18
#define TIMEOUT_US 3000
#define BG GFX_RGB(12, 18, 28)
#define TEXT GFX_RGB(240, 246, 252)
#define PASS GFX_RGB(100, 235, 175)
#define FAIL GFX_RGB(255, 186, 95)

static uint16_t pixels[WIDTH * BAND_HEIGHT];

static void line(int16_t y, const char *text, const gfx_font_t *font, uint16_t color) {
    const gfx_rect_t rect = {0, y, WIDTH, BAND_HEIGHT};
    gfx_canvas_t canvas = {pixels, rect, rect};
    gfx_fill(&canvas, BG);
    if (text) gfx_draw_text_clipped(&canvas, font, 14, y + 24, WIDTH - 28, text, color);
    display_blit_async(0, (uint16_t)y, WIDTH, BAND_HEIGHT, pixels);
    display_wait_idle();
}

int main(void) {
    stdio_init_all();
    display_config_t display;
    display_default_config(&display);
    if (!display_init(&display)) {
        puts("ST7796 init failed");
        return 1;
    }
    for (int16_t y = 0; y < HEIGHT; y += BAND_HEIGHT) line(y, NULL, NULL, BG);
    line(16, "DAC connection test", &font_inter_28b, TEXT);
    line(60, "TLV320DAC3100  |  I2C0  |  0x18  |  100 kHz", &font_inter_16, TEXT);
    line(224, "At DAC: VIN 5 V, common GND", &font_inter_16, TEXT);
    line(256, "RST GP15   SDA GP16   SCL GP17", &font_inter_16, TEXT);
    line(288, "Amplifiers stay off", &font_inter_16, TEXT);

    gpio_init(PIPOD_PIN_DAC_RST);
    gpio_put(PIPOD_PIN_DAC_RST, false);
    gpio_set_dir(PIPOD_PIN_DAC_RST, GPIO_OUT);
    sleep_ms(10);
    gpio_put(PIPOD_PIN_DAC_RST, true);
    sleep_ms(10);

    i2c_init(i2c0, 100000);
    gpio_disable_pulls(PIPOD_PIN_DAC_SDA);
    gpio_disable_pulls(PIPOD_PIN_DAC_SCL);
    gpio_set_function(PIPOD_PIN_DAC_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIPOD_PIN_DAC_SCL, GPIO_FUNC_I2C);
    sleep_ms(2);

    for (;;) {
        const bool sda = gpio_get(PIPOD_PIN_DAC_SDA);
        const bool scl = gpio_get(PIPOD_PIN_DAC_SCL);
        const uint8_t page_zero[] = {0, 0};
        const uint8_t reg = 67;
        uint8_t value = 0;
        const int ack = i2c_write_timeout_us(i2c0, DAC_ADDRESS, page_zero, 2, false, TIMEOUT_US);
        int index = 0, read = 0;
        if (ack == 2) {
            index = i2c_write_timeout_us(i2c0, DAC_ADDRESS, &reg, 1, true, TIMEOUT_US);
            if (index == 1) read = i2c_read_timeout_us(i2c0, DAC_ADDRESS, &value, 1, false, TIMEOUT_US);
        }
        char text[80];
        snprintf(text, sizeof text, "Idle GPIO levels   SDA %s   SCL %s",
                 sda ? "HIGH" : "LOW", scl ? "HIGH" : "LOW");
        line(108, text, &font_inter_16, sda && scl ? TEXT : FAIL);
        snprintf(text, sizeof text, "0x18 %s (write %d)", ack == 2 ? "ACK" : "no ACK", ack);
        line(140, text, &font_inter_16sb, ack == 2 ? PASS : FAIL);
        if (read == 1) snprintf(text, sizeof text, "Register 67 read OK (0x%02X)", (unsigned)value);
        else if (ack == 2) snprintf(text, sizeof text, "Read failed (index %d, read %d)", index, read);
        else snprintf(text, sizeof text, "Waiting for a response");
        line(172, text, &font_inter_16, read == 1 ? PASS : FAIL);
        printf("[dac-test] sda %u scl %u write %d index %d read %d value 0x%02X\n",
               (unsigned)sda, (unsigned)scl, ack, index, read, (unsigned)value);
        sleep_ms(500);
    }
}
