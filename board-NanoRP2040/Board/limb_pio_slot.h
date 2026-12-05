// Board/limb_pio_slot.h — the instruction words of limb_pio_uart's transmit bit slot (32 PIO cycles) for a
// rising-edge hold-back of d cycles. One definition, used by the driver (to patch the loaded program) and by
// Scripts/limb_pio_sim.py (compiled against the vendored pio_instructions.h, so the simulator checks the very
// words the chip runs).
//
// Slot layout, program indices LPS_TX_BIT .. LPS_HOLD+7 (o = the program's load offset):
//   14 tx_bit   out y,1                       y = this bit; x = previous bit
//   15 hold     d=0: jmp 16; else jmp !x,18   previous bit 0 -> the late path (a rise: hold it back); d=1: jmp !x,19
//   16 now      mov pins,y [dn]               the bit appears at cycle 2
//   17          jmp 21 [e]
//   18 late1    nop [k1]                      the late path: nop, nop, then the bit appears at cycle 2+d
//   19 late2    nop [k2]
//   20          mov pins,y
//   21 tail     mov x,y [a]                   previous bit = this bit
//   22          jmp !osre 14 [b]              next bit of this byte (the tail delays a+b pad the slot to 32 cycles)
// Every path through the slot takes exactly 32 cycles: the tail pad is A = 27-d (26 for d=0), the nominal path
// adds d-1 of filler (dn+e) and the late path d-2 of nops (k1+k2). Each delay field holds at most 15.

#ifndef BOARD_LIMB_PIO_SLOT_H
#define BOARD_LIMB_PIO_SLOT_H

#include <stdint.h>
#include "hardware/pio_instructions.h"

#define LPS_CLK_PER_BIT 32U
#define LPS_ADV_MAX 26U // the most a slot can hold a rising edge back and still leave the high pulse 6 cycles
#define LPS_TX_BIT 14U
#define LPS_HOLD 15U
#define LPS_WORDS 8U // LPS_HOLD .. LPS_HOLD+7

static inline void lps_words(unsigned d, unsigned o, uint16_t w[LPS_WORDS]) {
#define LPS_SS(v) pio_encode_sideset(1, (v))
#define LPS_DL(n) pio_encode_delay(n)
    unsigned A = d != 0U ? 27U - d : 26U; // tail pad
    unsigned a = A > 15U ? 15U : A, b = A - a;
    unsigned nf = 26U - A; // nominal-path filler
    unsigned dn = nf > 15U ? 15U : nf, e = nf - dn;
    unsigned k = d >= 2U ? d - 2U : 0U; // late-path nops
    unsigned k1 = k > 15U ? 15U : k, k2 = k - k1;
    w[0] = (uint16_t)((d == 0U ? pio_encode_jmp(o + 16U) : pio_encode_jmp_not_x(o + (d == 1U ? 19U : 18U))) | LPS_SS(1));
    w[1] = (uint16_t)(pio_encode_mov(pio_pins, pio_y) | LPS_DL(dn) | LPS_SS(1));
    w[2] = (uint16_t)(pio_encode_jmp(o + 21U) | LPS_DL(e) | LPS_SS(1));
    w[3] = (uint16_t)(pio_encode_nop() | LPS_DL(k1) | LPS_SS(1));
    w[4] = (uint16_t)(pio_encode_nop() | LPS_DL(k2) | LPS_SS(1));
    w[5] = (uint16_t)(pio_encode_mov(pio_pins, pio_y) | LPS_SS(1));
    w[6] = (uint16_t)(pio_encode_mov(pio_x, pio_y) | LPS_DL(a) | LPS_SS(1));
    w[7] = (uint16_t)(pio_encode_jmp_not_osre(o + LPS_TX_BIT) | LPS_DL(b) | LPS_SS(1));
#undef LPS_SS
#undef LPS_DL
}

#endif // BOARD_LIMB_PIO_SLOT_H
