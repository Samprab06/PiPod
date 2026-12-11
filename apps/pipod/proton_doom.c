#include "proton_doom.h"

#include <stdint.h>
#include "boot/picobin.h"
#include "hardware/structs/scb.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"

/* Shared with the Proton port linker and resource packer. */
#define DOOM_IMAGE_BASE 0x10730000u
#define DOOM_WHD_BASE 0x10780000u
#define DOOM_IMAGE_BYTES (DOOM_WHD_BASE - DOOM_IMAGE_BASE)
#define WHD_MAGIC 0x44485749u /* IWHD */

#define DOOM_STAGE_TAG 0x444f4f00u
static const uint32_t doom_boot_request = 0x444f4f4du;

bool proton_doom_available(void) {
    if (*(const volatile uint32_t *)DOOM_WHD_BASE != WHD_MAGIC) return false;
    const volatile uint32_t *image = (const volatile uint32_t *)DOOM_IMAGE_BASE;
    const uint32_t stack = image[0], entry = image[1];
    if (stack <= 0x20000000u || stack > 0x20082000u ||
        !(entry & 1u) || entry < DOOM_IMAGE_BASE || entry >= DOOM_IMAGE_BASE + DOOM_IMAGE_BYTES)
        return false;
    for (unsigned i = 0; i + 1 < 4096 / sizeof *image; ++i) {
        if (image[i] == PICOBIN_BLOCK_MARKER_START &&
            (image[i + 1] & 0xffu) == PICOBIN_BLOCK_ITEM_1BS_IMAGE_TYPE)
            return true;
    }
    return false;
}

__attribute__((naked, noreturn)) static void enter_doom(
    uint32_t stack __attribute__((unused)), uint32_t entry __attribute__((unused))) {
    __asm volatile("movs r2, #0\n"
                   "msr msplim, r2\n"
                   "msr msp, r0\n"
                   "cpsie i\n"
                   "bx r1\n");
}

uint32_t proton_doom_last_stage(void) {
    const bool requested = watchdog_caused_reboot() && watchdog_hw->scratch[2] == doom_boot_request;
    const uint32_t saved_stage = watchdog_hw->scratch[3];
    watchdog_hw->scratch[2] = 0;
    watchdog_hw->scratch[3] = 0;
    if (requested && proton_doom_available()) {
        /* Start from an ordinary reset before PiPod starts USB, DMA, or core 1.
         * Keep the default XIP mapping used by the relocated image. */
        const volatile uint32_t *image = (const volatile uint32_t *)DOOM_IMAGE_BASE;
        watchdog_hw->scratch[3] = DOOM_STAGE_TAG | 1u;
        watchdog_enable(6500, false);
        save_and_disable_interrupts();
        scb_hw->vtor = DOOM_IMAGE_BASE;
        __dsb();
        __isb();
        enter_doom(image[0], image[1]);
    }
    return (saved_stage & 0xffffff00u) == DOOM_STAGE_TAG ? saved_stage & 0xffu : 0;
}

void proton_doom_launch(void) {
    watchdog_hw->scratch[2] = doom_boot_request;
    watchdog_reboot(0, 0, 100);
    for (;;) tight_loop_contents();
}
