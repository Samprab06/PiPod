/*
 * Host test for lib/media/media_art.c (album art decode) and the TJpgDec
 * configuration in third_party/tjpgd/tjpgdcnf.h.
 *
 * Build (MSYS2 UCRT64 gcc, from the repo root):
 *   gcc -std=c11 -O2 -Wall -Wextra -I lib/media -I third_party/tjpgd \
 *       -c lib/media/media_art.c -o %TEMP%/media_art.o
 *   gcc -std=c11 -O2 -w -I third_party/tjpgd \
 *       -c third_party/tjpgd/tjpgd.c -o %TEMP%/tjpgd.o
 *   gcc -std=c11 -O2 -Wall -Wextra -I lib/media -I third_party/tjpgd \
 *       lib/media/test/art_host_test.c %TEMP%/media_art.o %TEMP%/tjpgd.o \
 *       -o %TEMP%/art_host_test.exe
 *   %TEMP%/art_host_test.exe
 *
 * Fixtures are generated on the fly with Python + Pillow by
 * lib/media/test/gen_art_fixtures.py (python -I, so the user's site-packages
 * are not used); the reference is Pillow itself: centre crop to a square,
 * Image.BOX resize to 120x120, quantised to RGB565. Side-by-side PNGs land in
 * lib/media/test/out/ for eyeballing.
 *
 * Pass the repo root as argv[1] when the executable is run from elsewhere.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "media_art.h"
#include "media_source.h"

#if defined(_WIN32) && defined(__MINGW32__)
/* Same MinGW quirk as media_art.c: tjpgd.h's pre-C99 typedef block. */
#include <stdint.h>
#include <string.h>
#pragma push_macro("_WIN32")
#undef _WIN32
#include "tjpgd.h"
#pragma pop_macro("_WIN32")
#else
#include "tjpgd.h"
#endif

/* -------------------------------------------------------------------------- */
/* Check helpers                                                              */
/* -------------------------------------------------------------------------- */

static int g_checks;
static int g_failures;

#define CHECK(cond)                                                       \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(cond)) {                                                    \
            g_failures++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                 \
    } while (0)

#define CHECK_EQ(actual, expected)                                                           \
    do {                                                                                     \
        long a_ = (long)(actual);                                                            \
        long e_ = (long)(expected);                                                          \
        g_checks++;                                                                          \
        if (a_ != e_) {                                                                      \
            g_failures++;                                                                    \
            printf("FAIL %s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #actual, a_, \
                   e_);                                                                      \
        }                                                                                    \
    } while (0)

#define CHECK_MSG(cond, ...)              \
    do {                                  \
        g_checks++;                       \
        if (!(cond)) {                    \
            g_failures++;                 \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);          \
            printf("\n");                 \
        }                                 \
    } while (0)

/* -------------------------------------------------------------------------- */
/* Paths, files, in-memory media source                                       */
/* -------------------------------------------------------------------------- */

static char g_dir[512];  /* lib/media/test */
static char g_fix[512];  /* lib/media/test/fixtures */
static char g_out[512];  /* lib/media/test/out */
static char g_repo[512];

static void path_join(char *dst, size_t cap, const char *a, const char *b);

static void setup_paths(const char *argv1)
{
    const char *self = __FILE__;
    char *slash;

    if (argv1 != NULL && argv1[0] != '\0') {
        snprintf(g_repo, sizeof g_repo, "%s", argv1);
        path_join(g_dir, sizeof g_dir, g_repo, "/lib/media/test");
    } else {
        snprintf(g_dir, sizeof g_dir, "%s", self);
        slash = strrchr(g_dir, '/');
        if (slash == NULL) slash = strrchr(g_dir, '\\');
        if (slash != NULL) *slash = '\0';
        else snprintf(g_dir, sizeof g_dir, ".");
        path_join(g_repo, sizeof g_repo, g_dir, "/../../..");
    }
    path_join(g_fix, sizeof g_fix, g_dir, "/fixtures");
    path_join(g_out, sizeof g_out, g_dir, "/out");
}

/** Join two paths into @p dst without the -Wformat-truncation noise of snprintf. */
static void path_join(char *dst, size_t cap, const char *a, const char *b)
{
    size_t na = strlen(a);
    size_t nb = strlen(b);

    if (na > cap - 1u) na = cap - 1u;
    if (nb > cap - 1u - na) nb = cap - 1u - na;
    memcpy(dst, a, na);
    memcpy(dst + na, b, nb);
    dst[na + nb] = '\0';
}

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *fh = fopen(path, "rb");
    uint8_t *buf;
    long size;

    if (fh == NULL) return NULL;
    if (fseek(fh, 0, SEEK_END) != 0 || (size = ftell(fh)) < 0 || fseek(fh, 0, SEEK_SET) != 0) {
        fclose(fh);
        return NULL;
    }
    buf = (uint8_t *)malloc((size_t)size + 1u);
    if (buf == NULL || fread(buf, 1, (size_t)size, fh) != (size_t)size) {
        free(buf);
        fclose(fh);
        return NULL;
    }
    fclose(fh);
    buf[size] = 0;
    if (len != NULL) *len = (size_t)size;
    return buf;
}

static int write_file(const char *path, const void *data, size_t len)
{
    FILE *fh = fopen(path, "wb");
    int ok;

    if (fh == NULL) return 0;
    ok = fwrite(data, 1, len, fh) == len;
    fclose(fh);
    return ok;
}

/** media_source_t over a file held in RAM. */
typedef struct {
    const uint8_t *data;
    uint32_t size;
    int fail; /**< make every read() fail with -1 */
} mem_file_t;

static int32_t mem_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
    mem_file_t *f = (mem_file_t *)ctx;

    if (f->fail) return -1;
    if (off >= f->size) return 0;
    if (len > f->size - off) len = f->size - off;
    memcpy(dst, f->data + off, len);
    return (int32_t)len;
}

static void mem_source(media_source_t *src, mem_file_t *file, const uint8_t *data, size_t len)
{
    file->data = data;
    file->size = (uint32_t)len;
    file->fail = 0;
    src->read = mem_read;
    src->size = (uint32_t)len;
    src->xip_base = data;
    src->ctx = file;
}

/* -------------------------------------------------------------------------- */
/* Pixels                                                                     */
/* -------------------------------------------------------------------------- */

static void expand565(uint16_t p, int *r, int *g, int *b)
{
    int r5 = (p >> 11) & 0x1F;
    int g6 = (p >> 5) & 0x3F;
    int b5 = p & 0x1F;

    *r = (r5 << 3) | (r5 >> 2);
    *g = (g6 << 2) | (g6 >> 4);
    *b = (b5 << 3) | (b5 >> 2);
}

static int luma(uint16_t p)
{
    int r;
    int g;
    int b;

    expand565(p, &r, &g, &b);
    return (r * 77 + g * 150 + b * 29) >> 8;
}

/* -------------------------------------------------------------------------- */
/* Fixtures                                                                   */
/* -------------------------------------------------------------------------- */

static uint8_t g_work[MEDIA_ART_WORK_SIZE] __attribute__((aligned(4)));
static uint16_t g_pixels[MEDIA_ART_PIXELS];

typedef struct {
    const char *name;
    const char *file;
    uint8_t type;    /* media_art_type_t */
    uint8_t enc;     /* media_art_enc_t */
    int expect;      /* expected media_art_status_t */
    int compare;     /* compare with fixtures/ref_<name>.rgb565 */
    uint32_t offset; /* file offset of the encoded bytes */
} art_case_t;

static const art_case_t k_cases[] = {
    { "j_120", "j_120.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_300_420", "j_300_420.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_300_444", "j_300_444.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_500", "j_500.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_640x480", "j_640x480.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_wide", "j_wide.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_80", "j_80.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_odd", "j_odd.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_big", "j_big.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_tall", "j_tall.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_pano", "j_pano.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_tiny", "j_tiny.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_gray", "j_gray.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "j_colors", "j_colors.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 0 },
    { "raw_offset", "raw_offset.bin", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_OK, 1, 4096 },
    { "id3_unsync", "id3_unsync.bin", MEDIA_ART_JPEG, MEDIA_ART_ENC_ID3_UNSYNC, MEDIA_ART_OK, 1, 0 },
    { "b64", "b64.bin", MEDIA_ART_JPEG, MEDIA_ART_ENC_BASE64, MEDIA_ART_OK, 1, 0 },
    { "j_progressive", "j_progressive.jpg", MEDIA_ART_JPEG, MEDIA_ART_ENC_RAW, MEDIA_ART_ERR_FORMAT, 0, 0 },
};

#define CASE_COUNT (sizeof k_cases / sizeof k_cases[0])

/** b64.meta: "inner_offset inner_size text_size" written by the generator. */
static int load_b64_meta(uint32_t *inner_offset, uint32_t *inner_size)
{
    char path[640];
    FILE *fh;
    unsigned long a;
    unsigned long b;
    unsigned long c;

    path_join(path, sizeof path, g_fix, "/b64.meta");
    fh = fopen(path, "r");
    if (fh == NULL) return 0;
    if (fscanf(fh, "%lu %lu %lu", &a, &b, &c) != 3) {
        fclose(fh);
        return 0;
    }
    fclose(fh);
    *inner_offset = (uint32_t)a;
    *inner_size = (uint32_t)b;
    return 1;
}

/* -------------------------------------------------------------------------- */
/* Tests                                                                      */
/* -------------------------------------------------------------------------- */

static void test_no_art(void)
{
    media_art_ref_t ref;
    mem_file_t file;
    media_source_t src;

    memset(&ref, 0, sizeof ref);
    mem_source(&src, &file, (const uint8_t *)"", 0);

    printf("-- missing art\n");
    CHECK_EQ(media_art_decode_120(&src, NULL, g_pixels, g_work, sizeof g_work), MEDIA_ART_ERR_NONE);

    ref.type = MEDIA_ART_NONE;
    ref.size = 0;
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work), MEDIA_ART_ERR_NONE);

    ref.type = MEDIA_ART_JPEG;
    ref.size = 0;
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work), MEDIA_ART_ERR_NONE);
}

static void test_bad_arguments(void)
{
    media_art_ref_t ref;
    mem_file_t file;
    media_source_t src;
    uint8_t tmp = 0;

    memset(&ref, 0, sizeof ref);
    mem_source(&src, &file, &tmp, 1);
    ref.type = MEDIA_ART_JPEG;
    ref.size = 1;

    printf("-- argument validation\n");
    CHECK_EQ(media_art_decode_120(NULL, &ref, g_pixels, g_work, sizeof g_work), MEDIA_ART_ERR_DECODE);
    CHECK_EQ(media_art_decode_120(&src, &ref, NULL, g_work, sizeof g_work), MEDIA_ART_ERR_DECODE);
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, NULL, sizeof g_work), MEDIA_ART_ERR_DECODE);
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, MEDIA_ART_WORK_SIZE - 1u),
             MEDIA_ART_ERR_DECODE);
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work + 1, sizeof g_work),
             MEDIA_ART_ERR_DECODE);
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work + 1, sizeof g_work - 1u),
             MEDIA_ART_ERR_DECODE);

    /* PNG type is rejected before any I/O. */
    ref.type = MEDIA_ART_PNG;
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work), MEDIA_ART_ERR_FORMAT);
    ref.type = MEDIA_ART_OTHER;
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work), MEDIA_ART_ERR_FORMAT);
}

static void test_unsupported_streams(void)
{
    media_art_ref_t ref;
    mem_file_t file;
    media_source_t src;
    uint8_t *png;
    size_t png_len = 0;
    uint8_t *prog;
    size_t prog_len = 0;
    uint8_t junk[64];
    char path[640];
    size_t i;

    printf("-- unsupported streams\n");

    path_join(path, sizeof path, g_fix, "/p_art.png");
    png = read_file(path, &png_len);
    CHECK(png != NULL);
    if (png != NULL) {
        mem_source(&src, &file, png, png_len);
        memset(&ref, 0, sizeof ref);
        ref.type = MEDIA_ART_JPEG; /* lie: the SOI sniff must catch the PNG */
        ref.size = (uint32_t)png_len;
        CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work),
                 MEDIA_ART_ERR_FORMAT);
        free(png);
    }

    path_join(path, sizeof path, g_fix, "/j_progressive.jpg");
    prog = read_file(path, &prog_len);
    CHECK(prog != NULL);
    if (prog != NULL) {
        mem_source(&src, &file, prog, prog_len);
        memset(&ref, 0, sizeof ref);
        ref.type = MEDIA_ART_JPEG;
        ref.size = (uint32_t)prog_len;
        CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work),
                 MEDIA_ART_ERR_FORMAT);
        /* Truncated stream: no EOI, must not crash and must report FORMAT. */
        ref.size = 200;
        CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work),
                 MEDIA_ART_ERR_FORMAT);
        /* Reference pointing past EOF. */
        ref.offset = (uint32_t)prog_len - 10u;
        ref.size = 100;
        CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work),
                 MEDIA_ART_ERR_FORMAT);
        free(prog);
    }

    for (i = 0; i < sizeof junk; i++) junk[i] = (uint8_t)(i * 37u);
    mem_source(&src, &file, junk, sizeof junk);
    memset(&ref, 0, sizeof ref);
    ref.type = MEDIA_ART_JPEG;
    ref.size = (uint32_t)sizeof junk;
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work),
             MEDIA_ART_ERR_FORMAT);
}

static void test_io_error(void)
{
    media_art_ref_t ref;
    mem_file_t file;
    media_source_t src;
    uint8_t *data;
    size_t len = 0;
    char path[640];

    printf("-- I/O error\n");
    path_join(path, sizeof path, g_fix, "/j_120.jpg");
    data = read_file(path, &len);
    CHECK(data != NULL);
    if (data == NULL) return;

    mem_source(&src, &file, data, len);
    file.fail = 1;
    memset(&ref, 0, sizeof ref);
    ref.type = MEDIA_ART_JPEG;
    ref.size = (uint32_t)len;
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work), MEDIA_ART_ERR_IO);
    free(data);
}

static double channel_mae(const uint16_t *got, const uint8_t *ref_le, double mae_ch[3],
                          uint32_t *max_err)
{
    double sum[3] = { 0.0, 0.0, 0.0 };
    uint32_t worst = 0;
    unsigned i;

    for (i = 0; i < MEDIA_ART_PIXELS; i++) {
        uint16_t rp = (uint16_t)(ref_le[2u * i] | ((uint16_t)ref_le[2u * i + 1u] << 8));
        int gr;
        int gg;
        int gb;
        int rr;
        int rg;
        int rb;
        int d;

        expand565(got[i], &gr, &gg, &gb);
        expand565(rp, &rr, &rg, &rb);
        d = gr - rr;
        if (d < 0) d = -d;
        sum[0] += (double)d;
        if ((uint32_t)d > worst) worst = (uint32_t)d;
        d = gg - rg;
        if (d < 0) d = -d;
        sum[1] += (double)d;
        if ((uint32_t)d > worst) worst = (uint32_t)d;
        d = gb - rb;
        if (d < 0) d = -d;
        sum[2] += (double)d;
        if ((uint32_t)d > worst) worst = (uint32_t)d;
    }
    for (i = 0; i < 3; i++) mae_ch[i] = sum[i] / (double)MEDIA_ART_PIXELS;
    if (max_err != NULL) *max_err = worst;
    return (mae_ch[0] + mae_ch[1] + mae_ch[2]) / 3.0;
}

static double now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0.0;
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static void test_cases(void)
{
    uint32_t b64_offset = 0;
    uint32_t b64_size = 0;
    size_t i;

    printf("-- decode fixtures (reference: Pillow centre crop + BOX -> RGB565)\n");
    if (!load_b64_meta(&b64_offset, &b64_size)) {
        printf("FAIL: fixtures/b64.meta missing or malformed\n");
        g_failures++;
    }

    for (i = 0; i < CASE_COUNT; i++) {
        const art_case_t *tc = &k_cases[i];
        media_art_ref_t ref;
        mem_file_t file;
        media_source_t src;
        uint8_t *data;
        size_t len = 0;
        char path[640];
        media_art_status_t st;
        double t0;
        double t1;
        double best = 1e9;
        int run;

        path_join(path, sizeof path, g_fix, "/");
        strncat(path, tc->file, sizeof path - strlen(path) - 1u);
        data = read_file(path, &len);
        if (data == NULL) {
            printf("FAIL: cannot read %s\n", path);
            g_failures++;
            continue;
        }
        mem_source(&src, &file, data, len);

        memset(&ref, 0, sizeof ref);
        ref.type = tc->type;
        ref.encoding = tc->enc;
        ref.offset = tc->offset;
        ref.size = (uint32_t)len - tc->offset;
        if (tc->enc == MEDIA_ART_ENC_BASE64) {
            ref.inner_offset = b64_offset;
            ref.inner_size = b64_size;
        }

        for (run = 0; run < 5; run++) {
            t0 = now_ms();
            st = media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work);
            t1 = now_ms();
            if (t1 - t0 < best) best = t1 - t0;
            if (run == 0) CHECK_MSG(st == tc->expect, "%s: status %d, expected %d", tc->name,
                                    (int)st, tc->expect);
        }

        if (tc->expect != MEDIA_ART_OK) {
            printf("  %-13s %6zu B  -> status %d (expected)\n", tc->name, len, (int)st);
            free(data);
            continue;
        }

        {
            unsigned dark = 0;
            unsigned bright = 0;
            double mae_ch[3];
            double mae;
            uint32_t worst = 0;
            uint8_t *ref_raw;
            char rpath[640];
            unsigned p;

            for (p = 0; p < MEDIA_ART_PIXELS; p++) {
                int l = luma(g_pixels[p]);

                if (l < 8) dark++;
                if (l > 247) bright++;
            }
            CHECK_MSG(dark < MEDIA_ART_PIXELS, "%s: output is entirely black", tc->name);
            CHECK_MSG(bright < MEDIA_ART_PIXELS, "%s: output is entirely white", tc->name);

            path_join(rpath, sizeof rpath, g_fix, "/ref_");
            strncat(rpath, tc->name, sizeof rpath - strlen(rpath) - 1u);
            strncat(rpath, ".rgb565", sizeof rpath - strlen(rpath) - 1u);
            ref_raw = read_file(rpath, &len);
            CHECK_MSG(ref_raw != NULL, "%s: missing reference %s", tc->name, rpath);
            if (ref_raw == NULL) {
                free(data);
                continue;
            }
            CHECK_EQ(len, MEDIA_ART_PIXELS * 2u);
            mae = channel_mae(g_pixels, ref_raw, mae_ch, &worst);
            printf("  %-13s %6u B decoded %6.2f ms (host)  MAE r=%.2f g=%.2f b=%.2f  "
                   "mean=%.2f max=%u\n",
                   tc->name, (unsigned)len, best, mae_ch[0], mae_ch[1], mae_ch[2], mae, worst);
            CHECK_MSG(mae < 6.0, "%s: mean absolute error %.2f >= 6", tc->name, mae);

            /* Raw output for the montage / eyeballing. */
            path_join(path, sizeof path, g_out, "/dec_");
            strncat(path, tc->name, sizeof path - strlen(path) - 1u);
            strncat(path, ".rgb565", sizeof path - strlen(path) - 1u);
            CHECK_MSG(write_file(path, g_pixels, MEDIA_ART_PIXELS * 2u), "write %s", path);
            free(ref_raw);
        }
        free(data);
    }
}

static void test_quadrants(void)
{
    media_art_ref_t ref;
    mem_file_t file;
    media_source_t src;
    uint8_t *data;
    size_t len = 0;
    char path[640];
    static const struct {
        unsigned x;
        unsigned y;
        int r;
        int g;
        int b;
        const char *what;
    } probes[] = {
        { 30, 30, 1, 0, 0, "red" },
        { 90, 30, 0, 1, 0, "green" },
        { 30, 90, 0, 0, 1, "blue" },
        { 90, 90, 1, 1, 1, "white" },
    };
    size_t i;

    printf("-- pixel format (native uint16 RGB565, quadrant colours)\n");
    path_join(path, sizeof path, g_fix, "/j_colors.jpg");
    data = read_file(path, &len);
    CHECK(data != NULL);
    if (data == NULL) return;

    mem_source(&src, &file, data, len);
    memset(&ref, 0, sizeof ref);
    ref.type = MEDIA_ART_JPEG;
    ref.size = (uint32_t)len;
    CHECK_EQ(media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work), MEDIA_ART_OK);

    for (i = 0; i < sizeof probes / sizeof probes[0]; i++) {
        uint16_t p = g_pixels[probes[i].y * MEDIA_ART_SIZE + probes[i].x];
        int r;
        int g;
        int b;

        expand565(p, &r, &g, &b);
        printf("  %-5s at (%u,%u): 0x%04X -> r=%3d g=%3d b=%3d\n", probes[i].what, probes[i].x,
               probes[i].y, p, r, g, b);
        if (probes[i].r && probes[i].g && probes[i].b) {
            CHECK_MSG(r > 180 && g > 180 && b > 180, "white quadrant");
        } else if (probes[i].r) {
            CHECK_MSG(r > 180 && g < 90 && b < 90, "%s: not red", probes[i].what);
        } else if (probes[i].g) {
            CHECK_MSG(g > 150 && r < 110 && b < 110, "%s: not green", probes[i].what);
        } else {
            CHECK_MSG(b > 150 && r < 110 && g < 110, "%s: not blue", probes[i].what);
        }
    }
    free(data);
}

static void test_placeholder(void)
{
    static uint16_t a[MEDIA_ART_PIXELS];
    static uint16_t b[MEDIA_ART_PIXELS];
    unsigned i;
    unsigned diff = 0;
    int head_luma;
    int corner_luma;

    printf("-- placeholder art\n");
    media_art_placeholder_120(a, 0);
    media_art_placeholder_120(b, 0);
    CHECK(memcmp(a, b, sizeof a) == 0);

    media_art_placeholder_120(b, 1);
    CHECK(memcmp(a, b, sizeof a) != 0);

    for (i = 0; i < MEDIA_ART_PIXELS; i++) {
        if (a[i] != a[0]) diff++;
    }
    CHECK_MSG(diff > MEDIA_ART_PIXELS / 2, "placeholder is nearly uniform");

    /* The note head sits around (48, 86); the corners stay dark. */
    head_luma = luma(a[86 * MEDIA_ART_SIZE + 48]);
    corner_luma = luma(a[2]);
    printf("  note head luma %d, corner luma %d, distinct pixels %u\n", head_luma, corner_luma,
           diff);
    CHECK_MSG(head_luma > 150, "note glyph missing (head luma %d)", head_luma);
    CHECK_MSG(corner_luma < 120, "placeholder background too bright (%d)", corner_luma);

    /* Every seed picks a valid palette entry and stays in bounds. */
    for (i = 0; i < 12; i++) {
        media_art_placeholder_120(b, i * 7919u);
    }
}

/* -------------------------------------------------------------------------- */
/* Robustness: garbage and truncated streams must never crash                 */
/* -------------------------------------------------------------------------- */

static uint32_t lcg(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

static int status_sane(media_art_status_t st)
{
    return st <= MEDIA_ART_OK && st >= MEDIA_ART_ERR_IO;
}

static void test_robustness(void)
{
    uint32_t seed = 0x5EED1234u;
    uint8_t *junk = (uint8_t *)malloc(4096);
    uint8_t *jpeg;
    size_t jpeg_len = 0;
    unsigned iter;
    char path[640];

    printf("-- robustness (garbage streams, truncation)\n");
    CHECK(junk != NULL);
    if (junk == NULL) return;

    for (iter = 0; iter < 400; iter++) {
        media_art_ref_t ref;
        mem_file_t file;
        media_source_t src;
        media_art_status_t st;
        uint32_t len = lcg(&seed) % 4096u;
        uint32_t i;

        for (i = 0; i < len; i++) junk[i] = (uint8_t)lcg(&seed);
        if (iter % 3u == 0 && len >= 2) {
            junk[0] = 0xFF;
            junk[1] = 0xD8;
        }
        mem_source(&src, &file, junk, len);
        memset(&ref, 0, sizeof ref);
        ref.type = MEDIA_ART_JPEG;
        ref.encoding = (uint8_t)(iter % 4u);
        ref.offset = (iter % 5u == 0 && len != 0) ? lcg(&seed) % len : 0;
        ref.size = (iter % 7u == 0) ? lcg(&seed) % (len + 1u) : len - ref.offset;
        ref.inner_offset = lcg(&seed) % 64u;
        ref.inner_size = lcg(&seed) % 8192u;

        st = media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work);
        CHECK_MSG(status_sane(st), "iter %u: status %d out of range", iter, (int)st);
    }

    path_join(path, sizeof path, g_fix, "/j_300_420.jpg");
    jpeg = read_file(path, &jpeg_len);
    CHECK(jpeg != NULL);
    if (jpeg != NULL) {
        size_t cut;

        for (cut = 0; cut < jpeg_len; cut += 23) {
            media_art_ref_t ref;
            mem_file_t file;
            media_source_t src;
            media_art_status_t st;

            mem_source(&src, &file, jpeg, jpeg_len);
            memset(&ref, 0, sizeof ref);
            ref.type = MEDIA_ART_JPEG;
            ref.size = (uint32_t)cut;
            st = media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work);
            CHECK_MSG(status_sane(st), "cut %zu: status %d out of range", cut, (int)st);
        }
        free(jpeg);
    }
    free(junk);
}

/* -------------------------------------------------------------------------- */
/* TJpgDec work-pool measurement                                              */
/* -------------------------------------------------------------------------- */

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t pos;
} tiny_in_t;

static size_t tiny_read(JDEC *jd, uint8_t *buf, size_t len)
{
    tiny_in_t *in = (tiny_in_t *)jd->device;
    size_t n = in->size - in->pos;

    if (n > len) n = len;
    if (buf != NULL && n != 0) memcpy(buf, in->data + in->pos, n);
    in->pos += n;
    return n;
}

static int tiny_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    (void)jd;
    (void)bitmap;
    (void)rect;
    return 1;
}

/** True when a pool of exactly @p pool bytes decodes @p data. */
static int try_pool(const uint8_t *data, size_t size, size_t pool)
{
    uint8_t *mem = (uint8_t *)malloc(pool);
    tiny_in_t in;
    JDEC jd;
    JRESULT res;

    if (mem == NULL) return 0;
    in.data = data;
    in.size = size;
    in.pos = 0;
    res = jd_prepare(&jd, tiny_read, mem, pool, &in);
    if (res == JDR_OK) res = jd_decomp(&jd, tiny_out, 0);
    free(mem);
    return res == JDR_OK;
}

/** Smallest 4-byte-multiple pool that decodes @p data, 0 when none. */
static size_t pool_needed(const uint8_t *data, size_t size)
{
    size_t lo = 4;
    size_t hi = 8192;
    size_t mid;

    if (!try_pool(data, size, hi)) return 0;
    while (lo < hi) {
        mid = (lo + hi) / 2u;
        mid = (mid + 3u) & ~(size_t)3u;
        if (mid == hi) break;
        if (try_pool(data, size, mid)) hi = mid;
        else lo = mid + 4u;
    }
    return hi;
}

static void test_work_pool(void)
{
    size_t worst = 0;
    const char *worst_name = "-";
    size_t i;

    printf("-- TJpgDec pool requirement (measured through jd_prepare/jd_decomp)\n");
    for (i = 0; i < CASE_COUNT; i++) {
        const art_case_t *tc = &k_cases[i];
        uint8_t *data;
        size_t len = 0;
        size_t need;
        char path[640];

        if (tc->enc != MEDIA_ART_ENC_RAW || tc->expect != MEDIA_ART_OK) continue;
        path_join(path, sizeof path, g_fix, "/");
        strncat(path, tc->file, sizeof path - strlen(path) - 1u);
        data = read_file(path, &len);
        if (data == NULL) continue;
        need = pool_needed(data, len);
        printf("  %-13s needs %4zu B\n", tc->name, need);
        CHECK_MSG(need != 0, "%s: TJpgDec failed with an 8 KB pool", tc->name);
        CHECK_MSG(need <= MEDIA_ART_WORK_SIZE, "%s: needs %zu B > MEDIA_ART_WORK_SIZE %u",
                  tc->name, need, (unsigned)MEDIA_ART_WORK_SIZE);
        if (need > worst) {
            worst = need;
            worst_name = tc->name;
        }
        free(data);
    }
    printf("  worst fixture: %s at %zu B (MEDIA_ART_WORK_SIZE = %u, slack %u B)\n", worst_name,
           worst, (unsigned)MEDIA_ART_WORK_SIZE, (unsigned)(MEDIA_ART_WORK_SIZE - worst));
    CHECK_MSG(worst <= MEDIA_ART_WORK_SIZE, "measured pool %zu exceeds MEDIA_ART_WORK_SIZE", worst);
}

static void report_timing(void)
{
    const double host_ghz = 3.0;
    const double device_mhz = 150.0;
    size_t i;

    printf("-- decode time (host) and device estimate\n");
    printf("   estimate assumes a %.1f GHz host, %.0f MHz Cortex-M33, similar IPC,\n", host_ghz,
           device_mhz);
    printf("   and ignores flash latency / XIP cache misses (so it is optimistic)\n");
    for (i = 0; i < CASE_COUNT; i++) {
        const art_case_t *tc = &k_cases[i];
        media_art_ref_t ref;
        mem_file_t file;
        media_source_t src;
        uint8_t *data;
        size_t len = 0;
        char path[640];
        double best = 1e9;
        int run;

        if (tc->expect != MEDIA_ART_OK) continue;
        path_join(path, sizeof path, g_fix, "/");
        strncat(path, tc->file, sizeof path - strlen(path) - 1u);
        data = read_file(path, &len);
        if (data == NULL) continue;
        mem_source(&src, &file, data, len);
        memset(&ref, 0, sizeof ref);
        ref.type = tc->type;
        ref.encoding = tc->enc;
        ref.offset = tc->offset;
        ref.size = (uint32_t)len - tc->offset;
        if (tc->enc == MEDIA_ART_ENC_BASE64) {
            uint32_t io = 0;
            uint32_t is = 0;

            (void)load_b64_meta(&io, &is);
            ref.inner_offset = io;
            ref.inner_size = is;
        }
        for (run = 0; run < 11; run++) {
            double t0 = now_ms();
            double t1;

            (void)media_art_decode_120(&src, &ref, g_pixels, g_work, sizeof g_work);
            t1 = now_ms();
            if (t1 - t0 < best) best = t1 - t0;
        }
        printf("  %-13s %7.3f ms host  ~%6.1f ms device  (%5.2f MB/s host)\n", tc->name, best,
               best * (host_ghz * 1000.0 / device_mhz),
               (double)(len - tc->offset) / (best * 1000.0));
        free(data);
    }
}

static void report_ram(void)
{
    printf("-- RAM\n");
    printf("  output      %5u B  (%d x %d RGB565)\n", (unsigned)(MEDIA_ART_PIXELS * 2),
           MEDIA_ART_SIZE, MEDIA_ART_SIZE);
    printf("  TJpgDec     %5u B  (caller-provided pool, MEDIA_ART_WORK_SIZE)\n",
           (unsigned)MEDIA_ART_WORK_SIZE);
    printf("  scaler      <=4096 B on the stack (two 1440 B output-row accumulators, the\n");
    printf("              filtering reader and the JDEC; media_art.c asserts the bound)\n");
    printf("  MCU band    7680 B static (cropped MCU row: at most 240 x 16 RGB565; the\n");
    printf("              upscale path also keeps one carried row)\n");
    printf("  total       <=%5u B  excluding the caller's own frame\n",
           (unsigned)(MEDIA_ART_PIXELS * 2 + MEDIA_ART_WORK_SIZE + 7680 + 4096));
}

/* -------------------------------------------------------------------------- */
/* main                                                                       */
/* -------------------------------------------------------------------------- */

static int generate_fixtures(void)
{
    char cmd[2048];
    int rc;

    snprintf(cmd, sizeof cmd, "python -I \"%s/gen_art_fixtures.py\" --generate \"%s\" \"%s\"", g_dir,
             g_repo, g_fix);
    printf("generating fixtures: %s\n", cmd);
    rc = system(cmd);
    if (rc != 0) {
        printf("FAIL: fixture generation returned %d (python + Pillow required)\n", rc);
        return 0;
    }
    return 1;
}

static void make_montages(void)
{
    char cmd[2048];

    snprintf(cmd, sizeof cmd, "python -I \"%s/gen_art_fixtures.py\" --montage \"%s\"", g_dir, g_out);
    fflush(stdout);
    if (system(cmd) != 0) {
        printf("warning: montage generation failed: %s\n", cmd);
    }
}

int main(int argc, char **argv)
{
    setup_paths(argc > 1 ? argv[1] : NULL);

    printf("media_art host test\n");
    printf("  fixtures: %s\n", g_fix);
    printf("  output:   %s\n", g_out);

    if (!generate_fixtures()) {
        printf("RESULT: %d check(s), %d failure(s)\n", g_checks, g_failures + 1);
        return 1;
    }

    test_no_art();
    test_bad_arguments();
    test_unsupported_streams();
    test_io_error();
    test_cases();
    test_quadrants();
    test_placeholder();
    test_robustness();
    test_work_pool();
    report_timing();
    report_ram();
    make_montages();

    printf("RESULT: %d check(s), %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
