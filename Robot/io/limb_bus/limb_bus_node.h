// Robot/io/limb_bus/limb_bus_node.h — limb-bus node-side reply dispatch.
//
// The node role: every validated incoming frame is a request from the
// controller, and gets exactly one reply, built per SMA_Limb_Bus_Protocol.md
// SS4's reply payloads. Board-agnostic -- ported from the disposable bench
// substitute's build_reply() (limb_board/bench_bringup/sma_node_substitute/
// src/main.c), now shared so any real TimbreOS board can be a limb-bus node
// by calling limb_bus_init(&bus, &hw, true) + limb_bus_node_init(&bus).
//
// Mutually exclusive with the controller role (limb_bus_cli_ping()) on the
// same bus's frame_event -- tea.h's when()/never() is single-slot, so a bus is
// either a controller's or a node's, never both at once. A node has one bus.

#ifndef ROBOT_IO_LIMB_BUS_NODE_H
#define ROBOT_IO_LIMB_BUS_NODE_H

#include "limb_bus.h"

// limb_bus_node_init — call once, after limb_bus_init(b, hw, true).
// Registers the reply dispatcher on b's frame events; stays registered
// for the life of the program (a node is always listening).
void limb_bus_node_init(limb_bus_t *b);

#endif // ROBOT_IO_LIMB_BUS_NODE_H
