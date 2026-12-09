#include <math.h>
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "hardware/clocks.h"
#include "hardware/i2c.h"
#include "audio_output.h"
#include "i2s_out.h"
#include "input_mpr121.h"
#include "tlv320dac3100.h"
#include "test_pins.h"
#include "test_display.h"
#include "storage.h"
#include "storage_fs.h"

enum { SAMPLE_RATE = 48000, BLOCK_FRAMES = 512, TONE_PERIOD = 48 };
static bool touch_ready, audio_ready, tone_enabled = true;
static unsigned channels = 3;
static uint8_t volume = 50;
static uint32_t sample_position;
static uint32_t irq_low_observations;
static bool sd_ready, sd_read_ok;
static char sd_file[STORAGE_FS_PATH_MAX];
static char sd_message[96] = "SD: waiting";
static uint8_t file_head[512], file_tail[512], file_check[512];
static int16_t waveform[TONE_PERIOD];
static int16_t pcm[BLOCK_FRAMES * 2];

static void print_help(void) {
    puts("\nPico RP2040 combined hardware test -- USB serial 115200 (CDC ignores baud)");
    puts("ILI9341 SPI0 SCK GP2 MOSI GP3 DC GP4 RESET GP5 CS GP14; BL powered separately");
    puts("SD SPI1 MISO GP8 CS GP9 SCK GP10 MOSI GP11; card tests are read-only");
    puts("MPR121 I2C1 SDA GP6/pin9 SCL GP7/pin10 IRQ GP12/pin16");
    puts("DAC I2C0 SDA GP16/pin21 SCL GP17/pin22 RESET GP15/pin20");
    puts("I2S DIN GP18/pin24 LRCLK GP19/pin25 BCLK GP20/pin26");
    puts("Commands: t=tone on, s=silence, l=left, r=right, b=both, +/-=volume, h=help");
    puts("Display SPI: 1=75MHz, 2=37.5MHz, 0=10MHz. Actual clock appears in status.");
    puts("Tone is 1 kHz, one second on / two seconds off. Starts at volume 50/100.");
    puts("LED slow blink=touch, DAC and SD read checks passed; fast blink=check status.");
    puts("I2C success checks control wiring. Hear the tone to check I2S and analog output.");
}

static bool choose_file(void *unused, const storage_fs_entry_t *entry, bool directory) {
    (void)unused;
    if (directory || !entry->size) return true;
    snprintf(sd_file, sizeof sd_file, "%s", entry->path);
    return false;
}

static void test_sd(void) {
    sd_ready = storage_mount();
    if (!sd_ready) {
        snprintf(sd_message, sizeof sd_message, "SD FAIL: %s", storage_fr_str(storage_last_fr()));
        puts(sd_message);
        return;
    }
    const storage_info_t *info = storage_info();
    printf("[SD] mounted %s, %llu MiB at %lu Hz, product %s\n",
           storage_card_type_str(info->card_type),
           (unsigned long long)(info->capacity_bytes / (1024u*1024u)),
           (unsigned long)info->spi_hz, info->product);
    if (storage_fs_walk(STORAGE_ROOT, choose_file, NULL) < 0) {
        snprintf(sd_message, sizeof sd_message, "SD FAIL: directory read");
        puts(sd_message);
        return;
    }
    if (!sd_file[0]) {
        snprintf(sd_message, sizeof sd_message, "SD mounted: add a nonempty file");
        puts(sd_message);
        return;
    }
    storage_fs_file_t *file = storage_fs_open(sd_file);
    if (!file) {
        snprintf(sd_message, sizeof sd_message, "SD FAIL: file open");
        return;
    }
    uint32_t size = storage_fs_size(file);
    uint32_t count = size < sizeof file_head ? size : sizeof file_head;
    uint32_t tail_offset = size - count;
    int32_t head_read = storage_fs_read(file, 0, file_head, count);
    int32_t tail_read = storage_fs_read(file, tail_offset, file_tail, count);
    storage_fs_close(file);
    file = storage_fs_open(sd_file);
    if (file) {
        int32_t check_read = storage_fs_read(file, 0, file_check, count);
        sd_read_ok = count && head_read == (int32_t)count && tail_read == (int32_t)count &&
            check_read == (int32_t)count && !memcmp(file_head, file_check, count);
        storage_fs_close(file);
    }
    printf("[SD] %s: %s, %lu bytes, read head + seek to %lu + reopen/compare\n",
           sd_read_ok ? "PASS" : "FAIL", sd_file, (unsigned long)size,
           (unsigned long)tail_offset);
    snprintf(sd_message, sizeof sd_message, "SD %s: %llu MiB, %lu MHz",
             sd_read_ok ? "READ PASS" : "READ FAIL",
             (unsigned long long)(info->capacity_bytes / (1024u*1024u)),
             (unsigned long)(info->spi_hz / 1000000));
}

static bool init_touch(void) {
    input_mpr121_config_t config;
    input_mpr121_default_config(&config);
    config.i2c = i2c1;
    config.sda_gpio = 6;
    config.scl_gpio = 7;
    config.irq_gpio = 12;
    config.i2c_baud = 100000;
    config.poll_interval_us = 5000;
    config.touch_threshold = 20;
    config.release_threshold = 12;
    config.address = 0; /* Probe 0x5A through 0x5D. */
    return input_mpr121_init(&config);
}

static bool check_dac_registers(void) {
    /* Restore the current page so the driver's cached page remains valid. */
    uint8_t page[] = {0, 0};
    uint8_t page_register = 0, original_page = 0;
    uint8_t reg = 27, value = 0;
    bool saved = i2c_write_timeout_us(i2c0, 0x18, &page_register, 1, true, 3000) == 1 &&
        i2c_read_timeout_us(i2c0, 0x18, &original_page, 1, false, 3000) == 1;
    bool ok = saved && i2c_write_timeout_us(i2c0, 0x18, page, 2, false, 3000) == 2 &&
        i2c_write_timeout_us(i2c0, 0x18, &reg, 1, true, 3000) == 1 &&
        i2c_read_timeout_us(i2c0, 0x18, &value, 1, false, 3000) == 1;
    if (saved) {
        page[1] = original_page;
        bool restored = i2c_write_timeout_us(i2c0, 0x18, page, 2, false, 3000) == 2;
        ok = ok && restored;
    }
    printf("[DAC] 0x18 I2S interface register 27 = 0x%02X, expected 0x30: %s\n",
           value, ok && value == 0x30 ? "PASS" : "FAIL");
    return ok && value == 0x30;
}

static void feed_audio(void) {
    /* Queue complete blocks only. Keep the producer nonblocking. */
    if (i2s_out_free_frames() < BLOCK_FRAMES) return;
    for (unsigned i = 0; i < BLOCK_FRAMES; ++i) {
        uint32_t cycle = sample_position % (SAMPLE_RATE * 3u);
        int32_t sample = 0;
        if (tone_enabled && cycle < SAMPLE_RATE) {
            unsigned ramp = 240;
            if (cycle < ramp) ramp = cycle;
            if (SAMPLE_RATE - 1u - cycle < ramp) ramp = SAMPLE_RATE - 1u - cycle;
            sample = waveform[sample_position % TONE_PERIOD] * (int32_t)ramp / 240;
        }
        pcm[2 * i] = channels & 1u ? (int16_t)sample : 0;
        pcm[2 * i + 1] = channels & 2u ? (int16_t)sample : 0;
        ++sample_position;
    }
    (void)i2s_out_write(pcm, BLOCK_FRAMES);
}

static void print_touch(uint16_t mask) {
    printf("[TOUCH] mask=0x%03X electrodes:", mask);
    for (unsigned electrode = 0; electrode < 12; ++electrode) {
        if (mask & (1u << electrode)) printf(" ELE%u", electrode);
    }
    if (!mask) printf(" none");
    puts("");
    /* Independent of wheel-cable orientation, the electrode IDs are exact. */
}

static void print_status(void) {
    printf("[STATUS] LCD SPI=%lu Hz, clk_sys=%lu Hz, clk_peri=%lu Hz\n",
           (unsigned long)test_display_clock(), (unsigned long)clock_get_hz(clk_sys),
           (unsigned long)clock_get_hz(clk_peri));
    printf("[STATUS] %s\n", sd_message);
    printf("[STATUS] MPR121=%s address=0x%02X error=%d IRQ=%s mask=0x%03X irq_low_samples=%lu\n",
           touch_ready && input_mpr121_present() ? "READY" : "FAIL",
           input_mpr121_found_address(), input_mpr121_last_i2c_error(),
           gpio_get(12) ? "high" : "low", input_mpr121_touched_mask(),
           (unsigned long)irq_low_observations);
    if (audio_ready) {
        i2s_out_stats_t stats = i2s_out_stats();
        printf("[STATUS] DAC fault=%d settled=%u output=%s rate=%lu queue=%lu underruns=%lu tone=%s volume=%u\n",
               tlv_output_fault(), tlv_output_settled(),
               audio_output_current() == TLV_OUT_HEADPHONES ? "headphones" : "speaker",
               (unsigned long)stats.rate, (unsigned long)stats.queued_frames,
               (unsigned long)stats.underruns, tone_enabled ? "on" : "off", volume);
    } else {
        puts("[STATUS] DAC/I2S FAIL -- check power, ground, SDA/SCL and RESET.");
    }
}

static void update_display(unsigned row) {
    char text[112];
    uint16_t color = 0xFFFF;
    switch (row) {
    case 3:
        snprintf(text, sizeof text, "MPR121 %s  addr 0x%02X", touch_ready ? "READY" : "FAIL",
                 input_mpr121_found_address());
        color = touch_ready ? 0x07E0 : 0xF800;
        break;
    case 4:
        snprintf(text, sizeof text, "Touch mask %03X   IRQ seen %lu",
                 input_mpr121_touched_mask(), (unsigned long)irq_low_observations);
        break;
    case 5:
        snprintf(text, sizeof text, "%s", sd_message);
        color = sd_read_ok ? 0x07E0 : 0xFFE0;
        break;
    case 6: snprintf(text, sizeof text, "File: %.90s", sd_file[0] ? sd_file : "none"); break;
    case 7:
        snprintf(text, sizeof text, "DAC %s  fault %d", audio_ready ? "READY" : "FAIL",
                 tlv_output_fault());
        color = audio_ready && tlv_output_fault() == TLV_OUTPUT_OK ? 0x07E0 : 0xF800;
        break;
    case 8:
        snprintf(text, sizeof text, "Tone %s  %s  volume %u", tone_enabled ? "ON" : "OFF",
                 audio_ready && audio_output_current() == TLV_OUT_HEADPHONES ? "headphones" : "speaker", volume);
        break;
    case 9:
        snprintf(text, sizeof text, "Touch electrodes; hear pulsed tone");
        break;
    case 10: snprintf(text, sizeof text, "USB: s mute, t tone, l/r/b channels"); break;
    default:
        snprintf(text, sizeof text, "LCD %lu.%lu MHz   uptime %lus",
                 (unsigned long)(test_display_clock()/1000000),
                 (unsigned long)((test_display_clock()%1000000)/100000),
                 (unsigned long)(time_us_64()/1000000));
        break;
    }
    test_display_line(row, text, color);
}

static void handle_command(int key) {
    switch (key) {
    case '1':
    case '2':
    case '0': {
        uint32_t requested = 75000000;
        if (key == '2') requested = 37500000;
        if (key == '0') requested = 10000000;
        printf("[LCD] requested %lu Hz, actual %lu Hz\n", (unsigned long)requested,
               (unsigned long)test_display_set_clock(requested));
        return;
    }
    case 't': tone_enabled = true; break;
    case 's': tone_enabled = false; break;
    case 'l': channels = 1; break;
    case 'r': channels = 2; break;
    case 'b': channels = 3; break;
    case '+': if (volume < 80) volume += 5; break;
    case '-': if (volume >= 5) volume -= 5; break;
    case 'h': print_help(); print_status(); return;
    default: return;
    }
    if (audio_ready) tlv_set_volume(volume);
    printf("[CONTROL] tone=%s channels=%s volume=%u\n", tone_enabled ? "on" : "off",
           channels == 1 ? "left" : channels == 2 ? "right" : "both", volume);
}

int main(void) {
    /* PL022 reaches 75 MHz with a 150 MHz peripheral clock and divisor two.
     * Keep USB on PLL_USB and configure all peripheral drivers afterwards. */
    set_sys_clock_khz(150000, true);
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS,
                    clock_get_hz(clk_sys), clock_get_hz(clk_sys));
    stdio_init_all();
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    /* Give USB a short enumeration window, then test even without a terminal. */
    absolute_time_t wait_until = make_timeout_time_ms(2500);
    while (!stdio_usb_connected() && !time_reached(wait_until)) {
        gpio_put(PICO_DEFAULT_LED_PIN, (time_us_64() / 150000) & 1u);
        sleep_ms(10);
    }
    print_help();
    printf("[BOOT] RP2040 clk_sys=%lu Hz, SDK %s\n",
           (unsigned long)clock_get_hz(clk_sys), PICO_SDK_VERSION_STRING);
    test_display_init();
    test_display_line(5, "SD: mounting, please wait...", 0xFFE0);
    test_sd(); /* Blocking card operations finish before audio streaming starts. */
    touch_ready = init_touch();
    printf("[MPR121] %s. Touch each electrode and watch mask changes.\n", touch_ready ? "PASS" : "FAIL");
    for (unsigned i = 0; i < TONE_PERIOD; ++i) {
        waveform[i] = (int16_t)(4096.0f * sinf(6.28318530718f * i / TONE_PERIOD));
    }
    bool i2s_ready = i2s_out_init(); /* BCLK is running before DAC PLL startup. */
    bool dac_ready = i2s_ready && tlv_init();
    audio_ready = dac_ready && check_dac_registers();
    if (audio_ready) {
        audio_output_init();
        tlv_set_volume(volume);
        for (unsigned i = 0; i < 4; ++i) feed_audio();
        i2s_out_pause(false);
        tlv_soft_mute(false); /* Driver keeps mute until its output has settled. */
    }
    print_status();
    uint16_t previous_mask = 0;
    uint64_t next_status = time_us_64() + 2000000;
    uint64_t next_display = 0;
    unsigned display_row = 3;
    bool usb_was_connected = stdio_usb_connected();
    for (;;) {
        if (audio_ready) {
            feed_audio();
            audio_output_update();
        }
        if (touch_ready) {
            if (!gpio_get(12)) ++irq_low_observations;
            input_mpr121_poll();
            uint16_t mask = input_mpr121_touched_mask();
            if (mask != previous_mask) {
                print_touch(mask);
                previous_mask = mask;
            }
        }
        bool connected = stdio_usb_connected();
        if (connected && !usb_was_connected) {
            print_help();
            print_status();
        }
        usb_was_connected = connected;
        int key = getchar_timeout_us(0);
        if (key != PICO_ERROR_TIMEOUT) handle_command(key);
        uint64_t now = time_us_64();
        if (now >= next_display) {
            update_display(display_row);
            display_row = display_row == 11 ? 3 : display_row + 1;
            next_display = time_us_64() + 50000;
        }
        if (now >= next_status) {
            print_status();
            next_status = now + 2000000;
        }
        bool healthy = touch_ready && input_mpr121_present() &&
            input_mpr121_last_i2c_error() == 0 && audio_ready &&
            tlv_output_fault() == TLV_OUTPUT_OK && tlv_output_settled() && sd_read_ok;
        gpio_put(PICO_DEFAULT_LED_PIN, (now / (healthy ? 500000 : 125000)) & 1u);
        sleep_us(200);
    }
}
