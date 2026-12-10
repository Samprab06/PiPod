#include "tlv320dac3100.h"

/* The PIO and DMA still drain decoded PCM at the track's sample rate. */
bool tlv_output_settled(void) { return true; }
tlv_output_fault_t tlv_output_fault(void) { return TLV_OUTPUT_OK; }
bool tlv_set_rate(uint32_t rate) { (void)rate; return true; }
void tlv_set_volume(uint8_t volume) { (void)volume; }
void tlv_soft_mute(bool mute) { (void)mute; }
bool tlv_set_output(tlv_output_t output) { (void)output; return false; }
bool tlv_headphones_present(bool *present) { (void)present; return false; }
void tlv_service(void) {}
