#include "lyrics.h"

#include <stdlib.h>
#include <string.h>

static int compare_cues(const void *a, const void *b) {
    const lyric_cue_t *left = a, *right = b;
    if (left->time_ms != right->time_ms) return left->time_ms < right->time_ms ? -1 : 1;
    return (int)left->text - (int)right->text;
}

static unsigned read_digits(const char **text, unsigned limit, unsigned *value) {
    unsigned count = 0;
    *value = 0;
    while (count < limit && **text >= '0' && **text <= '9') {
        *value = *value * 10 + (unsigned)(**text - '0');
        ++*text;
        ++count;
    }
    return count;
}

static size_t timestamp(const char *text, uint32_t *ms) {
    if (*text != '[') return 0;
    const char *p = text + 1;
    unsigned min, sec, frac = 0;
    if (!read_digits(&p, 4, &min) || *p != ':') return 0;
    ++p;
    if (read_digits(&p, 2, &sec) != 2 || sec >= 60) return 0;
    if (*p == '.') {
        ++p;
        const unsigned digits = read_digits(&p, 3, &frac);
        if (!digits) return 0;
        if (digits == 1) frac *= 100;
        if (digits == 2) frac *= 10;
    }
    if (*p != ']') return 0;
    *ms = (min * 60 + sec) * 1000 + frac;
    return (size_t)(p + 1 - text);
}

void lyrics_parse(lyrics_t *lyrics, size_t size) {
    lyrics->count = 0;
    if (!size || size >= sizeof lyrics->text) return;
    lyrics->text[size] = '\0';
    char *line = lyrics->text;
    if (size >= 3 && memcmp(line, "\xEF\xBB\xBF", 3) == 0) line += 3;
    long offset_ms = 0;
    while (*line) {
        char *next = strchr(line, '\n');
        if (next) *next++ = '\0';
        size_t len = strlen(line);
        if (len && line[len - 1] == '\r') line[len - 1] = '\0';
        if (strncmp(line, "[offset:", 8) == 0) {
            char *end;
            const long value = strtol(line + 8, &end, 10);
            if (end != line + 8 && *end == ']' && value >= -600000 && value <= 600000) {
                offset_ms = value;
            }
        }

        const size_t first = lyrics->count;
        uint32_t ms;
        size_t tag;
        while ((tag = timestamp(line, &ms)) != 0) {
            if (lyrics->count < LYRICS_MAX_CUES) lyrics->cues[lyrics->count++].time_ms = ms;
            line += tag;
        }
        while (*line == ' ' || *line == '\t') ++line;
        for (size_t i = first; i < lyrics->count; ++i) {
            lyrics->cues[i].text = (uint16_t)(line - lyrics->text);
        }
        if (!next) break;
        line = next;
    }
    for (size_t i = 0; i < lyrics->count; ++i) {
        const int32_t adjusted = (int32_t)lyrics->cues[i].time_ms - (int32_t)offset_ms;
        lyrics->cues[i].time_ms = adjusted > 0 ? (uint32_t)adjusted : 0;
    }
    qsort(lyrics->cues, lyrics->count, sizeof lyrics->cues[0], compare_cues);
}

const char *lyrics_at(const lyrics_t *lyrics, uint32_t position_ms) {
    size_t first = 0, end = lyrics->count;
    while (first < end) {
        const size_t mid = first + (end - first) / 2;
        if (lyrics->cues[mid].time_ms <= position_ms) first = mid + 1;
        else end = mid;
    }
    return first ? lyrics->text + lyrics->cues[first - 1].text : "";
}
