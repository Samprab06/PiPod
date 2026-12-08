/**
 * @file pack_host_test.c
 * @brief Host test for the PPAK packer, the reader and the cache writer.
 *
 * Builds small files, runs scripts/pack_media.py on them, places the pack in
 * the file-backed flash image, then exercises media_pack/media_cache through
 * the exact code the device runs.
 *
 *   gcc -std=c11 -O2 -Wall -Wextra -Ilib/media -Ilib/media/host \
 *       lib/media/test/pack_host_test.c lib/media/media_pack.c \
 *       lib/media/media_cache.c lib/media/host/media_flash_host.c \
 *       -o lib/media/test/pack_host_test.exe
 *   lib/media/test/pack_host_test.exe .
 *
 * Requires Python 3 on PATH. Run it from the repository root (or pass the root
 * as argv[1]). Exit code 0 = all checks passed.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#endif

#include "flash_layout.h"
#include "media_cache.h"
#include "media_pack.h"
#include "media_source.h"
#include "media_flash_host.h"

static int g_failures;
static int g_checks;

static void check(bool condition, const char *what) {
    g_checks++;
    if (!condition) {
        g_failures++;
        printf("FAIL: %s\n", what);
    }
}

static bool join_path(char *dst, size_t cap, const char *a, const char *b) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la + lb + 2u > cap) {
        return false;
    }
    memcpy(dst, a, la);
    dst[la] = '/';
    memcpy(dst + la + 1u, b, lb);
    dst[la + 1u + lb] = '\0';
    return true;
}

static int make_dir(const char *path) {
#if defined(_WIN32)
    return _mkdir(path);
#else
    return mkdir(path, 0777);
#endif
}

static int remove_dir(const char *path) {
#if defined(_WIN32)
    return _rmdir(path);
#else
    return rmdir(path);
#endif
}

static bool write_file(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return false;
    }
    bool ok = size == 0u || fwrite(data, 1, size, f) == size;
    ok = (fclose(f) == 0) && ok;
    return ok;
}

static uint8_t *read_file(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *data = (uint8_t *)malloc((size_t)size + 1u);
    if (data == NULL) {
        fclose(f);
        return NULL;
    }
    if (size > 0 && fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)size;
    return data;
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void make_pattern(uint8_t *buf, size_t size, uint32_t seed) {
    for (size_t i = 0; i < size; i++) {
        buf[i] = (uint8_t)((i * 37u + seed * 101u + (i >> 8) + 11u) & 0xFFu);
    }
}

/* ---- the media fixture ------------------------------------------------ */

typedef struct {
    const char *name; /* relative POSIX path */
    uint32_t size;
    uint32_t seed;
} fixture_file_t;

static const fixture_file_t k_fixture[] = {
    {"a.mp3", 1000u, 1u},
    {"b.flac", 4096u, 2u},
    {"e.opus", 5001u, 3u},
    {"f.m4a", 300u, 4u},
    {"g.aac", 1u, 5u},
    {"sub/c.wav", 257u, 6u},
    {"sub/deep/d.ogg", 0u, 7u},
};
#define FIXTURE_COUNT (sizeof(k_fixture) / sizeof(k_fixture[0]))

static bool create_fixture(const char *media_dir) {
    char path[4096];
    uint8_t *buf = (uint8_t *)malloc(8192);
    if (buf == NULL) {
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < FIXTURE_COUNT && ok; i++) {
        make_pattern(buf, k_fixture[i].size, k_fixture[i].seed);
        ok = join_path(path, sizeof(path), media_dir, k_fixture[i].name) &&
             write_file(path, buf, k_fixture[i].size);
    }
    /* Not an audio extension: must be ignored by the packer. */
    ok = join_path(path, sizeof(path), media_dir, "ignore.txt") &&
         write_file(path, "nope", 4) && ok;
    free(buf);
    return ok;
}

/* ---- UF2 validation ---------------------------------------------------- */

static bool check_uf2(const char *uf2_path, const char *pack_path) {
    const uint32_t magic0 = 0x0A324655u;
    const uint32_t magic1 = 0x9E5D5157u;
    const uint32_t magic_end = 0x0AB16F30u;
    const uint32_t flag_family = 0x00002000u;
    const uint32_t family = 0xE48BFF59u;

    size_t uf2_size = 0;
    size_t pack_size = 0;
    uint8_t *uf2 = read_file(uf2_path, &uf2_size);
    uint8_t *pack = read_file(pack_path, &pack_size);
    if (uf2 == NULL || pack == NULL) {
        free(uf2);
        free(pack);
        return false;
    }
    bool ok = uf2_size % 512u == 0u;
    uint32_t blocks = (uint32_t)(uf2_size / 512u);
    uint32_t expected_blocks = (uint32_t)((pack_size + 255u) / 256u);
    ok = ok && blocks == expected_blocks && blocks > 0u;
    if (!ok) {
        printf("  uf2: size %zu (blocks %u, expected %u)\n", uf2_size, blocks,
               expected_blocks);
    }
    for (uint32_t b = 0; ok && b < blocks; b++) {
        const uint8_t *rec = uf2 + (size_t)b * 512u;
        uint32_t payload_addr = rd32(rec + 12);
        uint32_t expected_addr =
            MEDIA_XIP_BASE + MEDIA_PACK_OFFSET + b * 256u;
        if (rd32(rec + 0) != magic0 || rd32(rec + 4) != magic1 ||
            rd32(rec + 8) != flag_family || payload_addr != expected_addr ||
            rd32(rec + 16) != 256u || rd32(rec + 20) != b ||
            rd32(rec + 24) != blocks || rd32(rec + 28) != family ||
            rd32(rec + 508) != magic_end) {
            printf("  uf2: bad block header at block %u\n", b);
            ok = false;
            break;
        }
        for (uint32_t i = 0; i < 256u; i++) {
            size_t file_pos = (size_t)b * 256u + i;
            uint8_t expected = file_pos < pack_size ? pack[file_pos] : 0u;
            if (rec[32 + i] != expected) {
                printf("  uf2: payload mismatch at block %u byte %u\n", b, i);
                ok = false;
                break;
            }
        }
    }
    free(uf2);
    free(pack);
    return ok;
}

/* ---- pack tests -------------------------------------------------------- */

static bool test_pack(const char *pack_path, const char *uf2_path) {
    media_pack_t pack;
    (void)uf2_path;

    check(media_host_flash_load(MEDIA_PACK_OFFSET, pack_path), "load pack into flash");
    check(media_pack_open(&pack), "media_pack_open");
    check(media_pack_count(&pack) == FIXTURE_COUNT, "pack file count");
    check(media_pack_total_size(&pack) >= MEDIA_PACK_DATA_ALIGN &&
              media_pack_total_size(&pack) <= MEDIA_PACK_MAX,
          "pack total size within layout");
    check(media_pack_toc_crc(&pack) != 0u, "TOC crc non-zero");
    check(media_pack_cache_key(&pack) != 0u, "cache key non-zero");

    for (size_t i = 0; i < FIXTURE_COUNT; i++) {
        char what[160];
        snprintf(what, sizeof(what), "entry %zu name", i);
        const char *name = media_pack_name(&pack, (uint16_t)i);
        check(name != NULL && strcmp(name, k_fixture[i].name) == 0, what);

        snprintf(what, sizeof(what), "entry %zu verify", i);
        check(media_pack_verify(&pack, (uint16_t)i), what);

        media_source_t src;
        check(media_pack_source(&pack, (uint16_t)i, &src), "media_pack_source");
        check(src.size == k_fixture[i].size, "source size");
        check(src.xip_base != NULL, "source xip_base");

        uint8_t *expect = (uint8_t *)malloc(k_fixture[i].size + 1u);
        uint8_t *actual = (uint8_t *)malloc(k_fixture[i].size + 1u);
        bool allocated = expect != NULL && actual != NULL;
        check(allocated, "fixture buffer allocation");
        if (allocated) {
            make_pattern(expect, k_fixture[i].size, k_fixture[i].seed);
            check(media_read_exact(&src, 0, actual, k_fixture[i].size),
                  "read whole file");
            check(memcmp(expect, actual, k_fixture[i].size) == 0,
                  "file bytes match");
        }
        if (src.size > 0u) {
            uint8_t byte = 0;
            check(src.read(src.ctx, src.size - 1u, &byte, 1) == 1, "read last byte");
            check(src.read(src.ctx, src.size, &byte, 1) == 0, "read at EOF returns 0");
            check(src.read(src.ctx, src.size + 1u, &byte, 1) == -1,
                  "read past EOF returns -1");
        }
        free(expect);
        free(actual);
    }

    check(media_pack_name(&pack, (uint16_t)FIXTURE_COUNT) == NULL, "name out of range");
    check(!media_pack_verify(&pack, (uint16_t)FIXTURE_COUNT), "verify out of range");

    /* the early-boot flows need a source too: compare through xip_base */
    media_pack_file_t file;
    if (media_pack_file_at(&pack, 1, &file)) {
        uint8_t *expect = (uint8_t *)malloc(file.size + 1u);
        make_pattern(expect, file.size, k_fixture[1].seed);
        check(memcmp(file.data, expect, file.size) == 0, "xip_base points at file data");
        check(file.crc32 == media_crc32(file.data, file.size), "file crc matches");
        free(expect);
    } else {
        check(false, "media_pack_file_at");
    }

    /* --- corrupt one data byte -> verify fails, open still works -------- */
    uint8_t *flash = media_host_flash_buffer();
    check(flash != NULL, "host flash buffer");
    flash[MEDIA_PACK_OFFSET + MEDIA_PACK_DATA_ALIGN] ^= 0xFFu;
    check(!media_pack_verify(&pack, 0), "verify fails on corrupted data");
    check(media_pack_verify(&pack, 1), "other entries still verify");
    check(media_host_flash_load(MEDIA_PACK_OFFSET, pack_path), "reload pack");
    check(media_pack_open(&pack), "reopen after data repair");

    /* --- corrupt the TOC -> open fails ---------------------------------- */
    flash = media_host_flash_buffer();
    flash[MEDIA_PACK_OFFSET + MEDIA_PACK_HEADER_SIZE] ^= 0xFFu;
    check(!media_pack_open(&pack), "open fails on corrupted TOC");
    check(media_host_flash_load(MEDIA_PACK_OFFSET, pack_path), "reload pack again");
    check(media_pack_open(&pack), "reopen after TOC repair");

    /* --- empty pack (--in with no audio files) opens with count 0? ------
     * Not tested here: the fixture always has files. */

    return g_failures == 0;
}

/* ---- cache tests ------------------------------------------------------- */

#define CACHE_KEY 0x1234ABCDu

typedef struct {
    uint32_t offset;
    uint32_t size;
    uint32_t alloc;
    uint8_t *data;
} cache_record_t;

static void make_record(uint8_t *buf, uint32_t size, uint32_t index) {
    for (uint32_t i = 0; i < size; i++) {
        buf[i] = (uint8_t)((i * 13u + index * 29u + (i >> 7) + 3u) & 0xFFu);
    }
}

static bool test_cache(void) {
    static const uint32_t sizes[] = {1000u, 1500u, 4090u, 7u, 2600u};
    enum { RECORDS = 160 };
    static cache_record_t records[RECORDS];
    uint32_t expected_used = MEDIA_CACHE_DATA_OFFSET;

    check(media_cache_begin(), "cache begin (fresh flash)");
    check(!media_cache_valid(CACHE_KEY), "fresh cache is not valid");
    check(media_cache_used() == MEDIA_CACHE_DATA_OFFSET, "fresh cache used");

    /* zero-length record is legal and does not advance */
    uint32_t zero_off = 0;
    check(media_cache_write(NULL, 0, &zero_off), "zero-length write");
    check(zero_off == MEDIA_CACHE_DATA_OFFSET, "zero-length offset");

    uint8_t *scratch = (uint8_t *)malloc(4096);
    check(scratch != NULL, "scratch buffer");
    if (scratch == NULL) {
        return false;
    }

    uint32_t total_alloc = 0;
    for (uint32_t i = 0; i < RECORDS; i++) {
        uint32_t size = sizes[i % (sizeof(sizes) / sizeof(sizes[0]))];
        uint32_t alloc = (size + 3u) & ~3u;
        records[i].size = size;
        records[i].alloc = alloc;
        records[i].data = (uint8_t *)malloc(size + 1u);
        if (records[i].data == NULL) {
            check(false, "record allocation");
            free(scratch);
            return false;
        }
        make_record(scratch, size, i);
        memcpy(records[i].data, scratch, size);
        check(media_cache_write(scratch, size, &records[i].offset),
              "cache write");
        check(records[i].offset == expected_used, "cache write offset");
        check((records[i].offset & 3u) == 0u, "cache offset 4-byte aligned");
        expected_used += alloc;
        total_alloc += alloc;
    }
    free(scratch);
    check(total_alloc > 200u * 1024u, "cache test covers ~200 KB");
    check(media_cache_used() == expected_used, "cache used after appends");

    uint32_t committed_used = (expected_used + 4095u) & ~4095u;
    check(media_cache_commit(CACHE_KEY), "cache commit");
    check(media_cache_used() == committed_used, "cache used after commit");
    check(committed_used <= MEDIA_CACHE_SIZE, "committed cache fits");
    check(media_cache_valid(CACHE_KEY), "cache valid after commit");
    check(!media_cache_valid(CACHE_KEY ^ 0xFFFFFFFFu), "different key invalid");
    check(!media_cache_valid(0u), "key 0 is never valid");

    /* "reopen": begin() adopts the committed header */
    check(media_cache_begin(), "cache begin on committed cache");
    check(media_cache_used() == committed_used, "cache used after reopen");
    check(media_cache_valid(CACHE_KEY), "cache still valid after reopen");

    for (uint32_t i = 0; i < RECORDS; i++) {
        const uint8_t *p = media_cache_ptr(records[i].offset);
        check(p != NULL, "cache_ptr");
        check(p != NULL &&
                  memcmp(p, records[i].data, records[i].size) == 0,
              "cache record bytes");
    }

    /* appending after a reopen continues where it stopped */
    uint32_t extra_off = 0;
    uint8_t extra[100];
    make_record(extra, sizeof(extra), 999u);
    check(media_cache_write(extra, sizeof(extra), &extra_off), "append after reopen");
    check(extra_off == committed_used, "append offset after reopen");
    check(media_cache_commit(CACHE_KEY), "second commit");
    const uint8_t *p = media_cache_ptr(extra_off);
    check(p != NULL && memcmp(p, extra, sizeof(extra)) == 0,
          "appended bytes readable after commit");
    check(media_cache_valid(CACHE_KEY), "valid after second commit");
    check(media_cache_used() == ((committed_used + sizeof(extra) + 4095u) & ~4095u),
          "cache used after second commit");

    /* region is full for anything larger than the remaining space */
    uint8_t dummy = 0;
    uint32_t ignored = 0;
    check(!media_cache_write(&dummy, MEDIA_CACHE_SIZE, &ignored),
          "write larger than the region fails");
    check(media_cache_write(&dummy, 0, NULL), "NULL out_offset is allowed");

    /* reset discards the committed key */
    check(media_cache_reset(), "cache reset");
    check(!media_cache_valid(CACHE_KEY), "reset invalidates the cache");
    check(media_cache_used() == MEDIA_CACHE_DATA_OFFSET, "reset used");

    for (uint32_t i = 0; i < RECORDS; i++) {
        free(records[i].data);
    }
    return true;
}

/* ---- main -------------------------------------------------------------- */

int main(int argc, char **argv) {
    const char *repo = argc > 1 ? argv[1] : ".";
    char script[4096], pack[4096], uf2[4096], flash[4096], cmd[24576];
    char dir_test[4096], dir_media[4096], dir_sub[4096], dir_deep[4096];

    printf("pack_host_test: repo root %s\n", repo);
    bool paths_ok = join_path(script, sizeof(script), repo, "scripts/pack_media.py");
    paths_ok = join_path(dir_test, sizeof(dir_test), repo, "lib/media/test/_tmp") &&
               paths_ok;
    paths_ok = join_path(dir_media, sizeof(dir_media), dir_test, "media") && paths_ok;
    paths_ok = join_path(dir_sub, sizeof(dir_sub), dir_media, "sub") && paths_ok;
    paths_ok = join_path(dir_deep, sizeof(dir_deep), dir_sub, "deep") && paths_ok;
    paths_ok = join_path(pack, sizeof(pack), dir_test, "pack.bin") && paths_ok;
    paths_ok = join_path(uf2, sizeof(uf2), dir_test, "pack.uf2") && paths_ok;
    paths_ok = join_path(flash, sizeof(flash), dir_test, "flash.bin") && paths_ok;
    check(paths_ok, "path construction");
    if (!paths_ok) {
        printf("RESULT: FAIL (paths too long)\n");
        return 1;
    }

    /* Existing directories (a previous run) are fine: files are overwritten. */
    (void)make_dir(dir_test);
    (void)make_dir(dir_media);
    (void)make_dir(dir_sub);
    (void)make_dir(dir_deep);

    check(create_fixture(dir_media), "create fixture files");

    snprintf(cmd, sizeof(cmd),
             "python -I \"%s\" --in \"%s\" --out \"%s\" --uf2 \"%s\"",
             script, dir_media, pack, uf2);
    printf("running: %s\n", cmd);
    int rc = system(cmd);
    check(rc == 0, "pack_media.py --out --uf2");

    snprintf(cmd, sizeof(cmd), "python -I \"%s\" --list \"%s\"", script, pack);
    rc = system(cmd);
    check(rc == 0, "pack_media.py --list");

    check(media_host_flash_init(flash), "media_host_flash_init");
    check(test_pack(pack, uf2), "pack tests");
    check(check_uf2(uf2, pack), "UF2 matches pack.bin");
    check(test_cache(), "cache tests");

    media_host_flash_close();

    /* clean up (best effort); PACK_TEST_KEEP=1 keeps the artifacts */
    if (getenv("PACK_TEST_KEEP") == NULL) {
        char path[4096];
        remove(pack);
        remove(uf2);
        remove(flash);
        if (join_path(path, sizeof(path), dir_media, "ignore.txt")) {
            remove(path);
        }
        for (size_t i = 0; i < FIXTURE_COUNT; i++) {
            if (join_path(path, sizeof(path), dir_media, k_fixture[i].name)) {
                remove(path);
            }
        }
        remove_dir(dir_deep);
        remove_dir(dir_sub);
        remove_dir(dir_media);
        remove_dir(dir_test);
    }

    printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    if (g_failures != 0) {
        printf("RESULT: FAIL\n");
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}
