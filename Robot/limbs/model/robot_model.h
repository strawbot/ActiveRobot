// Robot/limbs/model/robot_model.h — which robot body this is.
//
// Describes the body for anything that wants to show or reason about it
// (the web page, telemetry); it does not drive hardware. Which muscles are
// fitted is the muscle module's own mask.
//
// Four models:
//   0  rect4  rectangular body, 4 limbs on the sides at the front and back
//   1  hex4   hexagonal body, 4 limbs (the front and rear axes)
//   2  hex6   hexagonal body, 6 limbs (adds the two side axes)
//   3  oct6   octagonal body, 6 limbs — the as-built hex_ctrl board
//             (board-NanoR4/PCB), which moved from a hexagon to an octagon
//             so every limb edge lands on a 0/45/90 multiple the autorouter
//             can route (see PCB/README.md). The front and rear octagon
//             edges carry no limb, same role as the hexagon's unused
//             middle-row vertices in rect4/hex4.
//
// Limb numbers are the muscle module's: rows front 1/2, middle 3/4, rear 5/6,
// odd on the left. The 4-limb models use 1, 2, 5, 6; hex6 and oct6 add 3 and 4.
//
// Body frame as in posture.h: x forward, y left. A limb's angle is the
// direction it points, in degrees from the forward axis, positive toward the
// left. Hexagon models (hex4, hex6, and rect4's borrowed angles): LF +30,
// RF -30, middle +/-90, LR +150, RR -150 — front/rear project 60 deg off the
// sideways axis, landing on the hexagon's own vertices. oct6: LF +45,
// RF -45, middle +/-90, LR +135, RR -135 — front/rear project 45 deg off the
// sideways axis instead, landing on the octagon's vertices and leaving a
// tighter 45 deg gap between adjacent limb rows (60 deg on the hexagon).
//
// The model is saved in the calibration file ("<code> body!").

#ifndef ROBOT_MODEL_H
#define ROBOT_MODEL_H

#include <stdint.h>
#include <stdbool.h>

typedef enum { BODY_RECT = 0, BODY_HEX = 1, BODY_OCT = 2 } body_shape_t;

#define ROBOT_MODELS  4U    // codes 0 .. 3, see above

typedef struct {
    uint8_t limb;        // 1-6
    int8_t  side;        // +1 left, -1 right
    uint8_t row;         // 0 front, 1 middle, 2 rear
    int16_t angle_deg;   // pointing direction, from forward, + toward left
    bool    mirror;      // rear limbs: the SHOULDER_FWD/BACK muscles swing it the opposite
                         // way (mounted mirror-image, as in gait.c), so FWD moves the foot backward
} robot_mount_t;

void robot_model_init(void);                    // registers the calibration; default rect4

uint8_t      robot_model_code(void);            // 0 .. ROBOT_MODELS-1
body_shape_t robot_model_shape(void);
uint8_t      robot_model_limbs(void);           // 4 or 6
uint8_t      robot_model_limb_mask(void);       // bit (limb-1), same convention as muscle.h
bool         robot_model_set(uint8_t code);     // false for an unknown code
const char  *robot_model_name(void);            // "rect4", "hex4", "hex6", "oct6"

// Mount of a limb in the current model; false if that limb is not part of it.
bool robot_model_mount(uint8_t limb, robot_mount_t *out);

// The same questions about any model code (for a response that must describe one model
// throughout, whatever happens to the current one meanwhile). Codes >= ROBOT_MODELS
// are treated as 0.
body_shape_t robot_model_shape_of(uint8_t code);
uint8_t      robot_model_limbs_of(uint8_t code);
const char  *robot_model_name_of(uint8_t code);
bool         robot_model_mount_of(uint8_t code, uint8_t limb, robot_mount_t *out);

void robot_model_show(void);

// CLI words
void robot_model_cli_show(void);   // ( -- )
void robot_model_cli_set(void);    // ( code -- )  0 rect4, 1 hex4, 2 hex6, 3 oct6

#endif // ROBOT_MODEL_H
