// Board/limb_sense.c — see limb_sense.h. Register-level ADC (pico-sdk's hardware_adc is not vendored): ADC0 free
// running at 500 kS/s into a buffer by DMA, a 0x55 burst started 0.3 ms into the capture, the runs of "bus high" and
// "bus low" counted afterwards. One sample is 2 us, so a single pulse is only known to +-2 us; the mean over the
// ~40 low and ~40 high pulses of the burst is good to a fraction of that because the burst is not locked to the ADC.

#include "limb_sense.h"
#include "limb_pio_uart.h"

#if LIMB_PIO_BUSES > 0

#include <stdint.h>

#include "printers.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/resets.h"
#include "hardware/structs/adc.h"
#include "hardware/structs/timer.h"
#include "hardware/timer.h"

#define SENSE_GPIO 26U // A0, ADC0
#define SAMPLES 2048U  // 4.1 ms at 500 kS/s
#define LEAD_US 300U   // burst starts this far into the capture (baseline first)
#define SKIP 8U        // first samples after the ADC starts are discarded

static uint16_t buf[SAMPLES];
static const uint8_t pat[8] = { 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 };

static void adc_up(void) {
    unreset_block_mask_wait_blocking(RESETS_RESET_ADC_BITS);
    gpio_set_function(SENSE_GPIO, GPIO_FUNC_NULL);
    gpio_disable_pulls(SENSE_GPIO);
    gpio_set_input_enabled(SENSE_GPIO, false);
    adc_hw->cs = ADC_CS_EN_BITS;
    while (!(adc_hw->cs & ADC_CS_READY_BITS)) {}
}

static void print_x10(uint32_t v) { // v in tenths
    printDec0(v / 10U);
    print(".");
    printDec0(v % 10U);
}

void limb_sense_cli(void) {
    if (limb_pio_uart_bus(0) == NULL) { print("limb-sense: no bus 0\n"); return; }
    if (limb_pio_uart_busy(0)) { print("limb-sense: bus 0 busy\n"); return; }
    adc_up();
    int ch = dma_claim_unused_channel(false);
    if (ch < 0) { print("limb-sense: no free DMA channel\n"); return; }

    // ADC FIFO -> buffer, paced by the ADC.
    while (adc_hw->fcs & ADC_FCS_EMPTY_BITS) { break; }
    while (!(adc_hw->fcs & ADC_FCS_EMPTY_BITS)) { (void)adc_hw->fifo; }
    adc_hw->fcs = ADC_FCS_EN_BITS | ADC_FCS_DREQ_EN_BITS | (1U << ADC_FCS_THRESH_LSB);
    adc_hw->div = 0; // as fast as it goes: 96 clocks of the 48 MHz ADC clock per sample
    dma_channel_config c = dma_channel_get_default_config((uint)ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, DREQ_ADC);
    dma_channel_configure((uint)ch, &c, buf, &adc_hw->fifo, SAMPLES, true);
    adc_hw->cs = ADC_CS_EN_BITS | ADC_CS_START_MANY_BITS; // channel 0

    uint32_t t0 = timer_time_us_32(timer_hw);
    while ((uint32_t)(timer_time_us_32(timer_hw) - t0) < LEAD_US) {}
    limb_pio_uart_send(0, pat, sizeof pat);
    while (dma_channel_is_busy((uint)ch) && (uint32_t)(timer_time_us_32(timer_hw) - t0) < 20000U) {}
    bool done = !dma_channel_is_busy((uint)ch);
    adc_hw->cs = ADC_CS_EN_BITS; // stop
    dma_channel_abort((uint)ch);
    dma_channel_unclaim((uint)ch);
    if (!done) { print("limb-sense: capture timed out\n"); return; }

    // Levels: 5th and 95th percentile through a 256-bin histogram (16 counts a bin).
    static uint16_t hist[256];
    for (unsigned i = 0; i < 256U; i++) { hist[i] = 0; }
    for (unsigned i = SKIP; i < SAMPLES; i++) { hist[buf[i] >> 4]++; }
    uint32_t n = SAMPLES - SKIP, acc = 0, lo = 0, hi = 255;
    bool got_lo = false;
    for (unsigned b = 0; b < 256U; b++) {
        acc += hist[b];
        if (!got_lo && acc * 20U >= n) { lo = b; got_lo = true; }
        if (acc * 20U >= n * 19U) { hi = b; break; }
    }
    uint32_t lo_c = lo * 16U + 8U, hi_c = hi * 16U + 8U;
    if (hi_c < lo_c + 40U) {
        print("limb-sense: no swing (lo "); printDec0(lo_c); print(", hi "); printDec0(hi_c); print(" counts); is TRANSMIT_IN reaching the bleed?\n");
        return;
    }
    uint32_t th_hi = lo_c + (hi_c - lo_c) * 6U / 10U, th_lo = lo_c + (hi_c - lo_c) * 4U / 10U;

    // Runs with a Schmitt trigger: baseline low, the high before the first bit, then the burst, then the tail.
    enum { MAXR = 400 };
    static uint16_t run[MAXR];
    uint32_t nr = 0, len = 0;
    bool st = false;
    for (unsigned i = SKIP; i < SAMPLES; i++) {
        bool ns = st ? (buf[i] > th_lo) : (buf[i] >= th_hi);
        if (ns != st) {
            if (nr < MAXR) { run[nr++] = (uint16_t)len; }
            len = 0;
            st = ns;
        }
        len++;
    }
    // run[0] baseline low, run[1] the high up to the start bit, ... the last two are the stop bit and the tail.
    if (nr < 8U) { print("limb-sense: too few pulses ("); printDec0(nr); print(")\n"); return; }
    uint32_t sl = 0, sh = 0, nl = 0, nh = 0;
    for (uint32_t i = 2; i + 2U < nr; i++) {
        if (i & 1U) { sh += run[i]; nh++; } else { sl += run[i]; nl++; } // even index: low (run[0] is low)
    }
    if (nl == 0U || nh == 0U) { print("limb-sense: no complete pulses\n"); return; }
    uint32_t low_x10 = sl * 20U / nl, high_x10 = sh * 20U / nh; // us x10 (2 us a sample)
    uint32_t baud = limb_pio_uart_baud(0);
    print("limb-sense: levels lo ");
    printDec0(lo_c);
    print(" hi ");
    printDec0(hi_c);
    print(" counts; ");
    printDec0(nl);
    print(" low / ");
    printDec0(nh);
    print(" high pulses; mean low ");
    print_x10(low_x10);
    print(" us, high ");
    print_x10(high_x10);
    print(" us; low/bit ");
    uint32_t bit_x10 = baud ? 10000000U / baud : 1U; // us x10
    printDec0(low_x10 * 100U / bit_x10);
    print("% at ");
    printDec0(baud);
    print(" baud\n");
}

#else

void limb_sense_cli(void) { print("limb-sense: this build has no limb buses\n"); }

#endif
