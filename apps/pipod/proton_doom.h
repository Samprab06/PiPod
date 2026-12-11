#ifndef PIPOD_PROTON_DOOM_H
#define PIPOD_PROTON_DOOM_H

#include <stdbool.h>
#include <stdint.h>

bool proton_doom_available(void);
uint32_t proton_doom_last_stage(void);
void proton_doom_launch(void);

#endif
