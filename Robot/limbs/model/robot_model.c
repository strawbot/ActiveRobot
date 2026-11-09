// Robot/limbs/model/robot_model.c — see robot_model.h.

#include "robot_model.h"
#include "calib.h"
#include "cli.h"
#include "printers.h"

static const robot_mount_t mounts_hex[6] = {
    { 1, +1, 0,   30, false },   // LF
    { 2, -1, 0,  -30, false },   // RF
    { 3, +1, 1,   90, false },   // left middle (assumed mounted like the front pair)
    { 4, -1, 1,  -90, false },   // right middle
    { 5, +1, 2,  150, true  },   // LR
    { 6, -1, 2, -150, true  },   // RR
};

// hex_ctrl rev 2 (PCB/README.md): the body moved from a hexagon to an
// octagon so every limb edge lands on a 0/45/90 multiple, leaving a 45 deg
// gap between adjacent limb rows (60 deg on the hexagon above).
static const robot_mount_t mounts_oct[6] = {
    { 1, +1, 0,   45, false },   // LF
    { 2, -1, 0,  -45, false },   // RF
    { 3, +1, 1,   90, false },   // left middle
    { 4, -1, 1,  -90, false },   // right middle
    { 5, +1, 2,  135, true  },   // LR
    { 6, -1, 2, -135, true  },   // RR
};

static const struct {
    const char  *name;
    body_shape_t shape;
    uint8_t      mask;
    const robot_mount_t *mounts;
} models[ROBOT_MODELS] = {
    { "rect4", BODY_RECT, 0x33, mounts_hex },   // limbs 1, 2, 5, 6; angles borrowed from the hexagon
    { "hex4",  BODY_HEX,  0x33, mounts_hex },
    { "hex6",  BODY_HEX,  0x3F, mounts_hex },
    { "oct6",  BODY_OCT,  0x3F, mounts_oct },
};

static uint8_t model_code;

static int32_t code_get(void) { return model_code; }

void robot_model_init(void) {
    calib_register("body!", code_get);
}

static uint8_t known(uint8_t code) { return code < ROBOT_MODELS ? code : 0; }

uint8_t      robot_model_code(void)       { return model_code; }
body_shape_t robot_model_shape_of(uint8_t c) { return models[known(c)].shape; }
const char  *robot_model_name_of(uint8_t c)  { return models[known(c)].name; }
uint8_t      robot_model_limbs_of(uint8_t c) { return (models[known(c)].mask & 0x0C) ? 6 : 4; }

body_shape_t robot_model_shape(void)      { return robot_model_shape_of(model_code); }
const char  *robot_model_name(void)       { return robot_model_name_of(model_code); }
uint8_t      robot_model_limbs(void)      { return robot_model_limbs_of(model_code); }
uint8_t      robot_model_limb_mask(void)  { return models[model_code].mask; }

bool robot_model_set(uint8_t code) {
    if (code >= ROBOT_MODELS) return false;
    model_code = code;
    return true;
}

bool robot_model_mount_of(uint8_t code, uint8_t limb, robot_mount_t *out) {
    if (limb < 1 || limb > 6) return false;
    code = known(code);
    if (!(models[code].mask & (1U << (limb - 1)))) return false;
    *out = models[code].mounts[limb - 1];
    return true;
}

bool robot_model_mount(uint8_t limb, robot_mount_t *out) {
    return robot_model_mount_of(model_code, limb, out);
}

static const char *shape_name(body_shape_t s) {
    switch (s) {
        case BODY_HEX: return "hexagon";
        case BODY_OCT: return "octagon";
        default:       return "rectangle";
    }
}

void robot_model_show(void) {
    print("body "); printDec(model_code); print(" = "); print(robot_model_name());
    print(": "); print(shape_name(robot_model_shape()));
    print(", "); printDec(robot_model_limbs()); print(" limbs"); printCr();
}

void robot_model_cli_show(void) { robot_model_show(); }

void robot_model_cli_set(void) {   // ( code -- )  also saved by calib_save
    Integer c = (Integer)ret();
    if (c < 0 || !robot_model_set((uint8_t)c)) {
        print("body!: 0 rect4, 1 hex4, 2 hex6, 3 oct6"); printCr();
    }
}   // silent on success: calib_load runs this at boot; `body` shows the result
