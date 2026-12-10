#include "input_clickwheel.h"
#include <math.h>
#include <stddef.h>
#include <string.h>
#ifdef PIPOD_PINS_HEADER
#include PIPOD_PINS_HEADER
#else
#include "../../boards/pipod_breadboard_pins.h"
#endif

static int32_t difference(int32_t a, int32_t b) {
    int32_t d = a - b;
    if (d > 1800) d -= 3600;
    if (d < -1800) d += 3600;
    return d;
}
void input_clickwheel_default_config(input_clickwheel_config_t *c) {
    memset(c, 0, sizeof(*c));
    c->ring_count = 11;
    for (unsigned i = 0; i < 11; ++i) c->ring[i] = (uint8_t)i;
    c->centre = 11;
    c->function[0] = CLICKWHEEL_MENU;
    c->function[3] = CLICKWHEEL_NEXT;
    c->function[5] = c->function[6] = CLICKWHEEL_PLAY_PAUSE;
    c->function[8] = CLICKWHEEL_PREV;
    c->function[11] = CLICKWHEEL_SELECT;
    c->threshold = 6;
    c->ticks_per_rev = 24;
    c->hysteresis_deg10 = 40;
    c->move_deg10 = 250;
    c->tap_ms = 350;
    c->hold_ms = 500;
}
void input_clickwheel_dfrobot_config(input_clickwheel_config_t *c) {
    input_clickwheel_default_config(c);
    memset(c->function, 0, sizeof(c->function));
#define RING_ID(ch, fn) ch,
    static const uint8_t ring[] = { PIPOD_DFROBOT_RING(RING_ID) };
#undef RING_ID
    c->ring_count = sizeof(ring);
    memcpy(c->ring, ring, sizeof(ring));
#define RING_FN(ch, fn) c->function[ch] = fn;
    PIPOD_DFROBOT_RING(RING_FN)
#undef RING_FN
    c->centre = PIPOD_DFROBOT_CENTRE;
    if (c->centre < 12u) c->function[c->centre] = CLICKWHEEL_SELECT;
    c->ticks_per_rev = PIPOD_DFROBOT_TICKS_PER_REV;
    c->release_grace_ms = 25; /* bridge brief gaps between the eight pads */
}
void input_clickwheel_init(input_clickwheel_t *w,
    const input_clickwheel_config_t *c, input_clickwheel_wheel_cb wc,
    input_clickwheel_button_cb bc, void *user) {
    memset(w, 0, sizeof(*w));
    if (c) w->config = *c;
    else input_clickwheel_default_config(&w->config);
    if (w->config.ring_count < 3 || w->config.ring_count > 11)
        w->config.ring_count = 11;
    if (!w->config.ticks_per_rev) w->config.ticks_per_rev = 24;
    w->quantizer.ticks_per_rev = w->config.ticks_per_rev;
    w->quantizer.hysteresis_deg10 = w->config.hysteresis_deg10;
    w->wheel_cb = wc;
    w->button_cb = bc;
    w->user = user;
    w->angle_deg10 = -1;
}
static void button(input_clickwheel_t *w, input_clickwheel_button_t b, bool down) {
    if (b != CLICKWHEEL_NONE && w->button_cb) w->button_cb(b, down, w->user);
}
static bool swipe_side(input_clickwheel_button_t action) {
    return action == CLICKWHEEL_NEXT || action == CLICKWHEEL_PREV;
}

static bool consume_centre_swipe(input_clickwheel_t *w, uint16_t mask,
                                 bool centre, uint32_t now) {
    const input_clickwheel_config_t *c = &w->config;
    if (!c->swipe_left_mask || !c->swipe_right_mask) return false;
    const uint32_t swipe_ms = 450;
    const uint16_t sides = c->swipe_left_mask | c->swipe_right_mask;
    if (w->swipe_finished) {
        if (!centre && !(mask & sides)) w->swipe_finished = false;
        return true;
    }
    if (w->swipe_origin == CLICKWHEEL_NONE) {
        if (!centre || w->centre_down || !w->active || w->scrolling || w->held ||
            now - w->start_ms >= swipe_ms ||
            !swipe_side(w->candidate))
            return false;
        w->swipe_origin = w->candidate;
        w->swipe_started_ms = w->start_ms;
    }
    const bool from_right = w->swipe_origin == CLICKWHEEL_NEXT;
    const uint16_t origin = from_right ? c->swipe_right_mask : c->swipe_left_mask;
    const uint16_t destination = from_right ? c->swipe_left_mask : c->swipe_right_mask;
    if (now - w->swipe_started_ms >= swipe_ms) {
        w->swipe_finished = centre || (mask & sides);
        w->swipe_origin = CLICKWHEEL_NONE;
    } else if ((mask & destination) && !(mask & origin)) {
        const input_clickwheel_button_t action = from_right ? CLICKWHEEL_MENU : CLICKWHEEL_SELECT;
        button(w, action, true);
        button(w, action, false);
        w->swipe_finished = true;
        w->swipe_origin = CLICKWHEEL_NONE;
    }
    return true;
}

void input_clickwheel_feed(input_clickwheel_t *w, const uint16_t deltas[12],
                           uint16_t mask, uint32_t now) {
    const input_clickwheel_config_t *c = &w->config;
    const bool centre = c->centre < 12 && (mask & (1u << c->centre));
    const bool swipe = consume_centre_swipe(w, mask, centre, now);
    if (!swipe && centre != w->centre_down) {
        button(w, c->function[c->centre], centre);
        w->centre_down = centre;
    }
    if (centre || swipe) {
        if (w->held) button(w, w->candidate, false);
        w->active = w->held = false;
        w->ring_missing = false;
        (void)input_wheel_feed_angle_to_state(&w->quantizer, 0, false);
        w->angle_deg10 = -1;
        return;
    }
    float east = 0, north = 0;
    unsigned strongest = 12, strongest_sector = 0;
    uint16_t max_weight = 0;
    uint16_t sectors = 0;
    for (unsigned k = 0; k < c->ring_count; ++k) {
        unsigned e = c->ring[k];
        if (e >= 12 || !(mask & (1u << e))) continue;
        uint16_t weight = deltas ? deltas[e] : 1;
        if (deltas && weight < c->threshold) continue;
        if (deltas) {
            float rad = (float)k * 6.28318530718f / c->ring_count;
            east += weight * sinf(rad);
            north += weight * cosf(rad);
        } else {
            sectors |= 1u << k;
        }
        if (weight > max_weight) {
            max_weight = weight;
            strongest = e;
            strongest_sector = k;
        }
    }
    bool touching = strongest < 12 && (!deltas || east * east + north * north > 0.0001f);
    if (!touching) {
        if (w->active) {
            if (!w->ring_missing) {
                w->first_missing_ms = now;
                w->ring_missing = true;
            }
            uint32_t grace = c->release_grace_ms;
            if (c->swipe_left_mask && c->swipe_right_mask && swipe_side(w->candidate) &&
                !w->scrolling && !w->held && grace < 65u)
                grace = 65u;
            if (now - w->first_missing_ms < grace) return;
            if (w->held) button(w, w->candidate, false);
            else if (!w->scrolling && w->first_missing_ms - w->start_ms <= c->tap_ms) {
                button(w, w->candidate, true);
                button(w, w->candidate, false);
            }
        }
        w->active = w->held = false;
        w->ring_missing = false;
        w->angle_deg10 = -1;
        (void)input_wheel_feed_angle_to_state(&w->quantizer, 0, false);
        return;
    }
    if (!deltas) {
        /* A finger spans adjacent electrodes. Ignore disconnected touches
         * instead of averaging them into an unrelated wheel position. */
        unsigned start = 0;
        while (start < c->ring_count &&
               (!(sectors & (1u << start)) ||
                (sectors & (1u << ((start + c->ring_count - 1u) % c->ring_count)))))
            ++start;
        if (start == c->ring_count) return;
        unsigned width = 0;
        do {
            sectors &= ~(1u << ((start + width) % c->ring_count));
            ++width;
        } while (sectors & (1u << ((start + width) % c->ring_count)));
        if (sectors || width > 3) return;
        w->angle_deg10 = ((2u * start + width - 1u) * 1800u / c->ring_count) % 3600u;
    }
    w->ring_missing = false;
    /* Once scrolling is confirmed, use the neighbouring deltas before the
     * MPR121 marks them touched. The higher floor rejects idle pad noise. */
    if (w->scrolling && strongest < 12 && deltas) {
        const unsigned adjacent[] = {
            (strongest_sector + c->ring_count - 1) % c->ring_count,
            (strongest_sector + 1) % c->ring_count,
        };
        for (unsigned i = 0; i < 2; ++i) {
            const unsigned k = adjacent[i];
            const unsigned e = c->ring[k];
            if (e >= 12 || (mask & (1u << e)) || deltas[e] < 2u * c->threshold)
                continue;
            const float weight = deltas[e] < max_weight / 2u ? deltas[e] : max_weight / 2u;
            const float rad = (float)k * 6.28318530718f / c->ring_count;
            east += weight * sinf(rad);
            north += weight * cosf(rad);
        }
    }
    if (deltas) {
        w->angle_deg10 = ((int32_t)lroundf(atan2f(east, north) *
                          572.95779513f) + 3600) % 3600;
    }
    if (!w->active) {
        w->active = true;
        w->start_ms = now;
        w->start_angle = w->angle_deg10;
        (void)input_wheel_feed_angle_to_state(&w->quantizer, w->angle_deg10, true);
        w->candidate = c->function[strongest];
        w->scrolling = w->candidate == CLICKWHEEL_NONE;
        w->held = false;
        w->pending = 0;
        return;
    }
    if (w->held) return; /* committed hold cannot later turn into scroll */
    w->pending += input_wheel_feed_angle_to_state(&w->quantizer, w->angle_deg10, true);
    int32_t travel = difference(w->angle_deg10, w->start_angle);
    const bool inside_menu_pad = c->keep_menu_on_adjacent_pads &&
        w->candidate == CLICKWHEEL_MENU && c->function[strongest] == CLICKWHEEL_MENU;
    if (!inside_menu_pad && (travel > c->move_deg10 || travel < -(int32_t)c->move_deg10))
        w->scrolling = true;
    if (w->scrolling) {
        if (w->pending && w->wheel_cb) w->wheel_cb((int16_t)w->pending, w->user);
        w->pending = 0;
    } else if (now - w->start_ms >= c->hold_ms) {
        w->held = true;
        w->pending = 0;
        button(w, w->candidate, true);
    }
}
