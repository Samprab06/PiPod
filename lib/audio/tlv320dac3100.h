#ifndef TLV320DAC3100_H
#define TLV320DAC3100_H
#include <stdbool.h>
#include <stdint.h>
typedef enum { TLV_OUT_HEADPHONES = 1, TLV_OUT_SPEAKER = 2 } tlv_output_t;
typedef enum { TLV_OUTPUT_OK, TLV_OUTPUT_I2C_ERROR, TLV_OUTPUT_SPEAKER_ERROR } tlv_output_fault_t;
bool tlv_init(void);
bool tlv_output_settled(void);
tlv_output_fault_t tlv_output_fault(void);
bool tlv_set_rate(uint32_t rate);
void tlv_set_volume(uint8_t volume);
void tlv_soft_mute(bool mute);
bool tlv_set_output(tlv_output_t output);
bool tlv_headphones_present(bool *present);
void tlv_print_i2c_probe(void);
void tlv_service(void);
#endif
