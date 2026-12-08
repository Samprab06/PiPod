/*
 * Host-side unit test for lib/input/input_wheel.c (no Pico SDK needed).
 *
 * Build (MSYS2 UCRT64) from the repo root:
 *   C:/msys64/ucrt64/bin/gcc -std=c11 -Wall -Wextra -O2 \
 *       -I lib/input -I lib/ui -I lib/gfx \
 *       lib/input/test/wheel_host_test.c lib/input/input_wheel.c -lm \
 *       -o build/wheel_host_test.exe
 *   ./build/wheel_host_test.exe
 *
 * ui_post_wheel() is stubbed here; the test only checks the abstract ticks the
 * adapter would post. Exit code is 0 when every check passes.
 */

#include <stdio.h>
#include <stdlib.h>

#include "input_wheel.h"
#include "ui.h"

static int g_ticks;
static int g_posts;
static int g_failures;

bool ui_post_wheel(int16_t ticks) {
    g_ticks += ticks;
    g_posts++;
    return true;
}

static void reset(int32_t ticks_per_rev, int32_t hysteresis_deg10) {
    input_wheel_init((uint16_t)ticks_per_rev, (uint16_t)hysteresis_deg10);
    g_ticks = 0;
    g_posts = 0;
}

static void expect_eq(const char *what, long want, long got) {
    if (want == got) {
        printf("PASS  %-42s %ld\n", what, got);
    } else {
        printf("FAIL  %-42s want %ld got %ld\n", what, want, got);
        g_failures++;
    }
}

static void feed(int32_t angle_deg10) {
    input_wheel_feed_angle(angle_deg10, true);
}

int main(void) {
    /* --- basic direction, 24 ticks/rev => 15 deg per tick --------------- */
    reset(24, 40);
    feed(0);
    feed(150);
    feed(300);
    expect_eq("CW: two full steps -> +2 ticks", 2, g_ticks);
    expect_eq("CW: two posts", 2, g_posts);

    reset(24, 40);
    feed(0);
    feed(3450);
    expect_eq("CCW: one full step -> -1 tick", -1, g_ticks);

    /* --- wrap-around at 0/3600 ------------------------------------------ */
    reset(24, 40);
    feed(3500);
    feed(3590); /* +90, residue 90 */
    feed(20);   /* wraps: +30, residue 120 */
    feed(80);   /* +60, residue 180 -> one tick */
    expect_eq("CW across 0/3600 -> +1 tick", 1, g_ticks);

    reset(24, 40);
    feed(20);
    feed(3590); /* wraps: -30 */
    feed(3500); /* -90 */
    feed(3470); /* -30 -> -150 */
    expect_eq("CCW across 0/3600 -> -1 tick", -1, g_ticks);

    /* --- sub-tick accumulation, no spurious ticks ----------------------- */
    reset(24, 40);
    feed(0);
    feed(40);
    feed(80);
    feed(120);
    expect_eq("four 4-deg steps -> no tick yet", 0, g_ticks);
    feed(160);
    expect_eq("fifth step crosses 15 deg -> +1 tick", 1, g_ticks);

    /* --- hysteresis on reversal ----------------------------------------- */
    reset(24, 40); /* 4.0 deg deadband */
    feed(0);
    feed(90);  /* residue 90 */
    feed(70);  /* -20 back: residue 70, no tick */
    feed(0);   /* -70: crosses to 0, absorbed */
    expect_eq("hysteresis: back-and-forth -> no tick", 0, g_ticks);
    feed(3500); /* -100: residue -100 */
    expect_eq("hysteresis: reversal not yet a tick", 0, g_ticks);
    feed(3350); /* -150 -> residue -250 -> -1 tick */
    expect_eq("hysteresis: real reversal -> -1 tick", -1, g_ticks);

    /* --- jumps > 90 deg are ignored ------------------------------------- */
    reset(24, 40);
    feed(0);
    feed(1000); /* +100 deg, ignored, reference re-armed at 1000 */
    expect_eq("jump > 90 deg posts nothing", 0, g_ticks);
    feed(1150);
    expect_eq("after jump, normal movement resumes", 1, g_ticks);

    /* --- touch release resets the reference ----------------------------- */
    reset(24, 40);
    feed(100);
    input_wheel_feed_angle(100, false); /* finger off */
    feed(500);                          /* new reference, no tick */
    expect_eq("touch release: no tick from old angle", 0, g_ticks);
    feed(650);
    expect_eq("touch release: movement after re-touch counts", 1, g_ticks);

    reset(24, 40);
    feed(0);
    input_wheel_feed_angle(0, false);
    feed(150); /* would be +1 if the old reference had survived */
    expect_eq("touch release: re-reference at same angle", 0, g_ticks);

    /* --- circular centroid, 8 evenly spaced electrodes ------------------ */
    {
        uint16_t pads[8] = {0};

        pads[0] = 1000;
        expect_eq("centroid: pad 0 (12 o'clock)", 0, input_wheel_angle_from_pads(pads, 8));

        pads[0] = 0;
        pads[2] = 1000;
        expect_eq("centroid: pad 2 (3 o'clock)", 900, input_wheel_angle_from_pads(pads, 8));

        pads[2] = 0;
        pads[6] = 1000;
        expect_eq("centroid: pad 6 (9 o'clock)", 2700, input_wheel_angle_from_pads(pads, 8));

        pads[6] = 0;
        pads[0] = 500;
        pads[2] = 500;
        expect_eq("centroid: pads 0+2 -> 45 deg", 450, input_wheel_angle_from_pads(pads, 8));

        pads[0] = 0;
        pads[2] = 0;
        expect_eq("centroid: no touch -> -1", -1, input_wheel_angle_from_pads(pads, 8));

        pads[3] = 100; /* below the default threshold */
        expect_eq("centroid: below threshold -> -1", -1, input_wheel_angle_from_pads(pads, 8));
        pads[3] = 0;
    }

    /* --- feed_pads: centroid -> ticks ----------------------------------- */
    {
        uint16_t pads[8] = {0};

        reset(24, 40);
        pads[0] = 800;
        input_wheel_feed_pads(pads, 8, 200); /* reference at 0 deg */
        expect_eq("feed_pads: first touch posts nothing", 0, g_ticks);

        pads[0] = 0;
        pads[1] = 800; /* 45 deg = 3 ticks */
        input_wheel_feed_pads(pads, 8, 200);
        expect_eq("feed_pads: one electrode gap -> +3 ticks", 3, g_ticks);

        pads[1] = 0;
        input_wheel_feed_pads(pads, 8, 200); /* all below threshold: release */
        pads[1] = 800;
        input_wheel_feed_pads(pads, 8, 200); /* re-touch, no tick */
        expect_eq("feed_pads: release re-arms reference", 3, g_ticks);
    }

    if (g_failures == 0) {
        printf("\nALL WHEEL TESTS PASSED\n");
        return 0;
    }
    printf("\n%d CHECK(S) FAILED\n", g_failures);
    return 1;
}
