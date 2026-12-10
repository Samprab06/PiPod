#include "wav.h"
#include <string.h>
static uint16_t le16(const uint8_t *p) { return p[0] | (uint16_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p+2) << 16; }
bool audio_rate_supported(uint32_t r) {
    return r == 8000 || r == 16000 || r == 22050 || r == 24000 ||
           r == 32000 || r == 44100 || r == 48000;
}
bool audio_wav_valid(const audio_wav_t *w) {
    return audio_rate_supported(w->rate) && (w->channels == 1 || w->channels == 2) &&
           (w->bits == 8 || w->bits == 16 || w->bits == 24);
}
bool audio_wav_parse(const media_source_t *s, audio_wav_t *w) {
    uint8_t h[16];
    memset(w, 0, sizeof(*w));
    if (!s || !s->read || s->size < 12 || !media_read_exact(s, 0, h, 12) ||
        memcmp(h, "RIFF", 4) || memcmp(h+8, "WAVE", 4)) return false;
    uint32_t end = le32(h+4);
    if (end < 4 || end > s->size - 8) return false;
    end += 8;
    bool fmt = false, data = false;
    for (uint32_t off = 12; end - off >= 8;) {
        if (!media_read_exact(s, off, h, 8)) return false;
        uint32_t len = le32(h+4), body = off+8;
        if (len > end - body) return false;
        if (!memcmp(h, "fmt ", 4)) {
            if (len < 16 || !media_read_exact(s, body, h, 16) || le16(h) != 1)
                return false;
            uint16_t channels = le16(h+2), bits = le16(h+14);
            if (channels > 2 || bits > 24) return false;
            w->channels = (uint8_t)channels; w->bits = (uint8_t)bits;
            w->rate = le32(h+4);
            if (!audio_wav_valid(w) || le16(h+12) != channels*(bits/8) ||
                le32(h+8) != w->rate*channels*(bits/8)) return false;
            fmt = true;
        } else if (!memcmp(h, "data", 4) && !data) {
            w->offset = body; w->size = len; data = true;
        }
        if (fmt && data) return w->size % (w->channels*(w->bits/8)) == 0;
        if (len == end-body) break;
        off = body + len + (len & 1u);
    }
    return false;
}
static int16_t sample(const uint8_t *p, uint8_t bits) {
    if (bits == 8) return (int16_t)(((int)p[0]-128)*256);
    /* 24-bit truncation takes the most significant 16 bits, including sign. */
    return (int16_t)le16(p + (bits == 24 ? 1 : 0));
}
void audio_wav_convert(const audio_wav_t *w, const uint8_t *in,
                       int16_t *out, uint32_t frames) {
    unsigned bytes = w->bits/8;
    for (uint32_t i=0; i<frames; ++i) {
        *out++ = sample(in, w->bits);
        *out++ = sample(in + (w->channels == 2 ? bytes : 0), w->bits);
        in += bytes*w->channels;
    }
}
