#ifndef AUDIO_DECODER_H
#define AUDIO_DECODER_H
#include "media_source.h"
#include "wav.h"
#include "minimp3.h"
/* Single caller, no allocation. Each step attempts at most one MP3 frame or
 * one bounded WAV block. 0=needs another slice, -1=EOF, -2=I/O/corrupt/rate error. */
typedef struct {
    media_source_t source;
    audio_wav_t wav;
    mp3dec_t mp3;
    uint8_t input[2*4710];
    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    uint32_t offset, used, rate, duration_ms, seek_ms;
    uint64_t frames;
    uint8_t format;
    bool eof, error;
} audio_decoder_t;
bool audio_decoder_open(audio_decoder_t *d, const media_source_t *s, uint8_t format,
                        uint32_t rate, uint8_t channels, uint8_t bits,
                        uint32_t duration_ms);
int audio_decoder_step(audio_decoder_t *d);
void audio_decoder_seek(audio_decoder_t *d, uint32_t ms);
uint32_t audio_decoder_position(const audio_decoder_t *d);
#endif
