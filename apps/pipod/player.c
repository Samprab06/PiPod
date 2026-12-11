/* Core-0 real player. Queue/list/shuffle/repeat semantics mirror sim_player.c;
 * simulator sources remain independent and are not linked into firmware. */
#include "player.h"
#include "lyrics.h"
#include "storage_fs.h"
#include "decoder.h"
#include "i2s_out.h"
#include "tlv320dac3100.h"
#include "audio_output.h"
#include "pico/time.h"
#if PIPOD_PROTON_DOOM
#include "proton_doom.h"
#endif
#include <stdio.h>
#include <string.h>
#define QUEUE_MAX 512
#define RESTART_THRESHOLD_MS 3000u
static uint32_t queue[QUEUE_MAX], rng = 0x1BADF00Du;
static uint16_t queue_len, queue_pos, attempts;
static const ui_library_t *library;
static media_library_t *media;
static audio_decoder_t decoder;
static ui_track_info_t track;
static bool audio_ready, manual_open;
static char opening_title[UI_TITLE_MAX];
static lyrics_t lyrics;
static const char *published_lyric;
static ui_play_state_t state;
static uint8_t volume = PLAYER_INITIAL_VOLUME;
static bool shuffle, repeat, has_track, opening, draining;
#if PIPOD_PICO_RECOVERY
static bool priming, test_tone;
static unsigned tone_phase;
static uint32_t max_decode_us, last_output_frames;
static uint64_t last_output_report;
#endif
#if PIPOD_PICO_CLOCK_TEST
static media_source_t measured_source;
static uint32_t decode_read_us, max_decode_read_us, max_decode_cpu_us;

static int32_t measured_read(void *ctx, uint32_t off, void *out, uint32_t n) {
    const media_source_t *source = ctx;
    const uint32_t start = time_us_32();
    const int32_t result = source->read(source->ctx, off, out, n);
    decode_read_us += time_us_32() - start;
    return result;
}
#endif
static uint32_t pending, sent, position;
static uint64_t publish_at, clock_ready;

void player_set_library(const ui_library_t *lib, media_library_t *m) {
    library = lib; media = m;
}
static uint32_t lib_count(ui_list_kind_t list, uint32_t parent) {
    return library && library->count ? library->count(list, parent, library->ctx) : 0;
}
static uint32_t lib_id_at(ui_list_kind_t list, uint32_t parent, uint32_t index) {
    ui_list_item_t item;
    return library && library->get_item &&
        library->get_item(list, parent, index, &item, library->ctx) ? item.id : 0;
}
static uint32_t rnd(void) {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng;
}
static void shuffle_range(uint32_t *items, uint16_t n) {
    for (uint16_t i = n > 1 ? n-1 : 0; i > 0; --i) {
        uint16_t j = (uint16_t)(rnd() % (i+1u));
        uint32_t tmp = items[i]; items[i] = items[j]; items[j] = tmp;
    }
}
static void stop_playback(void) {
#if PIPOD_PICO_RECOVERY
    test_tone = false;
#endif
    state = UI_PLAY_STOPPED; opening = draining = has_track = false;
    pending = sent = 0;
    tlv_soft_mute(true); i2s_out_pause(true); i2s_out_flush();
    if (media) media_library_release(media);
    ui_set_play_state(state);
}
static void play_index(uint16_t index, const char *selected_title) {
#if PIPOD_PICO_RECOVERY
    test_tone = false;
#endif
    manual_open = selected_title != NULL;
    snprintf(opening_title, sizeof opening_title, "%s", selected_title ? selected_title : "");
    if (index >= queue_len) {
        stop_playback();
        ui_set_track_notice(storage_fs_card_unavailable() ? UI_PLAYBACK_NOTICE_SD_UNAVAILABLE :
                            UI_PLAYBACK_NOTICE_NO_TRACK, opening_title);
        return;
    }
    if (!opening || manual_open) ui_set_track_notice(UI_PLAYBACK_NOTICE_STARTING, opening_title);
    tlv_soft_mute(true); i2s_out_pause(true); i2s_out_flush();
    queue_pos = index; opening = true; has_track = draining = false;
    state = UI_PLAY_PLAYING; pending = sent = position = 0;
}
static bool advance_relative(int step, bool wrap) {
    if (!queue_len) return false;
    int next = (int)queue_pos + step;
    if (next >= queue_len) { if (!wrap) return false; next = 0; }
    if (next < 0) { if (!wrap) return false; next = queue_len-1; }
    attempts = 0; play_index((uint16_t)next, NULL); return true;
}
static void build_queue(ui_list_kind_t list, uint32_t parent, uint32_t selected,
                        uint32_t item_id) {
    ui_list_kind_t songs = UI_LIST_SONGS;
    if (list == UI_LIST_PLAYLIST_SONGS) songs = list;
    else if (list != UI_LIST_SONGS) parent = UI_ID_ALL;
    queue_len = 0;
    uint32_t count = lib_count(songs, parent);
    if (count > QUEUE_MAX) count = QUEUE_MAX;
    for (uint32_t i=0; i<count; ++i) {
        uint32_t id = lib_id_at(songs, parent, i);
        if (id) queue[queue_len++] = id;
    }
    uint16_t start = 0;
    ui_list_item_t item = {0};
    if (item_id) {
        while (start < queue_len && queue[start] != item_id) ++start;
        if (library && library->get_item &&
            library->get_item(songs, parent, selected, &item, library->ctx) && item.id == item_id) {
            if (start == queue_len) {
                if (queue_len < QUEUE_MAX) ++queue_len;
                else --start;
                queue[start] = item_id;
            }
        } else {
            item.title[0] = '\0';
        }
    } else if (selected < queue_len) {
        start = (uint16_t)selected;
    }
    if (shuffle && start < queue_len && queue_len > 1) {
        uint32_t chosen = queue[start]; queue[start] = queue[0]; queue[0] = chosen;
        shuffle_range(queue+1, queue_len-1); start = 0;
    }
    attempts = 0; play_index(start, item_id ? item.title : NULL);
}
static void publish_position(void) {
    ui_set_position(position);
    const char *line = lyrics_at(&lyrics, position);
    if (line != published_lyric) {
        ui_set_lyric(line);
        published_lyric = line;
    }
}

static void seek_to(uint32_t ms) {
    if (!has_track) return;
    tlv_soft_mute(true); i2s_out_pause(true); i2s_out_flush();
    audio_decoder_seek(&decoder, ms);
    pending = sent = 0; draining = false;
    position = audio_decoder_position(&decoder);
    clock_ready = time_us_64()+1000;
#if PIPOD_PICO_RECOVERY
    priming = true;
#endif
    publish_position();
}
static void command(const ui_command_t *cmd) {
    switch (cmd->type) {
    case UI_CMD_PLAY_LIST:
        build_queue((ui_list_kind_t)cmd->list, cmd->parent_id, cmd->index, cmd->item_id); break;
    case UI_CMD_TOGGLE_PAUSE:
        if (!has_track) break;
        state = state == UI_PLAY_PLAYING ? UI_PLAY_PAUSED : UI_PLAY_PLAYING;
        tlv_soft_mute(true); i2s_out_pause(true); /* flushes the PCM ring */
        pending = sent = 0; /* drop the partial decode quantum with the ring */
        clock_ready = time_us_64()+1000;
#if PIPOD_PICO_RECOVERY
        priming = true;
#endif
        ui_set_play_state(state); break;
    case UI_CMD_NEXT:
        if (!advance_relative(1, true)) stop_playback();
        break;
    case UI_CMD_PREV:
        if (has_track && position > RESTART_THRESHOLD_MS) seek_to(0);
        else if (!advance_relative(-1, true)) seek_to(0);
        break;
    case UI_CMD_SEEK:
        seek_to(cmd->value < 0 ? 0 : (uint32_t)cmd->value); break;
    case UI_CMD_SET_VOLUME:
        volume = cmd->value < 0 ? 0 : cmd->value > 100 ? 100 : (uint8_t)cmd->value;
        tlv_set_volume(volume); ui_set_volume(volume); break;
    case UI_CMD_SET_SHUFFLE:
        shuffle = cmd->value != 0; ui_set_modes(shuffle, repeat); break;
    case UI_CMD_SET_REPEAT:
        repeat = cmd->value != 0; ui_set_modes(shuffle, repeat); break;
    case UI_CMD_SHUFFLE_ALL:
        build_queue(UI_LIST_SONGS, UI_ID_ALL, 0, 0);
        shuffle_range(queue, queue_len); attempts = 0; play_index(0, NULL); break;
#if PIPOD_PROTON_DOOM
    case UI_CMD_LAUNCH_DOOM:
        if (proton_doom_available()) {
            stop_playback();
            proton_doom_launch();
        }
        break;
#endif
    default: break;
    }
}
static ui_playback_notice_t audio_failure_notice(void) {
    switch (tlv_output_fault()) {
    case TLV_OUTPUT_I2C_ERROR: return UI_PLAYBACK_NOTICE_DAC_UNREACHABLE;
    case TLV_OUTPUT_SPEAKER_ERROR: return UI_PLAYBACK_NOTICE_SPEAKER_FAILED;
    default: return UI_PLAYBACK_NOTICE_AUDIO_FAILED;
    }
}

/* Exactly one candidate per slice: an all-unsupported repeat queue terminates
 * after one traversal rather than spinning forever in the input loop. */
static void open_track(void) {
    media_track_info_t ti = {0};
    const unsigned long id = queue[queue_pos];
    ui_playback_notice_t error = UI_PLAYBACK_NOTICE_NONE;
    if (!media || !media_library_track(media, queue[queue_pos], &ti) || !ti.source.size) {
        error = media_library_uses_sd(media) && storage_fs_card_unavailable() ?
                UI_PLAYBACK_NOTICE_SD_UNAVAILABLE : UI_PLAYBACK_NOTICE_READ_FAILED;
        printf("[audio] track %lu: cannot open media or empty audio payload\n", id);
    } else if (!audio_ready) {
        error = audio_failure_notice();
    } else if (!audio_decoder_open(&decoder, &ti.source, ti.format, ti.sample_rate,
                                   ti.channels, ti.bits_per_sample, ti.duration_ms)) {
        error = media_library_uses_sd(media) && storage_fs_card_unavailable() ?
                UI_PLAYBACK_NOTICE_SD_UNAVAILABLE : UI_PLAYBACK_NOTICE_UNSUPPORTED;
        printf("[audio] track %lu: decoder rejected %s, %lu Hz, %u ch, %u bits\n", id,
               media_format_name(ti.format), (unsigned long)ti.sample_rate,
               (unsigned)ti.channels, (unsigned)ti.bits_per_sample);
    } else if (!i2s_out_set_rate(decoder.rate) || !tlv_set_rate(decoder.rate)) {
        error = audio_failure_notice();
        printf("[audio] track %lu: I2S or DAC setup failed at %lu Hz\n", id,
               (unsigned long)decoder.rate);
    }
    if (error != UI_PLAYBACK_NOTICE_NONE) {
        ++attempts;
        const bool track_error = error == UI_PLAYBACK_NOTICE_READ_FAILED ||
                                 error == UI_PLAYBACK_NOTICE_UNSUPPORTED;
        if (manual_open || !track_error || attempts >= queue_len ||
            (queue_pos+1 >= queue_len && !repeat)) {
            stop_playback();
            ui_set_track_notice(error, ti.title[0] ? ti.title : opening_title);
            return;
        }
        play_index((uint16_t)((queue_pos+1)%queue_len), NULL); return;
    }
#if PIPOD_PICO_CLOCK_TEST
    if (decoder.source.read && !decoder.source.xip_base) {
        measured_source = decoder.source;
        decoder.source.read = measured_read;
        decoder.source.ctx = &measured_source;
    }
#endif
    memset(&track, 0, sizeof(track));
    track.track_id = ti.id; track.album_id = ti.album_id;
    snprintf(track.title, sizeof(track.title), "%s", ti.title);
    snprintf(track.artist, sizeof(track.artist), "%s", ti.artist);
    snprintf(track.album, sizeof(track.album), "%s", ti.album);
    track.duration_ms = ti.duration_ms;
    track.queue_index = queue_pos+1; track.queue_length = queue_len;
    lyrics_parse(&lyrics, media_library_read_lyrics(media, ti.index, lyrics.text, sizeof lyrics.text));
    published_lyric = NULL;
    ui_set_now_playing(&track); ui_set_play_state(state); publish_position();
    opening = false; has_track = true; attempts = 0;
    clock_ready = time_us_64(); /* wait for codec settle before consuming PCM */
#if PIPOD_PICO_RECOVERY
    priming = true;
#endif
}
void player_init(bool i2s_ready, bool dac_ready) {
    audio_ready = i2s_ready && dac_ready;
    queue_len = queue_pos = 0; has_track = opening = draining = false;
    state = UI_PLAY_STOPPED; volume = PLAYER_INITIAL_VOLUME;
    shuffle = repeat = false; tlv_set_volume(volume); tlv_soft_mute(true);
    ui_set_play_state(state); ui_set_volume(volume); ui_set_modes(false, false);
    ui_set_battery(100, false); /* No battery ADC is wired; not a fake drain. */
}

#if PIPOD_PICO_RECOVERY
void player_toggle_test_tone(void) {
    const bool enable = !test_tone;
    stop_playback();
    if (!enable) {
        puts("[audio] test tone stopped");
        return;
    }
    if (!audio_ready || !i2s_out_set_rate(48000) || !tlv_set_rate(48000)) {
        puts("[audio] test tone unavailable: audio setup failed");
        return;
    }
    tone_phase = 0;
    test_tone = true;
    puts("[audio] test tone: continuous 1 kHz at 48 kHz, press t to stop");
}

static void update_test_tone(void) {
    static const int16_t sine[] = {
        0,267,530,784,1024,1247,1448,1625,1774,1892,1978,2030,
        2048,2030,1978,1892,1774,1625,1448,1247,1024,784,530,267,
        0,-267,-530,-784,-1024,-1247,-1448,-1625,-1774,-1892,-1978,-2030,
        -2048,-2030,-1978,-1892,-1774,-1625,-1448,-1247,-1024,-784,-530,-267
    };
    if (tlv_output_fault() != TLV_OUTPUT_OK) {
        stop_playback();
        puts("[audio] test tone stopped: DAC output fault");
        return;
    }
    if (i2s_out_free_frames() >= 512) {
        for (unsigned i = 0; i < 512; ++i) {
            decoder.pcm[i * 2] = decoder.pcm[i * 2 + 1] = sine[tone_phase];
            if (++tone_phase == sizeof sine / sizeof sine[0]) tone_phase = 0;
        }
        (void)i2s_out_write(decoder.pcm, 512);
    }
    if (!i2s_out_free_frames() && tlv_output_settled()) {
        i2s_out_pause(false);
        tlv_soft_mute(false);
    }
}
#endif

#if PIPOD_PICO_CLOCK_TEST || PIPOD_PROTON_USB_DIAGNOSTICS
void player_test_first_track(void) {
    build_queue(UI_LIST_SONGS, UI_ID_ALL, 0, 0);
    if (!queue_len) puts("[player] no indexed tracks");
}
#endif

#if PIPOD_PICO_CLOCK_TEST
void player_test_pcm(void) {
    static uint32_t next_wav;
    stop_playback();
    if (!media || !media_library_uses_sd(media)) {
        puts("[PCM test] no SD library");
        return;
    }
    const uint32_t count = lib_count(UI_LIST_SONGS, UI_ID_ALL);
    uint32_t sample_id = 0;
    media_track_info_t ti;
    for (uint32_t checked = 0; checked < count; ++checked) {
        const uint32_t i = (next_wav + checked) % count;
        const uint32_t id = lib_id_at(UI_LIST_SONGS, UI_ID_ALL, i);
        if (!id || !media_library_track(media, id, &ti) || !ti.source.size) continue;
        if (!sample_id && ti.source.size >= 65536) sample_id = id;
        if (ti.format == MEDIA_FMT_WAV) {
            next_wav = (i + 1) % count;
            printf("[PCM test] %s: %lu Hz, %u ch, %u bits, %lu ms\n", ti.title,
                   (unsigned long)ti.sample_rate, (unsigned)ti.channels,
                   (unsigned)ti.bits_per_sample, (unsigned long)ti.duration_ms);
            queue[0] = id;
            queue_len = 1;
            attempts = 0;
            play_index(0, ti.title);
            return;
        }
    }
    puts("[PCM test] no WAV indexed; measuring 2048-byte reads from SD");
    if (sample_id && media_library_track(media, sample_id, &ti) && ti.source.read) {
        const uint32_t limit = ti.source.size < 768 * 1024 ? ti.source.size : 768 * 1024;
        const uint32_t start = time_us_32();
        uint32_t offset = 0, max_read_us = 0;
        while (limit - offset >= 2048) {
            const uint32_t read_start = time_us_32();
            if (ti.source.read(ti.source.ctx, offset, decoder.input, 2048) != 2048) break;
            const uint32_t read_us = time_us_32() - read_start;
            if (read_us > max_read_us) max_read_us = read_us;
            offset += 2048;
        }
        const uint32_t elapsed = time_us_32() - start;
        const uint32_t bytes_per_sec = elapsed ? (uint32_t)(offset * 1000000ull / elapsed) : 0;
        printf("[PCM test] %lu bytes, %lu B/s, max read %lu us%s\n", (unsigned long)offset,
               (unsigned long)bytes_per_sec, (unsigned long)max_read_us,
               limit - offset >= 2048 ? " (read error)" : "");
    }
    media_library_release(media);
}

void player_test_stop(void) {
    stop_playback();
}
#endif

void player_update(void) {
    audio_output_update();
    ui_command_t cmd;
    if (ui_poll_command(&cmd)) command(&cmd); /* bounded command work */
#if PIPOD_PICO_RECOVERY
    if (test_tone) { update_test_tone(); return; }
#endif
    if (opening) { open_track(); return; }
    if (has_track && tlv_output_fault() != TLV_OUTPUT_OK) {
        stop_playback();
        ui_set_track_notice(audio_failure_notice(), track.title);
        return;
    }
    if (!has_track || state != UI_PLAY_PLAYING) return;
    uint64_t now = time_us_64();
    if (clock_ready) {
        if (now < clock_ready || !tlv_output_settled()) return;
        clock_ready = 0;
    }
    if (!pending && !draining && i2s_out_free_frames()) {
#if PIPOD_PICO_RECOVERY
        const uint32_t decode_start = time_us_32();
#endif
#if PIPOD_PICO_CLOCK_TEST
        decode_read_us = 0;
#endif
        int frames = audio_decoder_step(&decoder); /* one decode quantum */
#if PIPOD_PICO_RECOVERY
        const uint32_t elapsed = time_us_32() - decode_start;
        if (elapsed > max_decode_us) max_decode_us = elapsed;
#endif
#if PIPOD_PICO_CLOCK_TEST
        const uint32_t decode_cpu_us = elapsed - decode_read_us;
        if (decode_read_us > max_decode_read_us) max_decode_read_us = decode_read_us;
        if (decode_cpu_us > max_decode_cpu_us) max_decode_cpu_us = decode_cpu_us;
#endif
        if (frames < 0) {
            if (frames == -2) printf("[audio] decode/read error\n");
            draining = true;
        } else { pending = (uint32_t)frames; sent = 0; }
    }
    if (pending) {
        uint32_t n = i2s_out_write(decoder.pcm+sent*2, pending);
        pending -= n; sent += n;
    }
    i2s_out_stats_t stats = i2s_out_stats();
#if PIPOD_PICO_RECOVERY
    if (priming && (draining || !i2s_out_free_frames())) priming = false;
    if (!priming && stats.queued_frames) {
        i2s_out_pause(false);
        tlv_soft_mute(false);
    }
#else
    if (stats.queued_frames) { i2s_out_pause(false); tlv_soft_mute(false); }
#endif
    uint32_t ahead = pending + stats.queued_frames;
    uint32_t decoded = audio_decoder_position(&decoder);
    uint32_t delay = decoder.rate ? ahead*1000/decoder.rate : 0;
    position = decoded > delay ? decoded-delay : 0;
    if (now-publish_at >= 100000) { publish_at = now; publish_position(); }
    if (draining && !pending && !stats.queued_frames) {
        if (decoder.error) {
            const ui_playback_notice_t notice =
                media_library_uses_sd(media) && storage_fs_card_unavailable() ?
                UI_PLAYBACK_NOTICE_SD_UNAVAILABLE : UI_PLAYBACK_NOTICE_READ_FAILED;
            stop_playback();
            ui_set_track_notice(notice, track.title);
        } else if (!advance_relative(1, repeat)) {
            stop_playback();
        }
    }
}
void player_print_status(void) {
    i2s_out_stats_t stats = i2s_out_stats();
#if PIPOD_PICO_RECOVERY
    const uint64_t now = time_us_64();
    const uint32_t frames = stats.completed_frames - last_output_frames;
    const uint32_t measured = last_output_report && now > last_output_report ?
        (uint32_t)(frames * 1000000ull / (now - last_output_report)) : 0;
    printf("[audio timing] %s target %lu Hz DMA %lu frames/s queue %lu FIFO stalls %lu max decode+read %lu us\n",
           test_tone ? "tone" : "file/idle", (unsigned long)stats.rate, (unsigned long)measured,
           (unsigned long)stats.queued_frames, (unsigned long)stats.fifo_stalls, (unsigned long)max_decode_us);
    max_decode_us = 0;
    last_output_report = now;
    last_output_frames = stats.completed_frames;
#endif
#if PIPOD_PICO_CLOCK_TEST
    printf("[clock decode] max CPU %lu us, max SD %lu us per decode step\n",
           (unsigned long)max_decode_cpu_us, (unsigned long)max_decode_read_us);
    max_decode_cpu_us = max_decode_read_us = 0;
#endif
    printf("[player] %s %u/%u %s - %s pos %lu ms vol %u underruns %lu output %s\n",
           state == UI_PLAY_PLAYING ? "playing" : state == UI_PLAY_PAUSED ? "paused" : "stopped",
           has_track ? queue_pos+1 : 0, queue_len, has_track ? track.artist : "",
           has_track ? track.title : "", (unsigned long)position, volume,
           (unsigned long)stats.underruns,
           audio_output_current() == TLV_OUT_HEADPHONES ? "headphones" : "speaker");
}
