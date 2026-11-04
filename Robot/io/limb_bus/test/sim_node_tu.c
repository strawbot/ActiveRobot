// The node copy of the limb_bus sources (bus + node dispatcher + update receiver).
#include "ren_node.h"
#define put_le32 busc_put_le32 // limb_bus.c and limb_bus_node.c each define a static one
#include "../limb_bus.c"
#undef put_le32
#define put_le32 nodec_put_le32
#include "../limb_bus_node.c"
#undef put_le32
#include "../limb_bus_update_receiver.c"
