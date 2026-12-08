/*
 * S32K389 evaluation-board buttons and RGB LEDs.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "hw/gpio/s32k389_user_io.h"
#include "hw/core/resettable.h"
#include "hw/core/irq.h"
#include "qemu/module.h"

struct S32K389UserIOState {
    SysBusDevice parent_obj;

    qemu_irq button_out[S32K389_USER_BUTTONS];
    qemu_irq led_out[S32K389_USER_LEDS];
    bool button[S32K389_USER_BUTTONS];
    bool led[S32K389_USER_LEDS];
};

static void s32k389_user_io_set_button(void *opaque, int button, int level)
{
    S32K389UserIOState *s = opaque;

    if (button < 0 || button >= S32K389_USER_BUTTONS) {
        return;
    }

    s->button[button] = !!level;
    qemu_set_irq(s->button_out[button], s->button[button]);
}

static void s32k389_user_io_set_led(void *opaque, int led, int level)
{
    S32K389UserIOState *s = opaque;

    if (led < 0 || led >= S32K389_USER_LEDS) {
        return;
    }

    s->led[led] = !!level;
    qemu_set_irq(s->led_out[led], s->led[led]);
}

static void s32k389_user_io_reset_hold(Object *obj, ResetType type)
{
    S32K389UserIOState *s = S32K389_USER_IO(obj);
    unsigned i;

    memset(s->button, 0, sizeof(s->button));
    memset(s->led, 0, sizeof(s->led));
    for (i = 0; i < S32K389_USER_BUTTONS; i++) {
        qemu_set_irq(s->button_out[i], 0);
    }
    for (i = 0; i < S32K389_USER_LEDS; i++) {
        qemu_set_irq(s->led_out[i], 0);
    }
}

static void s32k389_user_io_realize(DeviceState *dev, Error **errp)
{
    S32K389UserIOState *s = S32K389_USER_IO(dev);

    qdev_init_gpio_in_named(dev, s32k389_user_io_set_button,
                            "button", S32K389_USER_BUTTONS);
    qdev_init_gpio_out_named(dev, s->button_out, "button-out",
                             S32K389_USER_BUTTONS);
    qdev_init_gpio_in_named(dev, s32k389_user_io_set_led,
                            "led-in", S32K389_USER_LEDS);
    qdev_init_gpio_out_named(dev, s->led_out, "led",
                             S32K389_USER_LEDS);
}

static void s32k389_user_io_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = s32k389_user_io_realize;
    dc->desc = "S32K389 evaluation-board buttons and RGB LEDs";
    rc->phases.hold = s32k389_user_io_reset_hold;
}

static const TypeInfo s32k389_user_io_info = {
    .name = TYPE_S32K389_USER_IO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(S32K389UserIOState),
    .class_init = s32k389_user_io_class_init,
};

static void s32k389_user_io_register_types(void)
{
    type_register_static(&s32k389_user_io_info);
}

type_init(s32k389_user_io_register_types)
