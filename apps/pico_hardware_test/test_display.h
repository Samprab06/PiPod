#ifndef TEST_DISPLAY_H
#define TEST_DISPLAY_H
#include <stdint.h>
void test_display_init(void);
void test_display_line(unsigned row, const char *text, uint16_t color);
#endif
