#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_STATIC_SCRATCH
#include "decoder.h"
#include "media_meta.h"
#include <string.h>

/* Bounded CPU copies/read() on core 0, never in IRQ. No XIP streaming-unit
 * ownership is taken: we do not program it. SD (xip_base=NULL) uses exactly
 * the same reader. This deliberately trades streaming DMA for portability;
 * at most 4710 bytes are fetched per slice (media_stream.h priority contract). */
static int32_t read_bytes(audio_decoder_t *d, uint32_t off, void *out, uint32_t n) {
    if (off > d->source.size) return -1;
    if (n > d->source.size-off) n = d->source.size-off;
    if (d->source.xip_base) {
        memcpy(out, d->source.xip_base+off, n); return (int32_t)n;
    }
    return d->source.read(d->source.ctx, off, out, n);
}
bool audio_decoder_open(audio_decoder_t *d, const media_source_t *s, uint8_t fmt,
                        uint32_t rate, uint8_t ch, uint8_t bits, uint32_t duration) {
    memset(d, 0, sizeof(*d));
    if (!s || (!s->read && !s->xip_base) || !s->size) return false;
    d->source = *s; d->format = fmt; d->duration_ms = duration; d->rate = rate;
    d->wav = (audio_wav_t){rate, 0, s->size, ch, bits};
    if (fmt == MEDIA_FMT_WAV) return audio_wav_valid(&d->wav);
    if (fmt != MEDIA_FMT_MP3 || !audio_rate_supported(rate)) return false;
    mp3dec_init(&d->mp3);
    return true;
}
int audio_decoder_step(audio_decoder_t *d) {
    if (d->error) return -2;
    if (d->eof) return -1;
    if (d->format == MEDIA_FMT_WAV) {
        unsigned stride = d->wav.channels*(d->wav.bits/8);
        uint32_t n = (d->source.size-d->offset)/stride;
#if PIPOD_PICO_RECOVERY
        const uint32_t quantum = 512;
#else
        const uint32_t quantum = 256;
#endif
        if (n > quantum) n = quantum;
        if (!n) { d->eof = true; return -1; }
        if (read_bytes(d, d->offset, d->input, n*stride) != (int32_t)(n*stride)) {
            d->error = true; return -2;
        }
        audio_wav_convert(&d->wav, d->input, d->pcm, n);
        d->offset += n*stride; d->frames += n;
        return (int)n;
    }
    if (d->used < 4710 && d->offset < d->source.size) {
        uint32_t n = d->source.size-d->offset;
        if (n > 4710) n = 4710;
        int32_t got = read_bytes(d, d->offset, d->input+d->used, n);
        if (got <= 0 || (uint32_t)got > n) { d->error = true; return -2; }
        d->offset += (uint32_t)got; d->used += (uint32_t)got;
    }
    if (!d->used) { d->eof = true; return -1; }
    mp3dec_frame_info_t info;
    int frames = mp3dec_decode_frame(&d->mp3, d->input, (int)d->used, d->pcm, &info);
    uint32_t consumed = info.frame_bytes > 0 ? (uint32_t)info.frame_bytes : d->used;
    if (consumed > d->used) { d->error = true; return -2; }
    d->used -= consumed;
    memmove(d->input, d->input+consumed, d->used);
    if (frames) {
        if (!audio_rate_supported((uint32_t)info.hz) || (uint32_t)info.hz != d->rate ||
            (info.channels != 1 && info.channels != 2)) {
            d->error = true; return -2;
        }
        if (info.channels == 1) for (int i=frames-1; i>=0; --i)
            d->pcm[2*i] = d->pcm[2*i+1] = d->pcm[i];
        d->frames += (uint32_t)frames;
    }
    return frames;
}
void audio_decoder_seek(audio_decoder_t *d, uint32_t ms) {
    if (d->duration_ms && ms > d->duration_ms) ms = d->duration_ms;
    d->used = 0; d->eof = d->error = false; d->frames = 0;
    if (d->format == MEDIA_FMT_WAV) {
        unsigned stride = d->wav.channels*(d->wav.bits/8);
        uint64_t frame = (uint64_t)ms*d->rate/1000;
        if (frame > d->source.size/stride) frame = d->source.size/stride;
        d->offset = (uint32_t)frame*stride;
        d->seek_ms = 0; d->frames = frame;
    } else {
        d->offset = d->duration_ms ? (uint32_t)((uint64_t)ms*d->source.size/d->duration_ms) : 0;
        d->seek_ms = ms;
        mp3dec_init(&d->mp3); /* sync and reservoir recover on subsequent frames */
    }
}
uint32_t audio_decoder_position(const audio_decoder_t *d) {
    return d->seek_ms + (d->rate ? (uint32_t)(d->frames*1000/d->rate) : 0);
}
