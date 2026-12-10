#ifndef PIPOD_PLAYER_H
#define PIPOD_PLAYER_H
#include "media_library.h"
#define PLAYER_INITIAL_VOLUME 60
void player_set_library(const ui_library_t *lib, media_library_t *media);
void player_init(bool i2s_ready, bool dac_ready);
void player_update(void);
void player_print_status(void);
#if PIPOD_PICO_RECOVERY
void player_toggle_test_tone(void);
#endif
#if PIPOD_PICO_CLOCK_TEST || PIPOD_PROTON_USB_DIAGNOSTICS
void player_test_first_track(void);
#endif
#if PIPOD_PICO_CLOCK_TEST
void player_test_pcm(void);
void player_test_stop(void);
#endif
#endif
