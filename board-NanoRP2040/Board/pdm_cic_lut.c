// Derivation: after N=8 samples, input x_k (k=0 oldest) has been inside
// integrator 1 for j=8-k steps, so it contributes 1, j, C(j+1,2), C(j+2,3)
// to integrators 1..4. Prior integrator state contributes: i1 -> (1, 8, 36,
// 120) to integrators 1..4, i2 -> (1, 8, 36) to 2..4, i3 -> (1, 8) to 3..4,
// i4 -> 1. Those coefficients are in pdm_cic4_step_byte; the tables below
// hold the per-byte input sums.
#include "pdm_cic_lut.h"

uint32_t pdm_cic_s1[256], pdm_cic_s2[256], pdm_cic_s3[256], pdm_cic_s4[256];
int pdm_cic_lut_ready = 0;

void pdm_cic_lut_init(void) {
    if (pdm_cic_lut_ready) return;
    for (int b = 0; b < 256; b++) {
        int32_t s1 = 0, s2 = 0, s3 = 0, s4 = 0;
        for (int k = 0; k < 8; k++) {
            int32_t x = ((b >> (7 - k)) & 1) ? 1 : -1;
            int32_t j = 8 - k;
            s1 += x;
            s2 += x * j;
            s3 += x * (j * (j + 1) / 2);
            s4 += x * (j * (j + 1) * (j + 2) / 6);
        }
        pdm_cic_s1[b] = (uint32_t)s1;
        pdm_cic_s2[b] = (uint32_t)s2;
        pdm_cic_s3[b] = (uint32_t)s3;
        pdm_cic_s4[b] = (uint32_t)s4;
    }
    pdm_cic_lut_ready = 1;
}
