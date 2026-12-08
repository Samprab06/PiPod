#ifndef PIPOD_PLAYER_H
#define PIPOD_PLAYER_H
#include "media_library.h"
#define PLAYER_INITIAL_VOLUME 60
void player_set_library(const ui_library_t *lib, media_library_t *media);
void player_init(bool i2s_ready, bool dac_ready);
void player_update(void);
void player_print_status(void);
#endif
