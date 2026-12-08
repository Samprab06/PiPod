/**
 * @file sd_library_host_test.c
 * @brief Host test for media_library_scan_sd() (SD-backed media library).
 *
 * Copies test_media/ into a temporary directory tree (with a subdirectory and a
 * non-media file), scans it through media_library_scan_sd() -> storage_fs_*
 * host backend -> the shared media scan engine, and checks:
 *
 *   - recursion, extension filtering and the skipped/ignored counters;
 *   - track/artist/album counts, sorted orders and known tags;
 *   - album art (decoded and placeholder) in the flash cache;
 *   - the SD audio media_source_t (xip_base NULL, positional read matches the
 *     file bytes), including a track stored in a subdirectory;
 *   - a second scan of the same tree is a cache hit (0 parses, 0 art decodes);
 *   - removing a file changes the cache key and forces a full rescan.
 *
 * Run from the repository root (pass another root as argv[1] if needed):
 *
 *   gcc -std=c11 -O2 -Wall -Wextra -Ilib/media -Ilib/media/host \
 *       -Ilib/storage -Ilib/ui -Ilib/gfx -Ithird_party/tjpgd \
 *       lib/media/test/sd_library_host_test.c lib/media/media_library.c \
 *       lib/media/media_library_sd.c lib/media/media_pack.c \
 *       lib/media/media_cache.c lib/media/media_meta*.c lib/media/media_art.c \
 *       lib/media/host/media_flash_host.c lib/media/host/storage_fs_host.c \
 *       third_party/tjpgd/tjpgd.c -o lib/media/test/sd_library_host_test.exe
 *   lib/media/test/sd_library_host_test.exe .
 *
 * Exit status 0 = pass. Needs Python 3 (and ffmpeg + Pillow when test_media/ is
 * missing, to run scripts/gen_test_media.py).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#endif

#include "flash_layout.h"
#include "media_art.h"
#include "media_flash_host.h"
#include "media_library.h"
#include "media_meta.h"

static const char *const k_media_files[] = {
    "flac_png_art.flac",
    "flac_vorbis_jpeg.flac",
    "mp3_id3v1_only.mp3",
    "mp3_notags.mp3",
    "mp3_unsync.mp3",
    "mp3_v22.mp3",
    "mp3_v23_id3v1_apic.mp3",
    "mp3_v23_utf16.mp3",
    "mp3_vbr_v24_utf8.mp3",
    "ogg_opus.opus",
    "ogg_vorbis_art.ogg",
    "ogg_vorbis_art_spanning.ogg",
    "wav_id3_chunk.wav",
    "wav_list_info.wav",
};
#define MEDIA_FILE_COUNT (sizeof(k_media_files) / sizeof(k_media_files[0]))

/* Files copied into the library's subdirectory (tests recursion). */
static const char *const k_subdir_files[] = {
    "mp3_v22.mp3",
    "ogg_opus.opus",
    "wav_list_info.wav",
};
#define SUBDIR_FILE_COUNT (sizeof(k_subdir_files) / sizeof(k_subdir_files[0]))

static int g_checks;
static int g_failures;
static int g_report_calls;

static void check(bool condition, const char *what) {
    g_checks++;
    if (!condition) {
        g_failures++;
        printf("FAIL: %s\n", what);
    }
}

static void report_cb(const media_scan_report_t *report) {
    if (report != NULL) {
        g_report_calls++;
        if (getenv("SD_TEST_VERBOSE") != NULL) {
            printf("  [scan] %s: status %d album %u art %u%s\n",
                   report->name != NULL ? report->name : "?",
                   (int)report->meta_status, (unsigned)report->album_index,
                   (unsigned)report->album_art,
                   report->album_art == MEDIA_LIB_ART_DECODED ? " (decoded)" : "");
        }
    }
}

static bool join_path(char *dst, size_t cap, const char *a, const char *b) {
    const size_t la = strlen(a);
    const size_t lb = strlen(b);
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

static bool file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    fclose(f);
    return true;
}

static bool copy_file(const char *from, const char *to) {
    FILE *in = fopen(from, "rb");
    if (in == NULL) {
        return false;
    }
    FILE *out = fopen(to, "wb");
    if (out == NULL) {
        fclose(in);
        return false;
    }
    char buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0u) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            return false;
        }
    }
    fclose(in);
    fclose(out);
    return true;
}

/* ------------------------------------------------------------------------- */
/* ui_library_t helpers                                                      */
/* ------------------------------------------------------------------------- */

static const ui_library_t *g_ui;

static uint32_t count(ui_list_kind_t list, uint32_t parent) {
    return g_ui->count(list, parent, g_ui->ctx);
}

static bool item(ui_list_kind_t list, uint32_t parent, uint32_t index,
                 ui_list_item_t *out) {
    return g_ui->get_item(list, parent, index, out, g_ui->ctx);
}

static char lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static const char *sort_key(const char *s) {
    if (lower_ascii(s[0]) == 't' && lower_ascii(s[1]) == 'h' &&
        lower_ascii(s[2]) == 'e' && s[3] == ' ') {
        return s + 4;
    }
    return s;
}

static int ci_cmp(const char *a, const char *b) {
    a = sort_key(a);
    b = sort_key(b);
    while (*a != '\0' && *b != '\0') {
        const unsigned char ca = (unsigned char)lower_ascii(*a);
        const unsigned char cb = (unsigned char)lower_ascii(*b);
        if (ca != cb) {
            return ca < cb ? -1 : 1;
        }
        a++;
        b++;
    }
    return (*a != '\0') - (*b != '\0');
}

static bool find_track_by_title(media_library_t *lib, const char *title,
                                ui_list_item_t *out, media_track_info_t *info) {
    const uint32_t n = count(UI_LIST_SONGS, UI_ID_ALL);
    for (uint32_t i = 0; i < n; i++) {
        ui_list_item_t it;
        if (!item(UI_LIST_SONGS, UI_ID_ALL, i, &it)) {
            continue;
        }
        if (strcmp(it.title, title) == 0) {
            if (out != NULL) {
                *out = it;
            }
            if (info != NULL) {
                return media_library_track(lib, it.id, info);
            }
            return true;
        }
    }
    return false;
}

static bool find_album_by_title(const char *title, ui_list_item_t *out) {
    const uint32_t n = count(UI_LIST_ALBUMS, UI_ID_ALL);
    for (uint32_t i = 0; i < n; i++) {
        ui_list_item_t it;
        if (!item(UI_LIST_ALBUMS, UI_ID_ALL, i, &it)) {
            continue;
        }
        if (strcmp(it.title, title) == 0) {
            *out = it;
            return true;
        }
    }
    return false;
}

static void check_order(ui_list_kind_t list, const char *what) {
    const uint32_t n = count(list, UI_ID_ALL);
    char prev[UI_TITLE_MAX];
    char cur[UI_TITLE_MAX];
    bool ok = true;
    for (uint32_t i = 0; i < n; i++) {
        ui_list_item_t it;
        if (!item(list, UI_ID_ALL, i, &it)) {
            ok = false;
            break;
        }
        snprintf(cur, sizeof(cur), "%s", it.title);
        if (i > 0u && ci_cmp(prev, cur) > 0) {
            printf("  %s: '%s' before '%s'\n", what, prev, cur);
            ok = false;
            break;
        }
        snprintf(prev, sizeof(prev), "%s", cur);
    }
    char msg[128];
    snprintf(msg, sizeof(msg), "%s order (%u rows)", what, (unsigned)n);
    check(ok, msg);
}

/* ------------------------------------------------------------------------- */
/* Scan helpers                                                              */
/* ------------------------------------------------------------------------- */

static bool scan(media_library_t *lib, const char *root, bool with_callback) {
    const clock_t t0 = clock();
    const bool ok = media_library_scan_sd(lib, root, with_callback ? report_cb : NULL);
    const clock_t t1 = clock();
    const media_scan_stats_t *st = media_library_stats(lib);
    printf("  scan %s: %s in %.1f ms cache=%s files=%u ignored=%u parsed=%u "
           "skipped=%u tracks=%u albums=%u artists=%u parses=%lu art=%lu "
           "(albums=%u placeholders=%u) cache=%lu B%s\n",
           root, ok ? "ok" : "FAILED",
           1000.0 * (double)(t1 - t0) / (double)CLOCKS_PER_SEC,
           st->cache_hit ? "hit" : "miss", (unsigned)st->files,
           (unsigned)st->files_ignored, (unsigned)st->parsed,
           (unsigned)st->skipped, (unsigned)st->tracks, (unsigned)st->albums,
           (unsigned)st->artists, (unsigned long)st->parse_calls,
           (unsigned long)st->art_decodes, (unsigned)st->art_albums,
           (unsigned)st->art_placeholders, (unsigned long)st->cache_bytes,
           st->file_cap_hit ? " (file cap hit)" : "");
    return ok;
}

static void test_contents(media_library_t *lib, bool full_scan) {
    const media_scan_stats_t *st = media_library_stats(lib);
    check(st->valid, "stats.valid");
    check(st->files == MEDIA_FILE_COUNT, "all media files enumerated");
    check(st->files_ignored == 1u, "non-media file ignored");
    check(!st->file_cap_hit, "file cap not hit");
    check(st->parsed == MEDIA_FILE_COUNT, "every media file parsed");
    check(st->skipped == 0u, "nothing skipped");
    check(st->tracks == MEDIA_FILE_COUNT, "track count");
    check(st->albums == MEDIA_FILE_COUNT, "album count");
    check(st->artists == MEDIA_FILE_COUNT, "artist count");
    if (full_scan) {
        check(st->art_decodes == 10u,
              "art decodes (8 JPEG + PNG + unsupported)");
    }
    /* 3 failed decodes (PNG, ogg base64) + 4 files without art; also true from
     * the cache. */
    check(st->art_placeholders == 7u, "placeholder covers");
    check(st->art_albums == MEDIA_FILE_COUNT, "every album has cached art");
    if (full_scan) {
        check(st->parse_calls == MEDIA_FILE_COUNT, "full scan parses every file");
        check(st->cache_hit == false, "first scan is a cache miss");
        check(g_report_calls == (int)MEDIA_FILE_COUNT,
              "progress callback once per media file");
    }

    g_ui = media_library_ui(lib);
    check(g_ui != NULL, "media_library_ui");
    if (g_ui == NULL) {
        return;
    }
    check(count(UI_LIST_ARTISTS, UI_ID_ALL) == st->artists, "artist count matches");
    check(count(UI_LIST_ALBUMS, UI_ID_ALL) == st->albums, "album count matches");
    check(count(UI_LIST_SONGS, UI_ID_ALL) == st->tracks, "song count matches");
    check(count(UI_LIST_PLAYLISTS, UI_ID_ALL) == MEDIA_LIB_PLAYLIST_COUNT,
          "playlist count");
    check(count(UI_LIST_PLAYLIST_SONGS, MEDIA_LIB_PLAYLIST_ALL_ID) == st->tracks,
          "All Songs count");
    check_order(UI_LIST_ARTISTS, "artists");
    check_order(UI_LIST_ALBUMS, "albums");
    check_order(UI_LIST_SONGS, "all songs");

    /* Known tags from test_media/expected.tsv (mp3_v23_id3v1_apic.mp3). */
    media_track_info_t ti;
    check(find_track_by_title(lib, "Neon Meridian", NULL, &ti), "find Neon Meridian");
    check(strcmp(ti.artist, "The Fictional Hours") == 0, "tag: artist");
    check(strcmp(ti.album, "Paper Compass") == 0, "tag: album");
    check(ti.track == 3u && ti.track_total == 12u, "tag: track");
    check(ti.disc == 1u && ti.disc_total == 2u, "tag: disc");
    check(ti.duration_ms >= 2900u && ti.duration_ms <= 3100u, "tag: duration");
    check(ti.sample_rate == 44100u, "tag: sample rate");
    check(ti.channels == 2u, "tag: channels");
    check(ti.format == (uint8_t)MEDIA_FMT_MP3, "tag: format");
    check(ti.source.xip_base == NULL, "SD source has no xip_base");
    check(ti.source.size == ti.audio_size && ti.source.size > 0u,
          "SD source size is the payload size");

    /* Album art is cached and points into the flash cache region. */
    ui_list_item_t album;
    memset(&album, 0, sizeof(album));
    check(find_album_by_title("Paper Compass", &album), "find album Paper Compass");
    const gfx_image_t *art = g_ui->get_album_art(album.id, g_ui->ctx);
    check(art != NULL && art->pixels != NULL, "album art available");
    if (art != NULL) {
        check(art->width == MEDIA_ART_SIZE && art->height == MEDIA_ART_SIZE,
              "album art is 120x120");
        const uint8_t *px = (const uint8_t *)art->pixels;
        const uint8_t *base = media_flash_ptr(MEDIA_CACHE_OFFSET);
        check(px >= base && px + MEDIA_ART_PIXELS * 2u <= base + MEDIA_CACHE_SIZE,
              "album art points into the cache region");
    }
}

/** Compare the first bytes of the SD audio source with the original file. */
static void check_audio_bytes(media_library_t *lib, const char *title,
                              const char *fixture, uint32_t audio_offset) {
    media_track_info_t ti;
    if (!find_track_by_title(lib, title, NULL, &ti)) {
        check(false, "audio source: track not found");
        return;
    }
    check(ti.audio_offset == audio_offset, "audio source: payload offset");
    uint8_t from_card[64];
    const uint32_t n =
        ti.source.size < sizeof(from_card) ? ti.source.size : sizeof(from_card);
    if (n == 0u || !media_read_exact(&ti.source, 0u, from_card, n)) {
        check(false, "audio source: read");
        return;
    }
    FILE *f = fopen(fixture, "rb");
    if (f == NULL) {
        check(false, "audio source: fixture open");
        return;
    }
    uint8_t from_file[64];
    const bool seeked = fseek(f, (long)audio_offset, SEEK_SET) == 0;
    const size_t got = seeked ? fread(from_file, 1, n, f) : 0u;
    fclose(f);
    check(got == n && memcmp(from_card, from_file, n) == 0,
          "audio source: bytes match the file");
}

/* ------------------------------------------------------------------------- */
/* main                                                                      */
/* ------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    const char *repo = argc > 1 ? argv[1] : ".";
    char test_media[4096], script_gen[4096], tmp[4096], lib_root[4096];
    char subdir[4096], flash[4096], notes[4096], cmd[16384];

    printf("sd_library_host_test: repo root %s\n", repo);
    bool paths = join_path(test_media, sizeof(test_media), repo, "test_media");
    paths = join_path(script_gen, sizeof(script_gen), repo,
                      "scripts/gen_test_media.py") && paths;
    paths = join_path(tmp, sizeof(tmp), repo, "lib/media/test/_sdtmp") && paths;
    paths = join_path(lib_root, sizeof(lib_root), tmp, "library") && paths;
    paths = join_path(subdir, sizeof(subdir), lib_root, "Sub Album") && paths;
    paths = join_path(flash, sizeof(flash), tmp, "flash.bin") && paths;
    paths = join_path(notes, sizeof(notes), lib_root, "notes.txt") && paths;
    check(paths, "path construction");
    if (!paths) {
        return 1;
    }

    char expected[4096];
    if (!join_path(expected, sizeof(expected), test_media, "expected.tsv") ||
        !file_exists(expected)) {
        printf("test_media/ missing: running scripts/gen_test_media.py (needs ffmpeg)\n");
        snprintf(cmd, sizeof(cmd), "python -I \"%s\"", script_gen);
        if (system(cmd) != 0) {
            printf("ERROR: could not generate test_media/\n");
            return 1;
        }
    }

    /* Build the scanned tree: 11 files at the root, 3 in a subdirectory, plus
     * one non-media file that the scanner must ignore. */
    (void)make_dir(tmp);
    (void)make_dir(lib_root);
    (void)make_dir(subdir);
    for (size_t i = 0; i < MEDIA_FILE_COUNT; i++) {
        bool in_sub = false;
        for (size_t s = 0; s < SUBDIR_FILE_COUNT; s++) {
            if (strcmp(k_media_files[i], k_subdir_files[s]) == 0) {
                in_sub = true;
            }
        }
        char from[4096], to[4096];
        if (!join_path(from, sizeof(from), test_media, k_media_files[i]) ||
            !join_path(to, sizeof(to), in_sub ? subdir : lib_root,
                       k_media_files[i])) {
            check(false, "copy path construction");
            return 1;
        }
        check(copy_file(from, to), "copy test media");
    }
    FILE *nf = fopen(notes, "wb");
    if (nf != NULL) {
        fputs("not a media file\n", nf);
        fclose(nf);
    }
    check(file_exists(notes), "non-media fixture present");

    static media_library_t lib;
    static media_library_t lib2;
    static media_library_t lib3;

    check(media_host_flash_init(flash), "media_host_flash_init");

    /* --- first scan ------------------------------------------------------ */
    g_report_calls = 0;
    check(scan(&lib, lib_root, true), "first SD scan");
    test_contents(&lib, true);
    const media_scan_stats_t *first = media_library_stats(&lib);
    const uint16_t tracks1 = first->tracks;
    const uint32_t key1 = lib.key;

    char fixture[4096];
    check(join_path(fixture, sizeof(fixture), test_media,
                    "mp3_v23_id3v1_apic.mp3"),
          "fixture path");
    check_audio_bytes(&lib, "Neon Meridian", fixture, 10441u);

    /* A track stored in a subdirectory proves the recursive walk and the
     * cached path table. mp3_v22.mp3 lives in "Sub Album". */
    char fixture2[4096];
    check(join_path(fixture2, sizeof(fixture2), test_media, "mp3_v22.mp3"),
          "subdir fixture path");
    check_audio_bytes(&lib, "Cassette Ghost", fixture2, 10346u);

    /* --- second scan: cache hit ----------------------------------------- */
    g_report_calls = 0;
    check(scan(&lib2, lib_root, true), "second SD scan");
    const media_scan_stats_t *second = media_library_stats(&lib2);
    check(second->cache_hit, "second scan uses the cache");
    check(second->parse_calls == 0u, "cache hit parses no tags");
    check(second->art_decodes == 0u, "cache hit decodes no art");
    check(g_report_calls == 0, "cache hit skips the progress callback");
    check(second->tracks == tracks1 && second->files == first->files &&
              second->albums == first->albums &&
              second->artists == first->artists,
          "cache hit yields the same counts");
    check(second->art_albums == first->art_albums, "same cached art");
    check(lib2.key == key1, "same cache key");
    test_contents(&lib2, false);
    check_audio_bytes(&lib2, "Neon Meridian", fixture, 10441u);

    /* --- remove one file: new key, full rescan -------------------------- */
    char victim[4096];
    check(join_path(victim, sizeof(victim), subdir, "wav_list_info.wav"),
          "victim path");
    /* Close the audio sources so Windows lets us delete the file. */
    media_library_release(&lib);
    media_library_release(&lib2);
    check(remove(victim) == 0, "remove one media file");
    check(scan(&lib3, lib_root, false), "third SD scan (changed card)");
    const media_scan_stats_t *third = media_library_stats(&lib3);
    check(third->cache_hit == false, "changed file list invalidates the cache");
    check(third->files == MEDIA_FILE_COUNT - 1u, "one fewer file");
    check(third->tracks == MEDIA_FILE_COUNT - 1u, "one fewer track");
    check(third->parse_calls == MEDIA_FILE_COUNT - 1u, "full rescan after change");
    check(lib3.key != key1, "cache key changed");
    check(!find_track_by_title(&lib3, "Field Notes", NULL, NULL),
          "removed track is gone");

    check(media_library_track(&lib, 0u, NULL) == false, "NULL out rejected");
    check(!media_library_track(&lib, 0xDEADBEEFu, &(media_track_info_t){0}),
          "unknown track id rejected");

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
