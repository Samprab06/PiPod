#include "audio_output.h"
#include "pico/stdlib.h"
#include <stdio.h>
static bool candidate, initialized, switching;
static uint64_t changed_at, poll_at;
static tlv_output_t current = TLV_OUT_SPEAKER;

void audio_output_init(void) {
    current = TLV_OUT_SPEAKER;
    switching = true;
    initialized = false;
    poll_at = time_us_64();
}

void audio_output_update(void) {
    uint64_t now = time_us_64();
    tlv_service();
    if (tlv_output_fault() == TLV_OUTPUT_I2C_ERROR) return;
    if (switching && tlv_output_settled()) {
        switching = false;
        printf("[audio] output: %s\n", current == TLV_OUT_HEADPHONES ? "headphones" : "speaker");
    }

    /* Use the debounced codec status over I2C. The GP13 connection can be left
     * open, and there is no GPIO interrupt to service during a jack transition. */
    bool pending = initialized && candidate != (current == TLV_OUT_HEADPHONES);
    if (now-poll_at < (pending ? 20000u : 100000u)) return;
    poll_at = now;
    bool hp;
    if (!tlv_headphones_present(&hp)) return;
    if (!initialized || candidate != hp) {
        candidate = hp; changed_at = now; initialized = true;
    }
    tlv_output_t desired = hp ? TLV_OUT_HEADPHONES : TLV_OUT_SPEAKER;
    if (now-changed_at >= 150000 && desired != current) {
        printf("[audio] jack %s, switching to %s\n", hp ? "inserted" : "removed",
               hp ? "headphones" : "speaker");
        if (tlv_set_output(desired)) {
            current = desired;
            switching = true;
        }
    }
}
tlv_output_t audio_output_current(void) { return current; }
