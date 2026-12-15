// pdm_cic_lut.h -- byte-at-a-time 4th-order CIC integrator step.
//
// The bit-serial form (4 integrator adds per PDM bit) cost ~1ms per 256-byte
// buffer per decimator on the M0+, against a 0.8ms real-time budget for ALL
// consumers, so 63% of buffers were dropped and every drop was a
// discontinuity (audible click). Advancing 8 bits at once from closed-form
// contributions is mathematically identical (mod 2^32, same as the bit loop)
// at ~1/8 the work. See pdm_cic_lut.c for the derivation.
#pragma once
#include <stdint.h>

extern uint32_t pdm_cic_s1[256], pdm_cic_s2[256], pdm_cic_s3[256], pdm_cic_s4[256];
extern int pdm_cic_lut_ready;
void pdm_cic_lut_init(void);

// Bit order: MSB first = chronological, each bit mapped to +1/-1.
static inline __attribute__((always_inline))
void pdm_cic4_step_byte(uint32_t *i1, uint32_t *i2, uint32_t *i3, uint32_t *i4, uint8_t byte) {
    uint32_t a1 = *i1, a2 = *i2, a3 = *i3, a4 = *i4;
    *i4 = a4 + (a3 << 3) + 36u * a2 + 120u * a1 + pdm_cic_s4[byte];
    *i3 = a3 + (a2 << 3) + 36u * a1 + pdm_cic_s3[byte];
    *i2 = a2 + (a1 << 3) + pdm_cic_s2[byte];
    *i1 = a1 + pdm_cic_s1[byte];
}
