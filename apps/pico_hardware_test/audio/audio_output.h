#ifndef AUDIO_OUTPUT_H
#define AUDIO_OUTPUT_H
#include "tlv320dac3100.h"
void audio_output_init(void);
void audio_output_update(void);
tlv_output_t audio_output_current(void);
#endif
