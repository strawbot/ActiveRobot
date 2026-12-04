// Robot/io/stm_loader/ramload_host.h — controller side of the RAM mini-loader protocol (ramload_proto.h).
//
// Board independent and non-blocking, driven by the caller:
//   rlh_request()  build the request for the current step (call again to resend it); send it, then arm a
//                  timer of *timeout_ms that starts when the last byte has left the wire
//   rlh_rx()       feed every byte received; RLH_STEP = the step completed (call rlh_request for the next),
//                  RLH_DONE = everything finished, RLH_FAIL = gave up
//   rlh_timeout()  the timer fired with no valid reply: RLH_PENDING = resend (call rlh_request), RLH_FAIL = gave up
// Steps: PING, erase the pages the images cover, write each image in 256-byte pieces, CRC-32 of each
// image against the controller's copy, BOOT. Lost frames are retried; the node's WRITE is retry-safe.
#ifndef RAMLOAD_HOST_H
#define RAMLOAD_HOST_H

#include <stdbool.h>
#include <stdint.h>
#include "ramload_proto.h"

#define RLH_REQ_BUF (RL_MAX_PAYLOAD + 8U)

#ifndef RLH_RETRIES
#define RLH_RETRIES 8U
#endif
#ifndef RLH_ERASE_PAGES
#define RLH_ERASE_PAGES 8U // pages per ERASE command (2 KB each)
#endif

typedef struct {
    uint32_t addr;
    const uint8_t *data;
    uint32_t len;
} rlh_seg_t;

enum { RLH_PENDING = 0, RLH_STEP, RLH_DONE, RLH_FAIL };
enum { RLH_S_PING, RLH_S_ERASE, RLH_S_WRITE, RLH_S_CRC, RLH_S_BOOT, RLH_S_DONE, RLH_S_FAIL };

typedef struct {
    const rlh_seg_t *seg;
    uint8_t nseg;
    uint8_t state;
    uint8_t idx;       // segment (write / crc)
    uint32_t off;      // write offset in segment
    uint32_t page;     // next page to erase
    uint32_t npages;   // pages to erase in all
    uint8_t tries;
    uint8_t last_cmd;  // command of the request in flight
    uint8_t rx[RL_MAX_PAYLOAD + 8U];
    uint16_t rxn;
    uint8_t fail_cmd;  // the step that gave up (diagnostics)
    uint8_t fail_status; // node's status code, or 0xFF = no reply
    bool boot_acked;
    uint32_t retries_total;
} rlh_t;

void rlh_init(rlh_t *h, const rlh_seg_t *seg, uint8_t nseg);
void rlh_request(rlh_t *h, uint8_t *buf, uint16_t *len, uint32_t *timeout_ms);
int rlh_rx(rlh_t *h, uint8_t b);
int rlh_timeout(rlh_t *h);
uint32_t rlh_total(const rlh_t *h);   // data bytes to write
uint32_t rlh_written(const rlh_t *h); // data bytes acknowledged so far

#endif
