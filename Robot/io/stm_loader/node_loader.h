// Robot/io/stm_loader/node_loader.h — load an image into a limb node's STM32 over the limb bus.
//
// Drives the node's ROM loader (blind, paced: stm_loader) and, for the two-stage load, the RAM
// mini-loader it starts (acknowledged, CRC-checked frames: ramload_host). Everything here is
// board independent; the board supplies the UART (node_loader_hw_t) and the images
// (node_loader_image_t). The node is put in its loader first (its `loader` CLI word, or nBOOT0=0
// and a reset), then the words below run in the background: cooperative, nothing blocks.
//
// Words (bind them in the board's word list): ldr-go, ldr2-go, ldr-commit, ldr-ramtest, ldr-sync,
// ldr-baud, ldr-status. See limb_board/bench_bringup/BRINGUP_PLAN.md for the measurements behind
// the paced waits and the 19200 baud of the ROM-loader session.
#ifndef NODE_LOADER_H
#define NODE_LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tea.h" // vector

// What the board's UART must provide. The UART is the limb bus UART: 8N1 at the bus baud in normal
// mode, whatever the board's front end needs (bleed, receiver gating) done as for the bus.
typedef struct {
    // Reopen the UART for the ROM loader: even parity, 8 data bits, the loader-session baud, receiver off.
    // false if it cannot (a send in flight).
    bool (*loader_begin)(void);
    // Reopen the UART in normal bus mode (8N1, bus baud; receiver on as the bus does).
    void (*loader_end)(void);
    // Loader-session baud for the next loader_begin (bench override, `ldr-baud`).
    void (*loader_set_baud)(uint32_t baud);
    // Queue bytes for transmission; *tx_complete is fired (an action is scheduled) once they have left the wire.
    // The buffer stays valid until then.
    void (*send)(const uint8_t *buf, size_t len);
    vector *tx_complete; // the board's Event (vector[1]); this module when()s / never()s it per send
    // Deliver every received byte to hook instead of limb_bus (NULL restores limb_bus). Called from an action.
    void (*set_rx_hook)(void (*hook)(uint8_t));
} node_loader_hw_t;

// The node's images. stub: boot-check stub for 0x08000000; app: patched app for 0x08001800;
// ram: the RAM mini-loader (board-NucleoG431/ramload) for the two-stage load. Any may be NULL/0
// if not needed by the words used.
typedef struct {
    const uint8_t *stub; uint32_t stub_len;
    const uint8_t *app;  uint32_t app_len;
    const uint8_t *ram;  uint32_t ram_len;
} node_loader_image_t;

void node_loader_bind_hw(const node_loader_hw_t *hw);
void node_loader_bind_image(const node_loader_image_t *img);

void node_loader_cli_go(void);      // ldr-go ( -- ) blind, paced load of stub + app, ends with the option-byte commit
void node_loader_cli_go2(void);     // ldr2-go ( -- ) two-stage: RAM mini-loader via the ROM loader, then acknowledged CRC-checked frames
void node_loader_cli_commit(void);  // ldr-commit ( -- ) sync + the option-byte write only (retry of a failed final step)
void node_loader_cli_ramtest(void); // ldr-ramtest ( -- ) bench: the commit block goes to node RAM 0x20005000 instead (read back over SWD)
void node_loader_cli_sync(void);    // ldr-sync ( -- ) bench: only the 0x7F autobaud bytes
void node_loader_cli_baud(void);    // ldr-baud ( n -- ) loader-session baud for the next run (bench)
void node_loader_cli_status(void);  // ldr-status ( -- ) run count, last duration, image sizes

#endif // NODE_LOADER_H
