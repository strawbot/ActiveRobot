#include "tea.h"
#include "cli.h"

#include "cli_transport.h"

static const cli_transport_hw_t *active_hw;
static const cli_transport_hw_t *default_hw;    // the first transport to claim: the one to fall back to

static void cli_transport_emit(void) {
    if (active_hw) active_hw->emit();
}

void cli_transport_claim(const cli_transport_hw_t *hw) {
    if (!default_hw) default_hw = hw;
    active_hw = hw;
    when(EmitEvent, cli_transport_emit);
}

bool cli_transport_is_active(const cli_transport_hw_t *hw) {
    return active_hw == hw;
}

void cli_transport_release(const cli_transport_hw_t *hw) {
    if (active_hw != hw || !default_hw || default_hw == hw) return;
    active_hw = default_hw;
    autoEchoOff();
    active_hw->emit();          // pending output goes out through the transport that is back in charge
}

void cli_transport_rx_byte(const cli_transport_hw_t *hw, uint8_t byte) {
    cli_transport_claim(hw);
    autoEchoOff();
    keyIn((Byte) byte);
}

const char *cli_transport_active_name(void) {
    return active_hw ? active_hw->name : "none";
}
