/*
 * Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

// Hand-written in place of CMake's generated pico/config_autogen.h (which
// normally just resolves PICO_BOARD to a boards/<name>.h include, plus
// whatever PICO_CONFIG_HEADER_FILES/PICO_SDK_<PLATFORM>_CONFIG_INCLUDE_FILES
// the build adds) — this board has exactly one target, so the board header
// is selected here directly instead of through a CMake variable.

#ifndef _PICO_CONFIG_AUTOGEN_H
#define _PICO_CONFIG_AUTOGEN_H

#include "boards/arduino_nano_rp2040_connect.h"

#endif
