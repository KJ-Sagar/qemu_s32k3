/*
 * S32K389 evaluation-board user controls.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_GPIO_S32K389_USER_IO_H
#define HW_GPIO_S32K389_USER_IO_H

#include "hw/core/sysbus.h"

#define TYPE_S32K389_USER_IO "s32k389-user-io"
OBJECT_DECLARE_SIMPLE_TYPE(S32K389UserIOState, S32K389_USER_IO)

#define S32K389_USER_BUTTONS 2
#define S32K389_USER_LEDS    6

/* QEMU panel wiring; these pad assignments are provisional, not schematic-
 * verified physical-board pin numbers. */
#define S32K389_USER_BUTTON0_PAD 0
#define S32K389_USER_BUTTON1_PAD 1
#define S32K389_USER_LED0_PAD    2

#endif
