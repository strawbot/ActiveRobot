// Bench "fake controller" for the limb-bus protocol-only checkpoint
// (BRINGUP_PLAN.md Stage 3, step 1) -- sends a canned PING frame to the
// substitute node over a direct 3.3V logic wire (no current-sink/divider/
// comparator stage), validates the reply's CRC and payload.
//
// Serial1 (D0 RX / D1 TX, per this board's Arduino-core variant) carries
// the limb link; Serial is the native USB-CDC port for pass/fail output.
// D11/D12 are NOT used here -- on this variant they aren't a UART pin pair
// (SPI MOSI/SCK in Arduino terms; also already claimed by the real
// firmware's 74HC595 port-power driver), and D11 in particular conflicts
// with architecture SS15.4's listed limb-UART assignment -- see
// BRINGUP_PLAN.md's "Voltage dependencies" sibling section for context on
// doc-vs-hardware drift like this.

#include <Arduino.h>

// Same CRC-8/SMBUS as limb_board/bench_bringup/sma_node_substitute/src/limb_frame.c
// (poly 0x07, init 0x00, no reflection) -- verified there against the
// protocol's own check value, crc8("123456789") == 0xF4.
static uint8_t crc8(const uint8_t *data, size_t len) {
    uint8_t crc = 0;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

// TYPE=PING(0x01), FRAME_CNT=0, no payload, CRC8 -- computed once by hand
// and left as a literal so this file has no runtime dependency on the
// node-side limb_frame.c.
static const uint8_t kPingFrame[3] = {0x01, 0x00, 0x15};

static uint32_t ok = 0, fail = 0;

void setup() {
    Serial.begin(115200);
    Serial1.begin(250000); // architecture SS2/SS15.1 downstream rate
}

void loop() {
    while (Serial1.available()) {
        Serial1.read(); // drop anything stale before this round
    }
    Serial1.write(kPingFrame, sizeof(kPingFrame));

    // Expected reply: TYPE(0x01) FRAME_CNT(0x00) health(0x00) fault(0x00)
    // fw(0x01) CRC8 -- 6 bytes, per sma_node_substitute's build_reply().
    uint8_t rep[6];
    size_t got = 0;
    uint32_t start = millis();
    while (got < sizeof(rep) && (millis() - start) < 50) {
        if (Serial1.available()) {
            rep[got++] = (uint8_t)Serial1.read();
        }
    }

    bool pass = false;
    if (got == sizeof(rep)) {
        uint8_t crc = crc8(rep, sizeof(rep) - 1);
        pass = (crc == rep[5]) && (rep[0] == 0x01) && (rep[1] == 0x00) &&
               (rep[2] == 0x00) && (rep[3] == 0x00) && (rep[4] == 0x01);
    }
    if (pass) {
        ok++;
    } else {
        fail++;
    }

    Serial.print("ok=");
    Serial.print(ok);
    Serial.print(" fail=");
    Serial.print(fail);
    Serial.print(" got=");
    Serial.println(got);

    delay(200);
}
