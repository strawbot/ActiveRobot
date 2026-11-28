// Robot/storage/fs/fs_xfer.h — YMODEM-style (XMODEM-1K + CRC16) file
// transfer between Robot/storage/fs and a host terminal, over whichever
// byte-stream transport is already talking to the CLI (CDC, UART, ...).
//
// Board-agnostic: depends only on fs.h, TimbreOS's emitByte()/after(), and
// a raw-byte hook a board's transport shim must call instead of
// cli_transport_rx_byte() while a transfer is active (see
// fs_xfer_rx_active()/fs_xfer_rx_byte() below) -- the same "driver stays
// in the board, protocol stays in Robot/" split as every other Robot/
// module. A board wires this in with ~2 lines in its own
// cli_transport_*.c (see board-NanoRP2040/Board/cli_transport_cdc.c for
// the reference hookup) and two CLI words (fs_cli.c's fs_cli_send/
// fs_cli_receive).
//
// Protocol: single-file YMODEM. 1024-byte (STX) data blocks, CRC16/XMODEM
// (poly 0x1021, init 0), the standard YMODEM block-0 header carrying a
// filename + decimal size (the filename is informational only here --
// the CLI-supplied name always wins, see fs_xfer_receive_start), and a
// null-name end-of-batch block after EOT. This is the same wire format
// real terminal ymodem clients (TeraTerm, minicom/lrzsz, ...) already
// speak, so the host side needs no custom tooling: use the terminal's
// own "Send/Receive File (YMODEM)" action.
//
// Not verified against a real YMODEM client yet -- written to the
// standard protocol, but only build-tested so far. Expect to need at
// least one real-hardware round against an actual terminal.

#ifndef ROBOT_STORAGE_FS_XFER_H
#define ROBOT_STORAGE_FS_XFER_H

#include <stdint.h>
#include <stdbool.h>

// Arms this device as the YMODEM SENDER for `name` (must already exist in
// fs). Waits (passively, no retries needed -- the receiver drives
// initiation) for the host to start its own "Receive File" action, which
// sends the initial 'C'. Prints progress/errors via printers.h. Call
// `name`, THEN start the host's receive.
void fs_xfer_send_start(const char *name);

// Arms this device as the YMODEM RECEIVER, saving the incoming data as
// `name` in fs regardless of whatever filename the sender's own YMODEM
// header carries (simpler than reconciling the two, and the CLI command
// already says which name the caller wants). Sends 'C' itself, retried
// on a timeout, until the host's "Send File" action responds. Call
// `name`, THEN start the host's send.
void fs_xfer_receive_start(const char *name);

// True while a send or receive is in progress -- a board's transport
// shim checks this before handing a received byte to
// cli_transport_rx_byte(): if true, call fs_xfer_rx_byte() instead.
bool fs_xfer_rx_active(void);

// Feed one received byte into the active transfer's state machine.
// Undefined if fs_xfer_rx_active() is false.
void fs_xfer_rx_byte(uint8_t byte);

#endif // ROBOT_STORAGE_FS_XFER_H
