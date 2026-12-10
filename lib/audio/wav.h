#ifndef AUDIO_WAV_H
#define AUDIO_WAV_H
#include "media_source.h"
typedef struct {
    uint32_t rate, offset, size;
    uint8_t channels, bits;
} audio_wav_t;
/* Full RIFF parser for host tests / file sources. Firmware media sources are
 * already sliced to the data chunk; use audio_wav_valid on their metadata. */
bool audio_wav_parse(const media_source_t *source, audio_wav_t *out);
bool audio_wav_valid(const audio_wav_t *wav);
/* Convert complete PCM frames to signed 16-bit interleaved stereo. */
void audio_wav_convert(const audio_wav_t *wav, const uint8_t *in,
                       int16_t *out, uint32_t frames);
bool audio_rate_supported(uint32_t rate);
#endif
