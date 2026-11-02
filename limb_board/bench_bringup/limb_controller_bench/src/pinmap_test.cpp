// Bench-only 4-pin connection-map test: drives one of this board's D0/D1
// pins (the other stays an input and gets reported) while the host
// correlates against the Nucleo's own two pins via SWD register pokes.
// Separate build from main.cpp's PING test (platformio.ini's `pinmap`
// env) -- not meant to coexist with it.
//
// Serial commands (single char over the USB-CDC "Serial" port):
//   'p' -- passive: D0, D1 both INPUT, just report levels
//   '0' -- drive D0 (toggle every ~1s), D1 stays INPUT and gets reported
//   '1' -- drive D1 (toggle every ~1s), D0 stays INPUT and gets reported

#include <Arduino.h>

static char mode = 'p';
static bool drive_level = false;
static uint32_t last_toggle = 0;
static uint32_t last_print = 0;

static void apply_mode(char m) {
    mode = m;
    drive_level = false;
    last_toggle = millis();
    if (mode == '0') {
        pinMode(D1, INPUT);
        pinMode(D0, OUTPUT);
        digitalWrite(D0, LOW);
    } else if (mode == '1') {
        pinMode(D0, INPUT);
        pinMode(D1, OUTPUT);
        digitalWrite(D1, LOW);
    } else {
        pinMode(D0, INPUT);
        pinMode(D1, INPUT);
    }
}

void setup() {
    Serial.begin(115200);
    apply_mode('p');
}

void loop() {
    if (Serial.available()) {
        apply_mode((char)Serial.read());
    }

    if ((mode == '0' || mode == '1') && millis() - last_toggle >= 1000) {
        last_toggle = millis();
        drive_level = !drive_level;
        digitalWrite(mode == '0' ? D0 : D1, drive_level ? HIGH : LOW);
    }

    if (millis() - last_print >= 200) {
        last_print = millis();
        Serial.print("mode=");
        Serial.print(mode);
        Serial.print(" D0=");
        Serial.print(mode == '0' ? (drive_level ? "OUT:1" : "OUT:0")
                                  : (digitalRead(D0) ? "IN:1" : "IN:0"));
        Serial.print(" D1=");
        Serial.println(mode == '1' ? (drive_level ? "OUT:1" : "OUT:0")
                                    : (digitalRead(D1) ? "IN:1" : "IN:0"));
    }
}
