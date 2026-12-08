/**
 * @file library_host_test.c
 * @brief Host test for lib/media/media_library.c.
 *
 * Packs test_media/ with scripts/pack_media.py, loads the pack into the
 * file-backed 16 MB flash image, runs media_library_scan() and checks:
 *
 *   - counts and the per-file scan report;
 *   - every sorted order (artists, albums, albums per artist, songs per album,
 *     all songs) through the public ui_library_t view and media_library_track();
 *   - album art pointers point into the cache region and are stable;
 *   - the audio media_source_t (xip_base + size) matches the pack bytes;
 *   - a second scan hits the cache: zero media_meta_parse() calls;
 *   - changing the pack invalidates the cache and forces a full rescan.
 *
 * Run from the repository root (or pass it as argv[1]):
 *
 *   gcc -std=c11 -O2 -Wall -Wextra -Ilib/media -Ilib/media/host -Ilib/ui \
 *       -Ilib/gfx -Ithird_party/tjpgd lib/media/test/library_host_test.c \
 *       lib/media/media_library.c lib/media/media_pack.c lib/media/media_cache.c \
 *       lib/media/media_meta*.c lib/media/media_art.c \
 *       lib/media/host/media_flash_host.c third_party/tjpgd/tjpgd.c \
 *       -o lib/media/test/library_host_test.exe
 *   lib/media/test/library_host_test.exe .
 *
 * Exit status 0 = pass. Needs Python 3 (and, when test_media/ is missing,
 * ffmpeg + Pillow for scripts/gen_test_media.py).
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
#include "media_cache.h"
#include "media_library.h"
#include "media_meta.h"
#include "media_pack.h"
#include "media_flash_host.h"

/* Every audio file written by scripts/gen_test_media.py. */
static const char *const k_test_media_files[] = {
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

static int g_checks;
static int g_failures;

static void check(bool condition, const char *what) {
    g_checks++;
    if (!condition) {
        g_failures++;
        printf("FAIL: %s\n", what);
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

static int remove_dir(const char *path) {
#if defined(_WIN32)
    return _rmdir(path);
#else
    return rmdir(path);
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
    uint8_t buf[8192];
    bool ok = true;
    for (;;) {
        const size_t n = fread(buf, 1u, sizeof(buf), in);
        if (n > 0u && fwrite(buf, 1u, n, out) != n) {
            ok = false;
            break;
        }
        if (n < sizeof(buf)) {
            ok = (ferror(in) == 0);
            break;
        }
    }
    fclose(in);
    if (fclose(out) != 0) {
        ok = false;
    }
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Independent reference comparator (same rules as the library)               */
/* ------------------------------------------------------------------------- */

static char lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static const char *sort_key(const char *s) {
    const char c0 = lower_ascii(s[0]);
    const char c1 = lower_ascii(s[1]);
    const char c2 = lower_ascii(s[2]);
    if (c0 == 't' && c1 == 'h' && c2 == 'e' && s[3] == ' ') {
        return s + 4;
    }
    return s;
}

static int name_cmp(const char *a, const char *b) {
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
    if (*a != '\0') {
        return 1;
    }
    if (*b != '\0') {
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Helpers over the public library view                                      */
/* ------------------------------------------------------------------------- */

static const ui_library_t *g_ui;

static uint32_t count(ui_list_kind_t list, uint32_t parent) {
    return g_ui->count(list, parent, g_ui->ctx);
}

static bool item(ui_list_kind_t list, uint32_t parent, uint32_t index,
                 ui_list_item_t *out) {
    return g_ui->get_item(list, parent, index, out, g_ui->ctx);
}

static bool item_title(ui_list_kind_t list, uint32_t parent, uint32_t index,
                       char *dst, size_t cap) {
    ui_list_item_t it;
    if (!item(list, parent, index, &it)) {
        return false;
    }
    snprintf(dst, cap, "%s", it.title);
    return true;
}

/* ------------------------------------------------------------------------- */
/* Order checks                                                              */
/* ------------------------------------------------------------------------- */

static void check_string_orders(ui_list_kind_t list, uint32_t parent,
                                const char *what) {
    const uint32_t n = count(list, parent);
    char prev[UI_TITLE_MAX];
    char cur[UI_TITLE_MAX];
    bool ok = true;
    for (uint32_t i = 0; i < n; i++) {
        if (!item_title(list, parent, i, cur, sizeof(cur))) {
            ok = false;
            break;
        }
        if (i > 0u && name_cmp(prev, cur) > 0) {
            printf("  %s: '%s' before '%s'\n", what, prev, cur);
            ok = false;
            break;
        }
        snprintf(prev, sizeof(prev), "%s", cur);
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "%s order (%u rows)", what, (unsigned)n);
    check(ok, msg);
}

static void check_album_song_orders(media_library_t *lib) {
    const uint32_t albums = count(UI_LIST_ALBUMS, UI_ID_ALL);
    uint32_t total = 0;
    bool ok = true;
    for (uint32_t a = 0; a < albums && ok; a++) {
        ui_list_item_t album;
        if (!item(UI_LIST_ALBUMS, UI_ID_ALL, a, &album)) {
            ok = false;
            break;
        }
        const uint32_t songs = count(UI_LIST_SONGS, album.id);
        total += songs;
        uint16_t prev_disc = 0, prev_track = 0;
        char prev_title[UI_TITLE_MAX] = "";
        for (uint32_t s = 0; s < songs; s++) {
            ui_list_item_t song;
            if (!item(UI_LIST_SONGS, album.id, s, &song)) {
                ok = false;
                break;
            }
            media_track_info_t ti;
            if (!media_library_track(lib, song.id, &ti)) {
                ok = false;
                break;
            }
            const uint16_t disc = ti.disc == 0u ? 0xFFFFu : ti.disc;
            const uint16_t track = ti.track == 0u ? 0xFFFFu : ti.track;
            if (s > 0u &&
                (disc < prev_disc ||
                 (disc == prev_disc && track < prev_track) ||
                 (disc == prev_disc && track == prev_track &&
                  name_cmp(prev_title, song.title) > 0))) {
                printf("  album '%s': '%s' before '%s'\n", album.title,
                       prev_title, song.title);
                ok = false;
                break;
            }
            prev_disc = disc;
            prev_track = track;
            snprintf(prev_title, sizeof(prev_title), "%s", song.title);
        }
    }
    check(ok, "songs within each album ordered by disc, track, title");
    check(total == count(UI_LIST_SONGS, UI_ID_ALL),
          "per-album song counts add up to all songs");
}

/* ------------------------------------------------------------------------- */
/* Scan helpers                                                              */
/* ------------------------------------------------------------------------- */

static int g_report_calls;
static uint16_t g_report_files;

static void report_cb(const media_scan_report_t *r) {
    if (r == NULL) {
        return;
    }
    g_report_calls++;
    g_report_files = r->count;
    if (r->index == 0u) {
        printf("  [scan] first: %s  status %d  album %u  art %u\n",
               r->name != NULL ? r->name : "?", (int)r->meta_status,
               (unsigned)r->album_index, (unsigned)r->album_art);
    }
}

static bool scan_once(media_library_t *lib, const char *pack_path,
                      bool with_callback) {
    printf("  load %s\n", pack_path);
    if (!media_host_flash_load(MEDIA_PACK_OFFSET, pack_path)) {
        return false;
    }
    const clock_t t0 = clock();
    const bool ok = media_library_scan(lib, with_callback ? report_cb : NULL);
    const clock_t t1 = clock();
    const media_scan_stats_t *st = media_library_stats(lib);
    printf("  scan: %s in %.1f ms  cache=%s  files=%u parsed=%u skipped=%u\n",
           ok ? "ok" : "FAILED", 1000.0 * (double)(t1 - t0) / (double)CLOCKS_PER_SEC,
           st->cache_hit ? "hit" : "miss", (unsigned)st->files,
           (unsigned)st->parsed, (unsigned)st->skipped);
    printf("        tracks=%u albums=%u artists=%u parses=%lu art=%lu "
           "(albums=%u placeholders=%u) cache=%lu B\n",
           (unsigned)st->tracks, (unsigned)st->albums, (unsigned)st->artists,
           (unsigned long)st->parse_calls, (unsigned long)st->art_decodes,
           (unsigned)st->art_albums, (unsigned)st->art_placeholders,
           (unsigned long)st->cache_bytes);
    return ok;
}

static void test_library_contents(media_library_t *lib, bool full_scan) {
    const media_scan_stats_t *st = media_library_stats(lib);
    check(st->valid, "stats.valid");
    check(st->tracks > 0u, "at least one track");
    check(st->albums > 0u, "at least one album");
    check(st->artists > 0u, "at least one artist");
    check(st->tracks <= MEDIA_LIB_MAX_TRACKS, "track capacity respected");
    check(st->parsed == st->tracks, "every parsed file becomes a track");
    if (full_scan) {
        check(st->parse_calls == st->files, "full scan parses every pack entry");
        check(g_report_calls == (int)st->files, "progress callback once per file");
        check(g_report_files == st->files, "progress callback file count");
        check(st->art_decodes >= 1u, "at least one embedded cover decoded");
    }
    check(st->art_albums >= 1u, "at least one album has cached art");
    check(st->art_placeholders >= 1u, "at least one placeholder cover cached");

    g_ui = media_library_ui(lib);
    check(g_ui != NULL, "media_library_ui");
    if (g_ui == NULL) {
        return;
    }

    check(count(UI_LIST_ARTISTS, UI_ID_ALL) == st->artists, "artist count");
    check(count(UI_LIST_ALBUMS, UI_ID_ALL) == st->albums, "album count");
    check(count(UI_LIST_SONGS, UI_ID_ALL) == st->tracks, "song count");
    check(count(UI_LIST_PLAYLISTS, UI_ID_ALL) == MEDIA_LIB_PLAYLIST_COUNT,
          "playlist count");
    check(count(UI_LIST_PLAYLIST_SONGS, MEDIA_LIB_PLAYLIST_ALL_ID) == st->tracks,
          "All Songs playlist count");

    check_string_orders(UI_LIST_ARTISTS, UI_ID_ALL, "artists");
    check_string_orders(UI_LIST_ALBUMS, UI_ID_ALL, "albums");
    check_string_orders(UI_LIST_SONGS, UI_ID_ALL, "all songs");
    check_string_orders(UI_LIST_PLAYLIST_SONGS, MEDIA_LIB_PLAYLIST_ALL_ID,
                        "playlist songs");
    check_album_song_orders(lib);

    /* Albums per artist are sorted by name and count matches. */
    bool per_artist_ok = true;
    for (uint32_t a = 0; a < count(UI_LIST_ARTISTS, UI_ID_ALL) && per_artist_ok;
         a++) {
        ui_list_item_t artist;
        if (!item(UI_LIST_ARTISTS, UI_ID_ALL, a, &artist)) {
            per_artist_ok = false;
            break;
        }
        if (strstr(artist.subtitle, "album") == NULL) {
            per_artist_ok = false;
            break;
        }
        const uint32_t albums = count(UI_LIST_ALBUMS, artist.id);
        char prev[UI_TITLE_MAX];
        char cur[UI_TITLE_MAX];
        for (uint32_t i = 0; i < albums; i++) {
            if (!item_title(UI_LIST_ALBUMS, artist.id, i, cur, sizeof(cur))) {
                per_artist_ok = false;
                break;
            }
            if (i > 0u && name_cmp(prev, cur) > 0) {
                per_artist_ok = false;
                break;
            }
            snprintf(prev, sizeof(prev), "%s", cur);
        }
    }
    check(per_artist_ok, "albums per artist sorted, artist subtitle");

    /* Album subtitles show the artist. */
    ui_list_item_t album;
    check(item(UI_LIST_ALBUMS, UI_ID_ALL, 0u, &album) &&
              album.subtitle[0] != '\0',
          "album subtitle (artist)");

    /* Album art: at least one non-NULL, stable and inside the cache region. */
    const uint8_t *cache_base = media_flash_ptr(MEDIA_CACHE_OFFSET);
    const gfx_image_t *art = NULL;
    uint32_t art_count = 0;
    for (uint32_t i = 0; i < count(UI_LIST_ALBUMS, UI_ID_ALL); i++) {
        ui_list_item_t it;
        if (!item(UI_LIST_ALBUMS, UI_ID_ALL, i, &it)) {
            continue;
        }
        const gfx_image_t *img = g_ui->get_album_art(it.id, g_ui->ctx);
        if (img != NULL) {
            art_count++;
            art = img;
            const uint8_t *px = (const uint8_t *)img->pixels;
            check(img->width == MEDIA_ART_SIZE && img->height == MEDIA_ART_SIZE,
                  "album art is 120x120");
            check(px >= cache_base && px + MEDIA_ART_PIXELS * 2u <=
                                          cache_base + MEDIA_CACHE_SIZE,
                  "album art pixels point into the cache region");
            const gfx_image_t *again = g_ui->get_album_art(it.id, g_ui->ctx);
            check(again == img, "album art pointer is stable");
        }
    }
    check(art_count == st->art_albums, "art album count matches the stats");
    check(art != NULL && art->pixels != NULL, "album art available");

    /* Track metadata + audio source. */
    bool track_ok = true;
    bool saw_source = false;
    for (uint32_t i = 0; i < count(UI_LIST_SONGS, UI_ID_ALL) && track_ok; i++) {
        ui_list_item_t song;
        if (!item(UI_LIST_SONGS, UI_ID_ALL, i, &song)) {
            track_ok = false;
            break;
        }
        media_track_info_t ti;
        if (!media_library_track(lib, song.id, &ti)) {
            track_ok = false;
            break;
        }
        if (strcmp(ti.title, song.title) != 0 ||
            strcmp(ti.artist, song.subtitle) != 0 || ti.album[0] == '\0' ||
            ti.duration_ms == 0u) {
            printf("  track %u: '%s' / '%s' / '%s' %u ms\n", (unsigned)i,
                   ti.title, ti.artist, ti.album, (unsigned)ti.duration_ms);
            track_ok = false;
            break;
        }
        if (ti.source.xip_base != NULL && ti.source.size == ti.audio_size) {
            saw_source = true;
            if (i == 0u) {
                if (ti.source.size > 0u) {
                    uint8_t a[16];
                    uint8_t b[16];
                    const uint32_t n =
                        ti.source.size < sizeof(a) ? ti.source.size : sizeof(a);
                    if (!media_read_exact(&ti.source, 0, a, n) ||
                        memcmp(a, ti.source.xip_base, n) != 0) {
                        printf("  source read does not match xip_base\n");
                        track_ok = false;
                    }
                    (void)b;
                }
                printf("  first track: %s - %s (%s) %lu ms %lu Hz %u ch %lu kbps\n",
                       ti.artist, ti.title, ti.album,
                       (unsigned long)ti.duration_ms, (unsigned long)ti.sample_rate,
                       (unsigned)ti.channels, (unsigned long)ti.bitrate_kbps);
            }
        } else {
            printf("  track %u has no audio source\n", (unsigned)i);
            track_ok = false;
        }
    }
    check(track_ok, "every track resolves with metadata and an audio source");
    check(saw_source, "audio source xip_base/size");

    check(media_library_track(lib, 0u, NULL) == false, "NULL out rejected");
    check(!media_library_track(lib, 0xDEADBEEFu, &(media_track_info_t){0}),
          "unknown track id rejected");
}

/* ------------------------------------------------------------------------- */
/* main                                                                      */
/* ------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    const char *repo = argc > 1 ? argv[1] : ".";
    char test_media[4096], script_gen[4096], script_pack[4096];
    char tmp[4096], pack1[4096], pack2[4096], flash[4096], media2[4096];
    char cmd[16384];

    printf("library_host_test: repo root %s\n", repo);
    bool paths = join_path(test_media, sizeof(test_media), repo, "test_media");
    paths = join_path(script_gen, sizeof(script_gen), repo,
                      "scripts/gen_test_media.py") && paths;
    paths = join_path(script_pack, sizeof(script_pack), repo,
                      "scripts/pack_media.py") && paths;
    paths = join_path(tmp, sizeof(tmp), repo, "lib/media/test/_libtmp") && paths;
    paths = join_path(pack1, sizeof(pack1), tmp, "pack1.bin") && paths;
    paths = join_path(pack2, sizeof(pack2), tmp, "pack2.bin") && paths;
    paths = join_path(flash, sizeof(flash), tmp, "flash.bin") && paths;
    paths = join_path(media2, sizeof(media2), tmp, "media2") && paths;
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

    (void)make_dir(tmp);
    (void)make_dir(media2);

    static media_library_t lib;
    static media_library_t lib2;

    /* --- pack 1 --------------------------------------------------------- */
    snprintf(cmd, sizeof(cmd), "python -I \"%s\" --in \"%s\" --out \"%s\"",
             script_pack, test_media, pack1);
    check(system(cmd) == 0, "pack_media.py pack1");

    check(media_host_flash_init(flash), "media_host_flash_init");

    g_report_calls = 0;
    g_report_files = 0;
    check(scan_once(&lib, pack1, true), "first scan");
    test_library_contents(&lib, true);

    const media_scan_stats_t *first = media_library_stats(&lib);
    const uint16_t tracks1 = first->tracks;
    const uint16_t albums1 = first->albums;
    const uint16_t artists1 = first->artists;
    const uint32_t key1 = lib.key;

    /* --- cache hit ------------------------------------------------------ */
    g_report_calls = 0;
    const clock_t t0 = clock();
    check(scan_once(&lib2, pack1, true), "second scan");
    const clock_t t1 = clock();
    const media_scan_stats_t *second = media_library_stats(&lib2);
    check(second->cache_hit, "second scan uses the cache");
    check(second->parse_calls == 0u, "cache hit does not parse any tag");
    check(second->art_decodes == 0u, "cache hit does not decode any art");
    check(g_report_calls == 0, "cache hit skips the progress callback");
    check(second->tracks == tracks1 && second->albums == albums1 &&
              second->artists == artists1,
          "cache hit yields the same counts");
    check(second->art_albums == first->art_albums,
          "cache hit yields the same cached art count");
    printf("  cache hit load: %.2f ms\n",
           1000.0 * (double)(t1 - t0) / (double)CLOCKS_PER_SEC);
    test_library_contents(&lib2, false);

    /* --- changed pack -> different key -> full rescan ------------------- */
    check(key1 != 0u, "cache key non-zero");
    check(media_cache_valid(key1), "cache valid after the first scan");

    bool copy_ok = true;
    for (size_t i = 0; i < sizeof(k_test_media_files) / sizeof(k_test_media_files[0]);
         i++) {
        char from[4096], to[4096];
        copy_ok = join_path(from, sizeof(from), test_media, k_test_media_files[i]) &&
                  join_path(to, sizeof(to), media2, k_test_media_files[i]) &&
                  copy_file(from, to) && copy_ok;
    }
    check(copy_ok, "copy test_media for the second pack");
    char extra_from[4096], extra_to[4096];
    check(join_path(extra_from, sizeof(extra_from), test_media,
                    "mp3_id3v1_only.mp3") &&
              join_path(extra_to, sizeof(extra_to), media2, "zz_extra.mp3") &&
              copy_file(extra_from, extra_to),
          "add one file for the second pack");

    snprintf(cmd, sizeof(cmd), "python -I \"%s\" --in \"%s\" --out \"%s\"",
             script_pack, media2, pack2);
    check(system(cmd) == 0, "pack_media.py pack2");

    g_report_calls = 0;
    check(scan_once(&lib, pack2, true), "scan after the pack changed");
    const media_scan_stats_t *third = media_library_stats(&lib);
    check(!third->cache_hit, "changed pack invalidates the cache");
    check(third->parse_calls == third->files, "changed pack is fully rescanned");
    check(third->tracks == tracks1 + 1u, "changed pack adds one track");
    check(g_report_calls == (int)third->files, "callback runs for the new pack");
    check(!media_cache_valid(key1), "old cache key is no longer valid");

    media_host_flash_close();

    /* Best effort cleanup; LIB_TEST_KEEP=1 keeps the artifacts. */
    if (getenv("LIB_TEST_KEEP") == NULL) {
        char path[4096];
        remove(pack1);
        remove(pack2);
        remove(flash);
        for (size_t i = 0;
             i < sizeof(k_test_media_files) / sizeof(k_test_media_files[0]); i++) {
            if (join_path(path, sizeof(path), media2, k_test_media_files[i])) {
                remove(path);
            }
        }
        if (join_path(path, sizeof(path), media2, "zz_extra.mp3")) {
            remove(path);
        }
        remove_dir(media2);
        remove_dir(tmp);
    }

    printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    if (g_failures != 0) {
        printf("RESULT: FAIL\n");
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}
