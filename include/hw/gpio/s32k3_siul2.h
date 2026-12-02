/*
 * S32K3 SIUL2 GPIO and external interrupt interface.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_GPIO_S32K3_SIUL2_H
#define HW_GPIO_S32K3_SIUL2_H

#include "hw/core/sysbus.h"

#define TYPE_S32K3_SIUL2 "s32k3-siul2"
OBJECT_DECLARE_SIMPLE_TYPE(S32K3SIUL2State, S32K3_SIUL2)

#define S32K3_SIUL2_NUM_PINS 324
#define S32K3_SIUL2_NUM_IRQS 4

#endif
