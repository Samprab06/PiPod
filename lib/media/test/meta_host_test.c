/**
 * @file meta_host_test.c
 * @brief Host test for lib/media/media_meta.c.
 *
 *  1. Parses every file listed in test_media/expected.tsv (written by
 *     scripts/gen_test_media.py) and compares tags, stream info, layout and
 *     the embedded picture bytes against the expectations.
 *  2. Robustness: truncated copies (10 deterministic lengths per file), random
 *     garbage with and without container magic, and a byte-mutated copy of
 *     each file.  Every call must return, must never crash, and any reported
 *     range must stay inside the file.
 *
 * Build (from the repository root):
 *   gcc -std=c11 -O2 -Wall -Wextra -I lib/media \
 *       lib/media/test/meta_host_test.c lib/media/media_meta*.c -o meta_host_test
 * Run:
 *   ./meta_host_test test_media
 */
#define _CRT_SECURE_NO_WARNINGS

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media_meta.h"

/* ----------------------------------------------------------------------- */
/* file-backed media_source_t (whole file in memory, as in the simulator)   */
/* ----------------------------------------------------------------------- */
typedef struct {
    uint8_t *data;
    uint32_t size;
} mem_src_t;

typedef struct {
    mem_src_t file;
    media_source_t src;
} mem_media_t;

static int32_t mem_read(void *ctx, uint32_t off, void *dst, uint32_t len) {
    mem_src_t *f = (mem_src_t *)ctx;
    if (off > f->size) return -1;
    if (len > f->size - off) len = f->size - off;
    if (len > 0) memcpy(dst, f->data + off, len);
    return (int32_t)len;
}

static int mem_load(mem_media_t *m, const char *path) {
    FILE *fp = fopen(path, "rb");
    long n;
    uint8_t *buf;

    if (!fp) return -1;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    n = ftell(fp);
    if (n < 0) { fclose(fp); return -1; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return -1; }
    buf = (uint8_t *)malloc((size_t)n + 1);
    if (!buf) { fclose(fp); return -1; }
    if (n > 0 && fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    m->file.data = buf;
    m->file.size = (uint32_t)n;
    m->src.read = mem_read;
    m->src.size = (uint32_t)n;
    m->src.xip_base = NULL;
    m->src.ctx = &m->file;
    return 0;
}

static void mem_free(mem_media_t *m) {
    free(m->file.data);
    m->file.data = NULL;
    m->file.size = 0;
}

static void mem_use(mem_media_t *m, uint8_t *data, uint32_t size) {
    m->file.data = data;
    m->file.size = size;
    m->src.read = mem_read;
    m->src.size = size;
    m->src.xip_base = NULL;
    m->src.ctx = &m->file;
}

/* A true file-backed source: every read is fseek + fread, so the parser may
 * not assume that the file is contiguous in memory. */
typedef struct {
    FILE *fp;
} file_src_t;

static int32_t file_read(void *ctx, uint32_t off, void *dst, uint32_t len) {
    file_src_t *f = (file_src_t *)ctx;
    size_t got;
    if (len == 0) return 0;
    if (fseek(f->fp, (long)off, SEEK_SET) != 0) return -1;
    got = fread(dst, 1, len, f->fp);
    return (int32_t)got; /* short at EOF */
}

static int file_source_open(file_src_t *f, media_source_t *src, const char *path) {
    long n;
    memset(f, 0, sizeof *f);
    memset(src, 0, sizeof *src);
    f->fp = fopen(path, "rb");
    if (!f->fp) return -1;
    if (fseek(f->fp, 0, SEEK_END) != 0) { fclose(f->fp); f->fp = NULL; return -1; }
    n = ftell(f->fp);
    if (n < 0) { fclose(f->fp); f->fp = NULL; return -1; }
    if (fseek(f->fp, 0, SEEK_SET) != 0) { fclose(f->fp); f->fp = NULL; return -1; }
    src->read = file_read;
    src->size = (uint32_t)n;
    src->xip_base = NULL;
    src->ctx = f;
    return 0;
}

static void file_source_close(file_src_t *f, media_source_t *src) {
    if (f->fp) fclose(f->fp);
    f->fp = NULL;
    src->read = NULL;
    src->ctx = NULL;
    src->size = 0;
}

/* ----------------------------------------------------------------------- */
/* expectations                                                            */
/* ----------------------------------------------------------------------- */
#define MAX_ROWS 64

typedef struct {
    char name[160];
    char format[16];
    char title[128];
    char artist[128];
    char album[128];
    char album_artist[128];
    char genre[128];
    unsigned track, track_total, disc, disc_total, year;
    unsigned duration_ms, sample_rate, channels, bits, bitrate;
    unsigned audio_offset, audio_size;
    char art_enc[16];
    char art_type[16];
    long art_off, art_size;
    unsigned art_w, art_h, inner_off, inner_size;
} row_t;

static const char *const tsv_header =
    "name\tformat\ttitle\tartist\talbum\talbum_artist\tgenre\ttrack\ttrack_total"
    "\tdisc\tdisc_total\tyear\tduration_ms\tsample_rate\tchannels\tbits\tbitrate_kbps"
    "\taudio_offset\taudio_size\tart_enc\tart_type\tart_off\tart_size\tart_w\tart_h"
    "\tinner_off\tinner_size";

static unsigned failures;
static unsigned checks;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            failures++;                                                        \
            printf("    FAIL %s:%d: ", __FILE__, __LINE__);                    \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

static void unescape(char *s) {
    char *d = s;
    for (char *p = s; *p; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 't') *d++ = '\t';
            else if (*p == 'n') *d++ = '\n';
            else *d++ = *p;
        } else {
            *d++ = *p;
        }
    }
    *d = '\0';
}

static unsigned split_tabs(char *line, char **out, unsigned max) {
    unsigned n = 0;
    char *p = line;

    while (n < max) {
        out[n++] = p;
        p = strchr(p, '\t');
        if (!p) break;
        *p++ = '\0';
    }
    return n;
}

static unsigned parse_u(const char *s) { return (unsigned)strtoul(s, NULL, 10); }

static void join_path(char *dst, size_t cap, const char *dir, const char *name) {
    size_t n = strlen(dir), m;
    if (n > cap - 1) n = cap - 1;
    memcpy(dst, dir, n);
    dst[n] = 0;
    if (n + 1 < cap) {
        dst[n++] = '/';
        dst[n] = 0;
    }
    m = strlen(name);
    if (m > cap - n - 1) m = cap - n - 1;
    memcpy(dst + n, name, m);
    dst[n + m] = 0;
}

static long parse_l(const char *s) { return strtol(s, NULL, 10); }

static int load_expected(const char *path, row_t *rows, unsigned max) {
    FILE *fp = fopen(path, "rb");
    char line[2048];
    char hdr[2048];
    char *cols[32];
    unsigned ncols, count = 0;

    if (!fp) return -1;
    if (!fgets(hdr, (int)sizeof hdr, fp)) { fclose(fp); return -1; }
    {
        size_t n = strlen(hdr);
        while (n && (hdr[n - 1] == '\n' || hdr[n - 1] == '\r')) hdr[--n] = '\0';
    }
    if (strcmp(hdr, tsv_header) != 0) {
        printf("unexpected expected.tsv header: %s\n", hdr);
        fclose(fp);
        return -1;
    }
    ncols = split_tabs(hdr, cols, 32);
    if (ncols != 27) {
        printf("unexpected expected.tsv column count %u\n", ncols);
        fclose(fp);
        return -1;
    }
    (void)cols;

    while (count < max && fgets(line, (int)sizeof line, fp)) {
        char *v[32];
        unsigned n;
        size_t len = strlen(line);

        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == 0) continue;
        n = split_tabs(line, v, 32);
        if (n < 27) continue;
        for (unsigned i = 0; i < n; i++) unescape(v[i]);
        memset(&rows[count], 0, sizeof rows[count]);
        snprintf(rows[count].name, sizeof rows[count].name, "%s", v[0]);
        snprintf(rows[count].format, sizeof rows[count].format, "%s", v[1]);
        snprintf(rows[count].title, sizeof rows[count].title, "%s", v[2]);
        snprintf(rows[count].artist, sizeof rows[count].artist, "%s", v[3]);
        snprintf(rows[count].album, sizeof rows[count].album, "%s", v[4]);
        snprintf(rows[count].album_artist, sizeof rows[count].album_artist, "%s", v[5]);
        snprintf(rows[count].genre, sizeof rows[count].genre, "%s", v[6]);
        rows[count].track = parse_u(v[7]);
        rows[count].track_total = parse_u(v[8]);
        rows[count].disc = parse_u(v[9]);
        rows[count].disc_total = parse_u(v[10]);
        rows[count].year = parse_u(v[11]);
        rows[count].duration_ms = parse_u(v[12]);
        rows[count].sample_rate = parse_u(v[13]);
        rows[count].channels = parse_u(v[14]);
        rows[count].bits = parse_u(v[15]);
        rows[count].bitrate = parse_u(v[16]);
        rows[count].audio_offset = parse_u(v[17]);
        rows[count].audio_size = parse_u(v[18]);
        snprintf(rows[count].art_enc, sizeof rows[count].art_enc, "%s", v[19]);
        snprintf(rows[count].art_type, sizeof rows[count].art_type, "%s", v[20]);
        rows[count].art_off = parse_l(v[21]);
        rows[count].art_size = parse_l(v[22]);
        rows[count].art_w = parse_u(v[23]);
        rows[count].art_h = parse_u(v[24]);
        rows[count].inner_off = parse_u(v[25]);
        rows[count].inner_size = parse_u(v[26]);
        count++;
    }
    fclose(fp);
    return (int)count;
}

/* ----------------------------------------------------------------------- */
/* helpers                                                                 */
/* ----------------------------------------------------------------------- */
static const char *fmt_name(uint8_t f) {
    switch (f) {
    case MEDIA_FMT_MP3: return "mp3";
    case MEDIA_FMT_FLAC: return "flac";
    case MEDIA_FMT_WAV: return "wav";
    case MEDIA_FMT_OGG_VORBIS: return "ogg_vorbis";
    case MEDIA_FMT_OGG_OPUS: return "ogg_opus";
    default: return "unknown";
    }
}

static const char *enc_name(uint8_t e) {
    switch (e) {
    case MEDIA_ART_ENC_RAW: return "raw";
    case MEDIA_ART_ENC_ID3_UNSYNC: return "id3_unsync";
    case MEDIA_ART_ENC_BASE64: return "base64";
    default: return "none";
    }
}

static const char *art_name(uint8_t t) {
    switch (t) {
    case MEDIA_ART_JPEG: return "jpeg";
    case MEDIA_ART_PNG: return "png";
    case MEDIA_ART_OTHER: return "other";
    default: return "none";
    }
}

static int art_type_value(const char *s) {
    if (strcmp(s, "jpeg") == 0) return MEDIA_ART_JPEG;
    if (strcmp(s, "png") == 0) return MEDIA_ART_PNG;
    if (strcmp(s, "other") == 0) return MEDIA_ART_OTHER;
    return MEDIA_ART_NONE;
}

/* Read [off, off+size) of the source into a malloc'd buffer. */
static uint8_t *read_range(const media_source_t *src, uint32_t off, uint32_t size) {
    uint8_t *buf;

    if (off > src->size || size > src->size - off) return NULL;
    buf = (uint8_t *)malloc(size ? size : 1);
    if (!buf) return NULL;
    if (size && src->read(src->ctx, off, buf, size) != (int32_t)size) {
        free(buf);
        return NULL;
    }
    return buf;
}

static uint32_t deunsync(uint8_t *buf, uint32_t size) {
    uint32_t out = 0;
    for (uint32_t i = 0; i < size; i++) {
        buf[out++] = buf[i];
        if (buf[i] == 0xFF && i + 1 < size && buf[i + 1] == 0x00) i++;
    }
    return out;
}

static int b64_value(int ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

static uint32_t b64_decode(const uint8_t *src, uint32_t size, uint8_t *dst) {
    uint32_t out = 0;
    int acc = 0, nbits = 0;

    for (uint32_t i = 0; i < size; i++) {
        int v = b64_value(src[i]);
        if (v < 0) continue;
        acc = (acc << 6) | v;
        nbits += 6;
        if (nbits >= 8) {
            nbits -= 8;
            dst[out++] = (uint8_t)((acc >> nbits) & 0xFF);
        }
    }
    return out;
}

/* Decode the picture into raw image bytes; returns length or 0. */
static uint32_t decode_art(const media_source_t *src, const media_meta_t *m, uint8_t **out) {
    uint8_t *buf;
    uint32_t len;

    *out = NULL;
    if (m->art.type == MEDIA_ART_NONE || m->art.size == 0) return 0;
    buf = read_range(src, m->art.offset, m->art.size);
    if (!buf) return 0;

    if (m->art.encoding == MEDIA_ART_ENC_ID3_UNSYNC) {
        len = deunsync(buf, m->art.size);
        *out = buf;
        return len;
    }
    if (m->art.encoding == MEDIA_ART_ENC_BASE64) {
        uint32_t cap = m->art.size / 4 * 3 + 8;
        uint8_t *dec = (uint8_t *)malloc(cap);
        uint32_t dlen;
        if (!dec) {
            free(buf);
            return 0;
        }
        dlen = b64_decode(buf, m->art.size, dec);
        free(buf);
        if (m->art.inner_offset > dlen || m->art.inner_size > dlen - m->art.inner_offset) {
            free(dec);
            return 0;
        }
        memmove(dec, dec + m->art.inner_offset, m->art.inner_size);
        *out = dec;
        return m->art.inner_size;
    }
    *out = buf;
    return m->art.size;
}

static int check_magic(const uint8_t *p, uint32_t len, uint8_t type) {
    if (type == MEDIA_ART_JPEG)
        return len >= 3 && p[0] == 0xFF && p[1] == 0xD8 &&
               p[len - 2] == 0xFF && p[len - 1] == 0xD9;
    if (type == MEDIA_ART_PNG)
        return len >= 12 && p[0] == 0x89 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G' &&
               memcmp(p + len - 8, "IEND", 4) == 0;
    return len > 0;
}

static void check_bounds(const media_meta_t *m, uint32_t size, const char *what) {
    CHECK(m->audio_offset <= size, "%s audio_offset %u > size %u", what, m->audio_offset, size);
    if (m->audio_offset <= size)
        CHECK(m->audio_size <= size - m->audio_offset, "%s audio_size %u exceeds file", what,
              m->audio_size);
    if (m->art.type != MEDIA_ART_NONE) {
        CHECK(m->art.offset <= size, "%s art.offset %u > size %u", what, m->art.offset, size);
        if (m->art.offset <= size)
            CHECK(m->art.size <= size - m->art.offset, "%s art.size %u exceeds file", what,
                  m->art.size);
        CHECK(m->art.encoding <= MEDIA_ART_ENC_BASE64, "%s art encoding %u", what,
              m->art.encoding);
    }
    CHECK(m->duration_ms < 24u * 3600u * 1000u, "%s absurd duration %u", what, m->duration_ms);
    CHECK(m->sample_rate < 1000000u, "%s absurd sample rate %u", what, m->sample_rate);
    CHECK(m->channels < 64, "%s absurd channels %u", what, m->channels);
    CHECK(memchr(m->title, 0, sizeof m->title) != NULL, "%s title not terminated", what);
    CHECK(memchr(m->artist, 0, sizeof m->artist) != NULL, "%s artist not terminated", what);
    CHECK(memchr(m->album, 0, sizeof m->album) != NULL, "%s album not terminated", what);
    CHECK(memchr(m->genre, 0, sizeof m->genre) != NULL, "%s genre not terminated", what);
}

/* ----------------------------------------------------------------------- */
/* per-file comparison                                                     */
/* ----------------------------------------------------------------------- */
static void compare_row(const char *dir, const row_t *r) {
    char path[512];
    file_src_t fs;
    media_source_t src;
    media_meta_t meta;
    uint8_t *scratch = (uint8_t *)malloc(4096);
    media_status_t st;
    const char *what = r->name;

    join_path(path, sizeof path, dir, r->name);
    printf("  %-30s", r->name);
    if (file_source_open(&fs, &src, path) != 0) {
        printf("ERROR (cannot read %s)\n", path);
        failures++;
        free(scratch);
        return;
    }
    memset(&meta, 0, sizeof meta);
    st = media_meta_parse(&src, r->name, &meta, scratch, 4096);
    if (st != MEDIA_OK) {
        printf("FAIL status %d\n", (int)st);
        failures++;
        file_source_close(&fs, &src);
        free(scratch);
        return;
    }
    printf("ok\n");

    CHECK(strcmp(fmt_name(meta.format), r->format) == 0, "%s: format %s != %s", what,
          fmt_name(meta.format), r->format);
    CHECK(strcmp(meta.title, r->title) == 0, "%s: title '%s' != '%s'", what, meta.title,
          r->title);
    CHECK(strcmp(meta.artist, r->artist) == 0, "%s: artist '%s' != '%s'", what, meta.artist,
          r->artist);
    CHECK(strcmp(meta.album, r->album) == 0, "%s: album '%s' != '%s'", what, meta.album,
          r->album);
    CHECK(strcmp(meta.album_artist, r->album_artist) == 0, "%s: album_artist '%s' != '%s'",
          what, meta.album_artist, r->album_artist);
    CHECK(strcmp(meta.genre, r->genre) == 0, "%s: genre '%s' != '%s'", what, meta.genre,
          r->genre);
    CHECK(meta.track == r->track, "%s: track %u != %u", what, meta.track, r->track);
    CHECK(meta.track_total == r->track_total, "%s: track_total %u != %u", what,
          meta.track_total, r->track_total);
    CHECK(meta.disc == r->disc, "%s: disc %u != %u", what, meta.disc, r->disc);
    CHECK(meta.disc_total == r->disc_total, "%s: disc_total %u != %u", what, meta.disc_total,
          r->disc_total);
    CHECK(meta.year == r->year, "%s: year %u != %u", what, meta.year, r->year);

    {
        unsigned diff = meta.duration_ms > r->duration_ms ? meta.duration_ms - r->duration_ms
                                                          : r->duration_ms - meta.duration_ms;
        CHECK(diff * 100u <= r->duration_ms * 2u + 1u, "%s: duration %u ms != %u ms (>2%%)",
              what, meta.duration_ms, r->duration_ms);
    }
    CHECK(meta.sample_rate == r->sample_rate, "%s: sample_rate %u != %u", what, meta.sample_rate,
          r->sample_rate);
    CHECK(meta.channels == r->channels, "%s: channels %u != %u", what, meta.channels,
          r->channels);
    CHECK(meta.bits_per_sample == r->bits, "%s: bits %u != %u", what, meta.bits_per_sample,
          r->bits);
    {
        unsigned diff = meta.bitrate_kbps > r->bitrate ? meta.bitrate_kbps - r->bitrate
                                                       : r->bitrate - meta.bitrate_kbps;
        CHECK(diff * 100u <= r->bitrate * 12u + 200u, "%s: bitrate %u != %u kbps (>12%%)", what,
              meta.bitrate_kbps, r->bitrate);
    }
    CHECK(meta.audio_offset == r->audio_offset, "%s: audio_offset %u != %u", what,
          meta.audio_offset, r->audio_offset);
    CHECK(meta.audio_size == r->audio_size, "%s: audio_size %u != %u", what, meta.audio_size,
          r->audio_size);

    if (strcmp(r->art_enc, "none") == 0) {
        CHECK(meta.art.type == MEDIA_ART_NONE, "%s: unexpected art %s", what,
              art_name(meta.art.type));
    } else {
        CHECK(meta.art.type == art_type_value(r->art_type), "%s: art type %s != %s", what,
              art_name(meta.art.type), r->art_type);
        CHECK(strcmp(enc_name(meta.art.encoding), r->art_enc) == 0, "%s: art enc %s != %s",
              what, enc_name(meta.art.encoding), r->art_enc);
        if (r->art_off >= 0)
            CHECK(meta.art.offset == (uint32_t)r->art_off, "%s: art offset %u != %ld", what,
                  meta.art.offset, r->art_off);
        if (r->art_size >= 0)
            CHECK(meta.art.size == (uint32_t)r->art_size, "%s: art size %u != %ld", what,
                  meta.art.size, r->art_size);
        if (meta.art.encoding == MEDIA_ART_ENC_BASE64) {
            CHECK(meta.art.inner_offset == r->inner_off, "%s: inner_offset %u != %u", what,
                  meta.art.inner_offset, r->inner_off);
            CHECK(meta.art.inner_size == r->inner_size, "%s: inner_size %u != %u", what,
                  meta.art.inner_size, r->inner_size);
        }
        CHECK(meta.art.width == r->art_w, "%s: art width %u != %u", what, meta.art.width,
              r->art_w);
        CHECK(meta.art.height == r->art_h, "%s: art height %u != %u", what, meta.art.height,
              r->art_h);

        if (strcmp(r->art_type, "other") != 0) {
            uint8_t *img = NULL;
            uint32_t len = decode_art(&src, &meta, &img);
            CHECK(len > 0 && img != NULL, "%s: picture could not be decoded", what);
            if (img) {
                CHECK(check_magic(img, len, meta.art.type), "%s: picture magic/end mismatch "
                      "(%s, %u bytes)", what, art_name(meta.art.type), len);
                if (r->art_enc[0] == 'b' && r->inner_size)
                    CHECK(len == r->inner_size, "%s: decoded picture %u != %u", what, len,
                          r->inner_size);
                free(img);
            }
        }
    }

    check_bounds(&meta, src.size, what);

    /* the documented minimum scratch must produce the same answer */
    {
        uint8_t *small = (uint8_t *)malloc(MEDIA_META_SCRATCH_MIN);
        media_meta_t m2;
        media_status_t st2;
        memset(&m2, 0, sizeof m2);
        st2 = media_meta_parse(&src, r->name, &m2, small, MEDIA_META_SCRATCH_MIN);
        CHECK(st2 == MEDIA_OK, "%s: 2048-byte scratch status %d", what, (int)st2);
        if (st2 == MEDIA_OK) {
            CHECK(strcmp(m2.title, meta.title) == 0, "%s: 2048-byte scratch title differs", what);
            CHECK(m2.audio_offset == meta.audio_offset, "%s: 2048-byte scratch audio_offset", what);
            CHECK(m2.art.offset == meta.art.offset && m2.art.size == meta.art.size,
                  "%s: 2048-byte scratch art ref", what);
        }
        free(small);
    }

    file_source_close(&fs, &src);
    free(scratch);
}

/* ----------------------------------------------------------------------- */
/* robustness                                                              */
/* ----------------------------------------------------------------------- */
static uint32_t rng_state = 0x12345678u;

static uint32_t rng(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void parse_buf(const char *label, const uint8_t *data, uint32_t size,
                      uint8_t *scratch, size_t scratch_len) {
    mem_media_t m;
    media_meta_t meta;
    media_status_t st;

    mem_use(&m, (uint8_t *)data, size);
    memset(&meta, 0, sizeof meta);
    st = media_meta_parse(&m.src, label, &meta, scratch, scratch_len);
    CHECK(st == MEDIA_OK || st == MEDIA_ERR_UNSUPPORTED || st == MEDIA_ERR_CORRUPT ||
              st == MEDIA_ERR_IO || st == MEDIA_ERR_SCRATCH,
          "%s: bad status %d", label, (int)st);
    check_bounds(&meta, size, label);
}

static void fuzz_file(const char *dir, const char *name) {
    char path[512];
    mem_media_t m;
    uint8_t *scratch = (uint8_t *)malloc(4096);
    uint32_t *lens;
    unsigned n_lens = 10;

    {
        const char *env = getenv("META_FUZZ_TRUNC");
        if (env) {
            unsigned v = (unsigned)strtoul(env, NULL, 10);
            if (v > 0 && v < 4096) n_lens = v;
        }
    }
    join_path(path, sizeof path, dir, name);
    if (mem_load(&m, path) != 0) {
        printf("  fuzz %-24s ERROR loading\n", name);
        failures++;
        free(scratch);
        return;
    }
    lens = (uint32_t *)malloc(sizeof(uint32_t) * n_lens);
    for (unsigned i = 0; i < n_lens; i++) {
        lens[i] = i < 2 ? i : (rng() % (m.src.size + 1));
        parse_buf(name, m.file.data, lens[i], scratch, 4096);
    }
    /* scratch buffer exactly at the documented minimum, and one byte less */
    parse_buf(name, m.file.data, m.src.size, scratch, MEDIA_META_SCRATCH_MIN);
    {
        uint8_t *small = (uint8_t *)malloc(MEDIA_META_SCRATCH_MIN - 1);
        media_meta_t meta;
        media_status_t st;
        memset(&meta, 0, sizeof meta);
        st = media_meta_parse(&m.src, name, &meta, small, MEDIA_META_SCRATCH_MIN - 1);
        CHECK(st == MEDIA_ERR_SCRATCH, "%s: small scratch returned %d", name, (int)st);
        free(small);
    }
    /* mutated copy */
    {
        uint8_t *copy = (uint8_t *)malloc(m.src.size ? m.src.size : 1);
        if (copy) {
            memcpy(copy, m.file.data, m.src.size);
            for (unsigned k = 0; k < 8 && m.src.size > 0; k++)
                copy[rng() % m.src.size] ^= (uint8_t)(1u << (rng() % 8));
            parse_buf(name, copy, m.src.size, scratch, 4096);
            free(copy);
        }
    }
    printf("  fuzz %-30s %u truncations + scratch + mutation: ok\n", name, n_lens);
    free(lens);
    free(scratch);
    mem_free(&m);
}

static void fuzz_garbage(void) {
    uint8_t *scratch = (uint8_t *)malloc(4096);
    static const char *const magics[] = {
        "ID3\x04\x00\x00\x00\x00\x00\x00",
        "ID3\x03\x00\x80\x00\x00\x00\x01",
        "ID3\x02\x00\x00\x00\x00\x04",
        "fLaC\x00\x00\x00\x22",
        "RIFF\xff\xff\xff\xffWAVE",
        "OggS\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x01\xff",
        "\xff\xfb\x90\x00",
    };

    unsigned iters = 96;
    {
        const char *env = getenv("META_FUZZ_ITERS");
        if (env) iters = (unsigned)strtoul(env, NULL, 10);
        if (iters > 200000) iters = 200000;
    }

    for (unsigned i = 0; i < iters; i++) {
        uint32_t size = rng() % 8192;
        uint8_t *buf = (uint8_t *)malloc(size ? size : 1);
        if (!buf) continue;
        for (uint32_t k = 0; k < size; k++) buf[k] = (uint8_t)rng();
        parse_buf("garbage", buf, size, scratch, 4096);
        free(buf);
    }
    for (unsigned i = 0; i < iters / 2; i++) {
        const char *magic = magics[i % (sizeof magics / sizeof magics[0])];
        size_t mlen = (magic[0] == 'O' && magic[1] == 'g') ? 28 : strlen(magic);
        uint32_t extra = rng() % 4096;
        uint32_t size = (uint32_t)mlen + extra;
        uint8_t *buf = (uint8_t *)malloc(size ? size : 1);
        if (!buf) continue;
        memcpy(buf, magic, mlen);
        for (uint32_t k = (uint32_t)mlen; k < size; k++) buf[k] = (uint8_t)rng();
        parse_buf("magic+garbage", buf, size, scratch, 4096);
        free(buf);
    }
    printf("  fuzz random garbage (%u) + magic payloads (%u): ok\n", iters, iters / 2);
    free(scratch);
}

/* ----------------------------------------------------------------------- */
/* API edge cases                                                          */
/* ----------------------------------------------------------------------- */
static void api_checks(const char *dir) {
    char path[512];
    mem_media_t m;
    media_meta_t meta;
    uint8_t *scratch = (uint8_t *)malloc(4096);

    printf("  api edge cases\n");
    snprintf(path, sizeof path, "%s/%s", dir, "mp3_notags.mp3");
    if (mem_load(&m, path) == 0) {
        memset(&meta, 0, sizeof meta);
        CHECK(media_meta_parse(&m.src, NULL, &meta, scratch, 4096) == MEDIA_OK,
              "NULL filename should still parse");
        CHECK(meta.title[0] == '\0', "NULL filename should not invent a title");
        CHECK(media_meta_parse(NULL, "x", &meta, scratch, 4096) == MEDIA_ERR_IO,
              "NULL source");
        CHECK(media_meta_parse(&m.src, "x", NULL, scratch, 4096) == MEDIA_ERR_IO,
              "NULL output");
        CHECK(media_meta_parse(&m.src, "x", &meta, NULL, 4096) == MEDIA_ERR_SCRATCH,
              "NULL scratch");
        mem_free(&m);
    }
    {
        uint8_t empty[1] = {0};
        mem_use(&m, empty, 0);
        memset(&meta, 0, sizeof meta);
        CHECK(media_meta_parse(&m.src, "empty.mp3", &meta, scratch, 4096) ==
                  MEDIA_ERR_UNSUPPORTED,
              "empty file");
    }
    {
        mem_media_t bad;
        memset(&bad, 0, sizeof bad);
        bad.src.read = NULL;
        memset(&meta, 0, sizeof meta);
        CHECK(media_meta_parse(&bad.src, "x", &meta, scratch, 4096) == MEDIA_ERR_IO,
              "source without read callback");
    }
    CHECK(strcmp(media_format_name(MEDIA_FMT_MP3), "MP3") == 0, "format name MP3");
    CHECK(strcmp(media_format_name(MEDIA_FMT_FLAC), "FLAC") == 0, "format name FLAC");
    CHECK(strcmp(media_format_name(MEDIA_FMT_WAV), "WAV") == 0, "format name WAV");
    CHECK(strcmp(media_format_name(MEDIA_FMT_OGG_VORBIS), "Ogg Vorbis") == 0, "format name vorbis");
    CHECK(strcmp(media_format_name(MEDIA_FMT_OGG_OPUS), "Ogg Opus") == 0, "format name opus");
    CHECK(strcmp(media_format_name(MEDIA_FMT_UNKNOWN), "unknown") == 0,
          "format name unknown");
    free(scratch);
}

/* Build a synthetic ID3v2.4 tag: extended header (syncsafe size) + footer. */
static void synth_v24_tag_checks(const char *dir) {
    char path[512];
    mem_media_t m;
    media_meta_t meta;
    uint8_t *scratch = (uint8_t *)malloc(4096);
    uint8_t tag[64];
    uint8_t *file;
    uint32_t n = 0, body_size;
    static const uint8_t ext[6] = {0x00, 0x00, 0x00, 0x06, 0x01, 0x00};
    /* TIT2, syncsafe size 3, no flags, enc 3 + "Hi" */
    static const uint8_t frame[13] = {'T', 'I', 'T', '2', 0x00, 0x00, 0x00, 0x03,
                                      0x00, 0x00, 0x03, 'H', 'i'};

    printf("  synthetic ID3v2.4 extended header + footer\n");
    body_size = sizeof ext + sizeof frame; /* 19 */
    tag[0] = 'I'; tag[1] = 'D'; tag[2] = '3';
    tag[3] = 4; tag[4] = 0; tag[5] = 0x40 | 0x10;
    tag[6] = 0; tag[7] = 0; tag[8] = 0; tag[9] = (uint8_t)body_size;
    memcpy(tag + 10, ext, sizeof ext);
    memcpy(tag + 10 + sizeof ext, frame, sizeof frame);
    memcpy(tag + 10 + body_size, "3DI", 3);
    tag[13 + body_size] = 4;
    tag[14 + body_size] = 0;
    tag[15 + body_size] = 0x40 | 0x10;
    tag[16 + body_size] = 0;
    tag[17 + body_size] = 0;
    tag[18 + body_size] = 0;
    tag[19 + body_size] = (uint8_t)body_size;
    n = 10 + body_size + 10;

    join_path(path, sizeof path, dir, "mp3_notags.mp3");
    if (mem_load(&m, path) != 0) {
        printf("    cannot load audio payload\n");
        failures++;
        free(scratch);
        return;
    }
    file = (uint8_t *)malloc(n + m.src.size);
    if (!file) {
        mem_free(&m);
        free(scratch);
        return;
    }
    memcpy(file, tag, n);
    memcpy(file + n, m.file.data, m.src.size);
    {
        mem_media_t synth;
        mem_use(&synth, file, n + m.src.size);
        memset(&meta, 0, sizeof meta);
        CHECK(media_meta_parse(&synth.src, "synth.mp3", &meta, scratch, 4096) == MEDIA_OK,
              "synthetic v2.4 tag parse");
        CHECK(strcmp(meta.title, "Hi") == 0, "synthetic v2.4 title '%s'", meta.title);
        CHECK(meta.format == MEDIA_FMT_MP3, "synthetic v2.4 format");
        CHECK(meta.audio_offset == n, "synthetic v2.4 audio_offset %u != %u", meta.audio_offset,
              n);
        check_bounds(&meta, n + m.src.size, "synth.mp3");
    }
    free(file);
    mem_free(&m);
    free(scratch);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "test_media";
    char tsv[512];
    row_t rows[MAX_ROWS];
    int n;

    snprintf(tsv, sizeof tsv, "%s/expected.tsv", dir);
    n = load_expected(tsv, rows, MAX_ROWS);
    if (n <= 0) {
        printf("cannot read %s (run scripts/gen_test_media.py first)\n", tsv);
        return 2;
    }

    printf("metadata checks (%d files)\n", n);
    for (int i = 0; i < n; i++) compare_row(dir, &rows[i]);
    api_checks(dir);
    synth_v24_tag_checks(dir);

    printf("robustness\n");
    for (int i = 0; i < n; i++) fuzz_file(dir, rows[i].name);
    fuzz_garbage();

    printf("\n%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
