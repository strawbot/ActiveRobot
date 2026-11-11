/*
 * Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

// Hand-written in place of CMake's pico/version.h.in substitution — this
// board vendors pico-sdk as flat source (see Scripts/vendor notes in
// pico-sdk/README-ACTIVEROBOT.md), there is no CMake configure step. Pinned
// to the upstream tag the sources were pulled from (2.1.1).

#ifndef _PICO_VERSION_H
#define _PICO_VERSION_H

#define PICO_SDK_VERSION_MAJOR    2
#define PICO_SDK_VERSION_MINOR    1
#define PICO_SDK_VERSION_REVISION 1
#define PICO_SDK_VERSION_STRING   "2.1.1"

#endif
