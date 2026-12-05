// Board/limb_sense.h — bench: look at the bus waveform through the front end's SENSE_OUT (the current-sense op-amp
// output, wired to A0 = GPIO26 = ADC0) while bus 0 sends a 0x55 burst. The bleed is on while TRANSMIT_IN is high and
// its current follows the bus voltage, so SENSE_OUT shows the bus as a (slow) copy of the real waveform.
#ifndef BOARD_LIMB_SENSE_H
#define BOARD_LIMB_SENSE_H

// CLI word limb-sense: capture ~4 ms of ADC0 at 500 kS/s, send eight 0x55 bytes on bus 0 0.3 ms in, print the burst's
// levels and the mean low and high pulse widths (and the low width as a fraction of the nominal bit). Blocks the CLI
// for the capture; not for use during bus traffic.
void limb_sense_cli(void);

#endif // BOARD_LIMB_SENSE_H
