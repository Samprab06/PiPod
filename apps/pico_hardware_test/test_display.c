#include "test_display.h"
#include <string.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "gfx.h"
#include "fonts.h"

enum { LCD_SCK=2, LCD_MOSI=3, LCD_DC=4, LCD_RESET=5, LCD_CS=14,
       WIDTH=320, HEIGHT=240, LINE_HEIGHT=20 };
static uint16_t pixels[WIDTH * LINE_HEIGHT];
static uint8_t wire_pixels[WIDTH * LINE_HEIGHT * 2];

uint32_t test_display_set_clock(uint32_t requested_hz) {
    while (spi_is_busy(spi0)) tight_loop_contents();
    return spi_set_baudrate(spi0, requested_hz);
}

uint32_t test_display_clock(void) {
    return spi_get_baudrate(spi0);
}

static void command(uint8_t cmd, const uint8_t *data, size_t size) {
    gpio_put(LCD_CS, 0);
    gpio_put(LCD_DC, 0);
    spi_write_blocking(spi0, &cmd, 1);
    if (size) {
        gpio_put(LCD_DC, 1);
        spi_write_blocking(spi0, data, size);
    }
    gpio_put(LCD_CS, 1);
}

static void send_line(unsigned y) {
    const uint8_t columns[] = {0, 0, 1, 63};
    const uint8_t rows[] = {0, (uint8_t)y, 0, (uint8_t)(y + LINE_HEIGHT - 1)};
    command(0x2A, columns, sizeof columns);
    command(0x2B, rows, sizeof rows);
    for (unsigned i = 0; i < WIDTH * LINE_HEIGHT; ++i) {
        wire_pixels[2*i] = pixels[i] >> 8;
        wire_pixels[2*i+1] = pixels[i] & 255;
    }
    command(0x2C, wire_pixels, sizeof wire_pixels);
}

void test_display_init(void) {
    spi_init(spi0, 10000000); /* Initialize the controller before raising SCK. */
    spi_set_format(spi0, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(LCD_SCK, GPIO_FUNC_SPI);
    gpio_set_function(LCD_MOSI, GPIO_FUNC_SPI);
    const unsigned outputs[] = {LCD_DC, LCD_RESET, LCD_CS};
    for (unsigned i=0; i<3; ++i) {
        gpio_init(outputs[i]); gpio_set_dir(outputs[i], GPIO_OUT); gpio_put(outputs[i], 1);
    }
    const unsigned fast_pins[] = {LCD_SCK, LCD_MOSI, LCD_CS, LCD_DC};
    for (unsigned i=0; i<sizeof fast_pins/sizeof fast_pins[0]; ++i) {
        gpio_set_drive_strength(fast_pins[i], GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_slew_rate(fast_pins[i], GPIO_SLEW_RATE_FAST);
    }
    gpio_put(LCD_RESET, 0); sleep_ms(20);
    gpio_put(LCD_RESET, 1); sleep_ms(120);
    command(0x01, NULL, 0); sleep_ms(150);
    /* Initialization values follow lib/display/ili9341.c's existing panel setup. */
    static const struct { uint8_t cmd, size, data[15]; } setup[] = {
        {0xEF,3,{3,0x80,2}}, {0xCF,3,{0,0xC1,0x30}},
        {0xED,4,{0x64,3,0x12,0x81}}, {0xE8,3,{0x85,0,0x78}},
        {0xCB,5,{0x39,0x2C,0,0x34,2}}, {0xF7,1,{0x20}}, {0xEA,2,{0,0}},
        {0xC0,1,{0x23}}, {0xC1,1,{0x10}}, {0xC5,2,{0x3E,0x28}}, {0xC7,1,{0x86}},
        {0x36,1,{0x28}}, {0x3A,1,{0x55}}, {0xB1,2,{0,0x18}},
        {0xB6,3,{8,0x82,0x27}}, {0x26,1,{1}},
        {0xE0,15,{15,0x31,0x2B,12,14,8,0x4E,0xF1,0x37,7,0x10,3,14,9,0}},
        {0xE1,15,{0,14,0x14,3,0x11,7,0x31,0xC1,0x48,8,15,12,0x31,0x36,15}}
    };
    for (unsigned i=0; i<sizeof setup/sizeof setup[0]; ++i)
        command(setup[i].cmd, setup[i].data, setup[i].size);
    command(0x11, NULL, 0); sleep_ms(120);
    command(0x29, NULL, 0); sleep_ms(20);
    uint32_t actual_hz = test_display_set_clock(75000000);
    printf("[LCD] requested 75000000 Hz, actual %lu Hz\n", (unsigned long)actual_hz);
    for (unsigned row=0; row<HEIGHT/LINE_HEIGHT; ++row) {
        memset(pixels, 0, sizeof pixels);
        if (row==1) {
            const uint16_t colors[] = {0xF800,0x07E0,0x001F,0xFFFF};
            for (unsigned y=0; y<LINE_HEIGHT; ++y)
                for (unsigned x=0; x<WIDTH; ++x) pixels[y*WIDTH+x]=colors[x/80];
        }
        send_line(row*LINE_HEIGHT);
    }
    test_display_line(0, "PICO HARDWARE WIRING TEST", 0xFFFF);
    test_display_line(2, "LCD: confirm red/green/blue/white", 0xFFFF);
}

void test_display_line(unsigned row, const char *text, uint16_t color) {
    if (row >= HEIGHT / LINE_HEIGHT) return;
    memset(pixels, 0, sizeof pixels);
    gfx_rect_t area = {0, 0, WIDTH, LINE_HEIGHT};
    gfx_canvas_t canvas = {pixels, area, area};
    gfx_draw_text_clipped(&canvas, &font_inter_14, 4, 16, WIDTH-8, text, color);
    send_line(row*LINE_HEIGHT);
}
