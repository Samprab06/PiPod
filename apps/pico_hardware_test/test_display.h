#ifndef TEST_DISPLAY_H
#define TEST_DISPLAY_H
#include <stdint.h>
void test_display_init(void);
void test_display_line(unsigned row, const char *text, uint16_t color);
uint32_t test_display_set_clock(uint32_t requested_hz);
uint32_t test_display_clock(void);
#endif
