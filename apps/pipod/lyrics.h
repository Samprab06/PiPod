#ifndef PIPOD_LYRICS_H
#define PIPOD_LYRICS_H

#include <stddef.h>
#include <stdint.h>

#define LYRICS_BUFFER_SIZE 12288u
#define LYRICS_MAX_CUES 384u

typedef struct {
    uint32_t time_ms;
    uint16_t text;
} lyric_cue_t;

typedef struct {
    char text[LYRICS_BUFFER_SIZE];
    lyric_cue_t cues[LYRICS_MAX_CUES];
    size_t count;
} lyrics_t;

/* Parse timestamped LRC lines in place, then look up a cue by playback time. */
void lyrics_parse(lyrics_t *lyrics, size_t size);
const char *lyrics_at(const lyrics_t *lyrics, uint32_t position_ms);

#endif
