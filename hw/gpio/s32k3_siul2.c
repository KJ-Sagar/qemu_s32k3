/*
 * S32K3 SIUL2 GPIO and external interrupt model.
 *
 * GPIO configuration is provided for S32K389's 324 pads. EIRQ input muxes
 * implement all five pad alternatives from the S32K389 IOMUX table.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "hw/gpio/s32k3_siul2.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qom/object.h"

#define SIUL2_SIZE             0x2000
#define SIUL2_DISR0            0x010
#define SIUL2_DIRER0           0x018
#define SIUL2_DIRSR0           0x020
#define SIUL2_IREER0           0x028
#define SIUL2_IFEER0           0x030
#define SIUL2_IFER0            0x038
#define SIUL2_MIDR1            0x200
#define SIUL2_MIDR2            0x204
#define SIUL2_MSCR_BASE        0x240
#define SIUL2_IMCR_BASE        0xa40
#define SIUL2_IMCR_COUNT       560
#define SIUL2_GPDO_BASE        0x1300
#define SIUL2_GPDI_BASE        0x1500
#define SIUL2_PGPDO_BASE       0x1700
#define SIUL2_PGPDI_BASE       0x1740
#define SIUL2_MPGPDO_BASE      0x1780
#define SIUL2_EIRQ_IMCR_BASE   528
#define SIUL2_EIRQ_COUNT       32

#define MSCR_SSS_MASK          0x0f
#define MSCR_IBE               BIT(19)
#define MSCR_OBE               BIT(21)

struct S32K3SIUL2State {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq[S32K3_SIUL2_NUM_IRQS];
    qemu_irq gpio_out[S32K3_SIUL2_NUM_PINS];
    uint32_t mscr[S32K3_SIUL2_NUM_PINS];
    uint32_t imcr[SIUL2_IMCR_COUNT];
    uint8_t gpio_out_value[S32K3_SIUL2_NUM_PINS];
    uint8_t gpio_in[S32K3_SIUL2_NUM_PINS];
    uint32_t disr;
    uint32_t direr;
    uint32_t dirsr;
    uint32_t ireer;
    uint32_t ifeer;
    uint32_t ifer;
    uint32_t num_pins;      /* 232 on S32K388, 324 on S32K389 */
};

/*
 * EIRQ mux alternatives, ordered by IMCR selection value 1 through 5.
 * Values are GPIO indices from the S32K389 IOMUX workbook; -1 is an
 * unconnected alternative.
 */
static const int16_t eirq_pads[SIUL2_EIRQ_COUNT][5] = {
    { 0, 18, 64, 128, 160 }, { 1, 19, 65, 129, 161 },
    { 2, 20, 66, 130, 162 }, { 3, 21, 67, 131, 163 },
    { 4, 16, 68, 132, 164 }, { 5, -1, 69, 133, 165 },
    { 6, 28, 70, 134, 166 }, { 7, 30, 71, 136, 167 },
    { 32, 53, 96, 137, 192 }, { 33, 54, 97, 138, 193 },
    { 34, 55, 98, 139, 194 }, { 35, 56, 99, 140, 195 },
    { 36, 57, 100, -1, 196 }, { 37, 58, 101, 142, 197 },
    { 40, 60, 102, 143, 198 }, { 41, 63, 103, 144, 199 },
    { 8, 72, 84, 168, 224 }, { 9, 73, 85, 169, 225 },
    { 10, 74, 87, 170, 226 }, { 11, 75, 88, 171, 227 },
    { 12, 76, 89, 172, 228 }, { 13, 77, 90, 173, 229 },
    { 14, 78, 91, 174, 230 }, { 15, 79, 93, 175, 231 },
    { 42, 104, 113, 200, 232 }, { 43, 105, 116, 201, 233 },
    { 44, 106, 117, 202, 234 }, { 45, 107, 118, 203, 235 },
    { 46, 108, 119, 204, 236 }, { 47, 109, 120, 205, 221 },
    { 48, 123, 110, 206, 222 }, { 49, 111, 124, 207, 223 },
};

static bool s32k3_siul2_gpio_output(S32K3SIUL2State *s, unsigned pin)
{
    return (s->mscr[pin] & (MSCR_OBE | MSCR_SSS_MASK)) == MSCR_OBE;
}

static bool s32k3_siul2_gpio_input(S32K3SIUL2State *s, unsigned pin)
{
    return (s->mscr[pin] & (MSCR_IBE | MSCR_SSS_MASK)) == MSCR_IBE;
}

static bool s32k3_siul2_pin_value(S32K3SIUL2State *s, unsigned pin)
{
    if (s32k3_siul2_gpio_output(s, pin)) {
        return s->gpio_out_value[pin];
    }
    return s->gpio_in[pin];
}

/*
 * Pads absent from both chips' IOMUX tables (S32K388_IOMUX/S32K389_IOMUX
 * workbooks): GPIO indices 24, 25, 38, 39 and 141.  Pads at or above the
 * "num-pins" property do not exist on the selected chip.
 */
static bool s32k3_siul2_pad_present(const S32K3SIUL2State *s, unsigned pin)
{
    return pin < s->num_pins && pin != 24 && pin != 25 &&
           pin != 38 && pin != 39 && pin != 141;
}

static void s32k3_siul2_update_irq(S32K3SIUL2State *s)
{
    unsigned group;

    for (group = 0; group < S32K3_SIUL2_NUM_IRQS; group++) {
        uint32_t mask = 0xffu << (group * 8);
        bool level = (s->disr & s->direr & ~s->dirsr & mask) != 0;

        qemu_set_irq(s->irq[group], level);
    }
}

static void s32k3_siul2_gpio_set(void *opaque, int pin, int level)
{
    S32K3SIUL2State *s = opaque;
    bool old_level, new_level;
    unsigned eirq, mode;

    if (pin < 0 || !s32k3_siul2_pad_present(s, pin)) {
        return;
    }

    old_level = s32k3_siul2_pin_value(s, pin);
    s->gpio_in[pin] = !!level;
    new_level = s32k3_siul2_pin_value(s, pin);

    for (eirq = 0; eirq < SIUL2_EIRQ_COUNT; eirq++) {
        uint32_t bit = BIT(eirq);
        int muxed_pin;

        mode = s->imcr[SIUL2_EIRQ_IMCR_BASE + eirq] & 0x1f;
        if (mode == 0 || mode > G_N_ELEMENTS(eirq_pads[0])) {
            continue;
        }
        muxed_pin = eirq_pads[eirq][mode - 1];
        if (muxed_pin != pin || old_level == new_level ||
            !s32k3_siul2_gpio_input(s, pin)) {
            continue;
        }
        if ((new_level && (s->ireer & bit)) ||
            (!new_level && (s->ifeer & bit))) {
            s->disr |= bit;
        }
    }

    if (s32k3_siul2_gpio_output(s, pin)) {
        qemu_set_irq(s->gpio_out[pin], s32k3_siul2_pin_value(s, pin));
    }
    s32k3_siul2_update_irq(s);
}

static void s32k3_siul2_update_pin(S32K3SIUL2State *s, unsigned pin)
{
    qemu_set_irq(s->gpio_out[pin], s32k3_siul2_gpio_output(s, pin) ?
                 s32k3_siul2_pin_value(s, pin) : 0);
}

static uint16_t s32k3_siul2_get_parallel(S32K3SIUL2State *s, unsigned port)
{
    uint16_t value = 0;
    unsigned bit;

    for (bit = 0; bit < 16; bit++) {
        unsigned pin = port * 16 + (15 - bit);

        if (pin < S32K3_SIUL2_NUM_PINS &&
            s32k3_siul2_gpio_input(s, pin) &&
            s32k3_siul2_pin_value(s, pin)) {
            value |= BIT(bit);
        }
    }
    return value;
}

static uint16_t s32k3_siul2_get_output_port(S32K3SIUL2State *s,
                                            unsigned port)
{
    uint16_t value = 0;
    unsigned bit;

    for (bit = 0; bit < 16; bit++) {
        unsigned pin = port * 16 + (15 - bit);

        if (pin < S32K3_SIUL2_NUM_PINS && s->gpio_out_value[pin]) {
            value |= BIT(bit);
        }
    }
    return value;
}

static void s32k3_siul2_set_output_port(S32K3SIUL2State *s, unsigned port,
                                       uint16_t value, uint16_t mask)
{
    unsigned bit, pin;

    for (bit = 0; bit < 16; bit++) {
        if (!(mask & BIT(bit))) {
            continue;
        }
        pin = port * 16 + (15 - bit);
        if (!s32k3_siul2_pad_present(s, pin)) {
            continue;
        }
        s->gpio_out_value[pin] = !!(value & BIT(bit));
        s32k3_siul2_update_pin(s, pin);
    }
}

static bool s32k3_siul2_gpio_offset_to_pin(const S32K3SIUL2State *s,
                                          hwaddr offset, hwaddr base,
                                          unsigned *pin)
{
    unsigned index;

    if (offset < base || offset >= base + 0x144) {
        return false;
    }
    index = offset - base;
    *pin = index ^ 3;
    return s32k3_siul2_pad_present(s, *pin);
}

static bool s32k3_siul2_pgpdo_offset(hwaddr offset, unsigned *port,
                                    unsigned *lane)
{
    if (offset < SIUL2_PGPDO_BASE || offset >= SIUL2_PGPDO_BASE + 40) {
        return false;
    }
    *lane = offset & 1;
    *port = ((offset & ~1u) - SIUL2_PGPDO_BASE) / 2 ^ 1;
    return *port < S32K3_SIUL2_NUM_PINS / 16;
}

static bool s32k3_siul2_pgpdi_offset(hwaddr offset, unsigned *port,
                                   unsigned *lane)
{
    if (offset < SIUL2_PGPDI_BASE || offset >= SIUL2_PGPDI_BASE + 40) {
        return false;
    }
    *lane = offset & 1;
    *port = ((offset & ~1u) - SIUL2_PGPDI_BASE) / 2 ^ 1;
    return *port < S32K3_SIUL2_NUM_PINS / 16;
}

static uint64_t s32k3_siul2_read(void *opaque, hwaddr offset, unsigned size)
{
    S32K3SIUL2State *s = opaque;
    uint64_t value = 0;
    unsigned i;

    if (offset >= SIUL2_MSCR_BASE &&
        offset < SIUL2_MSCR_BASE + s->num_pins * 4 &&
        size == 4 && !(offset & 3)) {
        return s->mscr[(offset - SIUL2_MSCR_BASE) / 4];
    }
    if (offset >= SIUL2_IMCR_BASE &&
        offset < SIUL2_IMCR_BASE + SIUL2_IMCR_COUNT * 4 &&
        size == 4 && !(offset & 3)) {
        return s->imcr[(offset - SIUL2_IMCR_BASE) / 4];
    }
    if (offset >= SIUL2_MPGPDO_BASE &&
        offset < SIUL2_MPGPDO_BASE + 20 * 4 && size == 4 &&
        !(offset & 3)) {
        return 0;
    }

    if ((offset >= SIUL2_MIDR1 && offset < SIUL2_MIDR1 + 8) ||
        (offset >= SIUL2_DISR0 && offset < SIUL2_DISR0 + 4) ||
        (offset >= SIUL2_DIRER0 && offset < SIUL2_DIRER0 + 4) ||
        (offset >= SIUL2_DIRSR0 && offset < SIUL2_DIRSR0 + 4) ||
        (offset >= SIUL2_IREER0 && offset < SIUL2_IREER0 + 4) ||
        (offset >= SIUL2_IFEER0 && offset < SIUL2_IFEER0 + 4) ||
        (offset >= SIUL2_IFER0 && offset < SIUL2_IFER0 + 4)) {
        hwaddr reg = offset & ~3;
        uint32_t reg_value = 0;

        switch (reg) {
        case SIUL2_MIDR1:
        case SIUL2_MIDR2:
            reg_value = 1;
            break;
        case SIUL2_DISR0:
            reg_value = s->disr;
            break;
        case SIUL2_DIRER0:
            reg_value = s->direr;
            break;
        case SIUL2_DIRSR0:
            reg_value = s->dirsr;
            break;
        case SIUL2_IREER0:
            reg_value = s->ireer;
            break;
        case SIUL2_IFEER0:
            reg_value = s->ifeer;
            break;
        case SIUL2_IFER0:
            reg_value = s->ifer;
            break;
        }
        return (reg_value >> ((offset & 3) * 8)) &
               (size == 4 ? UINT32_MAX : (BIT(size * 8) - 1));
    }

    for (i = 0; i < size; i++) {
        unsigned port, lane;
        unsigned pin;
        hwaddr byte_offset = offset + i;

        if (s32k3_siul2_pgpdo_offset(byte_offset, &port, &lane)) {
            uint16_t port_value = s32k3_siul2_get_output_port(s, port);
            value |= ((port_value >> (lane * 8)) & 0xff) << (i * 8);
        } else if (s32k3_siul2_pgpdi_offset(byte_offset, &port, &lane)) {
            uint16_t port_value = s32k3_siul2_get_parallel(s, port);
            value |= ((port_value >> (lane * 8)) & 0xff) << (i * 8);
        } else if (s32k3_siul2_gpio_offset_to_pin(s, byte_offset,
                                                 SIUL2_GPDO_BASE, &pin)) {
            value |= s->gpio_out_value[pin] << (i * 8);
        } else if (s32k3_siul2_gpio_offset_to_pin(s, byte_offset,
                                                 SIUL2_GPDI_BASE, &pin)) {
            value |= (s32k3_siul2_gpio_input(s, pin) &&
                      s32k3_siul2_pin_value(s, pin)) << (i * 8);
        }
    }
    return value;
}

static void s32k3_siul2_write(void *opaque, hwaddr offset, uint64_t value,
                             unsigned size)
{
    S32K3SIUL2State *s = opaque;
    unsigned pin, i;

    if (offset >= SIUL2_MSCR_BASE &&
        offset < SIUL2_MSCR_BASE + s->num_pins * 4 &&
        size == 4 && !(offset & 3)) {
        pin = (offset - SIUL2_MSCR_BASE) / 4;
        if (!s32k3_siul2_pad_present(s, pin)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "s32k3.siul2: MSCR write to absent pad %u\n", pin);
            return;
        }
        s->mscr[pin] = value & (MSCR_SSS_MASK | MSCR_IBE | MSCR_OBE |
                                BIT(17) | BIT(16) | BIT(14) | BIT(13) |
                                BIT(11));
        s32k3_siul2_update_pin(s, pin);
        return;
    }
    if (offset >= SIUL2_IMCR_BASE &&
        offset < SIUL2_IMCR_BASE + SIUL2_IMCR_COUNT * 4 &&
        size == 4 && !(offset & 3)) {
        s->imcr[(offset - SIUL2_IMCR_BASE) / 4] = value & 0x1f;
        return;
    }

    if (offset >= SIUL2_MPGPDO_BASE &&
        offset < SIUL2_MPGPDO_BASE + 20 * 4 && size == 4 &&
        !(offset & 3)) {
        unsigned port = (offset - SIUL2_MPGPDO_BASE) / 4;
        uint16_t mask = value >> 16;

        s32k3_siul2_set_output_port(s, port, value, mask);
        return;
    }

    if ((offset >= SIUL2_DISR0 && offset < SIUL2_DISR0 + 4) ||
        (offset >= SIUL2_DIRER0 && offset < SIUL2_DIRER0 + 4) ||
        (offset >= SIUL2_DIRSR0 && offset < SIUL2_DIRSR0 + 4) ||
        (offset >= SIUL2_IREER0 && offset < SIUL2_IREER0 + 4) ||
        (offset >= SIUL2_IFEER0 && offset < SIUL2_IFEER0 + 4) ||
        (offset >= SIUL2_IFER0 && offset < SIUL2_IFER0 + 4)) {
        hwaddr reg = offset & ~3;
        unsigned shift = (offset & 3) * 8;
        uint32_t mask = size == 4 ? UINT32_MAX : (BIT(size * 8) - 1);
        uint32_t shifted_value = (uint32_t)value << shift;
        uint32_t shifted_mask = mask << shift;

        switch (reg) {
        case SIUL2_DISR0:
            s->disr &= ~(shifted_value & shifted_mask);
            s32k3_siul2_update_irq(s);
            return;
        case SIUL2_DIRER0:
            s->direr = (s->direr & ~shifted_mask) |
                       (shifted_value & shifted_mask);
            s32k3_siul2_update_irq(s);
            return;
        case SIUL2_DIRSR0:
            s->dirsr = (s->dirsr & ~shifted_mask) |
                       (shifted_value & shifted_mask);
            s32k3_siul2_update_irq(s);
            return;
        case SIUL2_IREER0:
            s->ireer = (s->ireer & ~shifted_mask) |
                        (shifted_value & shifted_mask);
            return;
        case SIUL2_IFEER0:
            s->ifeer = (s->ifeer & ~shifted_mask) |
                        (shifted_value & shifted_mask);
            return;
        case SIUL2_IFER0:
            s->ifer = (s->ifer & ~shifted_mask) |
                      (shifted_value & shifted_mask);
            return;
        }
    }

    for (i = 0; i < size; i++) {
        unsigned port, lane;
        hwaddr byte_offset = offset + i;
        uint8_t byte = value >> (i * 8);

        if (s32k3_siul2_pgpdo_offset(byte_offset, &port, &lane)) {
            uint16_t lane_mask = 0xffu << (lane * 8);
            uint16_t port_value = s32k3_siul2_get_output_port(s, port);
            port_value = (port_value & ~lane_mask) |
                         ((uint16_t)byte << (lane * 8));
            s32k3_siul2_set_output_port(s, port, port_value, lane_mask);
        } else if (s32k3_siul2_gpio_offset_to_pin(s, byte_offset,
                                                 SIUL2_GPDO_BASE, &pin)) {
            if (byte & 1) {
                s->gpio_out_value[pin] = 1;
            } else {
                s->gpio_out_value[pin] = 0;
            }
            s32k3_siul2_update_pin(s, pin);
        }
    }
}

static const MemoryRegionOps s32k3_siul2_ops = {
    .read = s32k3_siul2_read,
    .write = s32k3_siul2_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
};

static void s32k3_siul2_reset_hold(Object *obj, ResetType type)
{
    S32K3SIUL2State *s = S32K3_SIUL2(obj);
    unsigned pin;

    memset(s->mscr, 0, sizeof(s->mscr));
    memset(s->imcr, 0, sizeof(s->imcr));
    memset(s->gpio_out_value, 0, sizeof(s->gpio_out_value));
    memset(s->gpio_in, 0, sizeof(s->gpio_in));
    s->disr = 0;
    s->direr = 0;
    s->dirsr = 0;
    s->ireer = 0;
    s->ifeer = 0;
    s->ifer = 0;
    for (pin = 0; pin < S32K3_SIUL2_NUM_PINS; pin++) {
        qemu_set_irq(s->gpio_out[pin], 0);
    }
    s32k3_siul2_update_irq(s);
}

static const Property s32k3_siul2_props[] = {
    DEFINE_PROP_UINT32("num-pins", S32K3SIUL2State, num_pins,
                       S32K3_SIUL2_NUM_PINS),
};

static void s32k3_siul2_realize(DeviceState *dev, Error **errp)
{
    S32K3SIUL2State *s = S32K3_SIUL2(dev);

    if (s->num_pins == 0 || s->num_pins > S32K3_SIUL2_NUM_PINS) {
        error_setg(errp, "s32k3-siul2: num-pins must be 1..%d",
                   S32K3_SIUL2_NUM_PINS);
        return;
    }

    qdev_init_gpio_in_named(dev, s32k3_siul2_gpio_set, "gpio-in",
                            S32K3_SIUL2_NUM_PINS);
    qdev_init_gpio_out_named(dev, s->gpio_out, "gpio-out",
                             S32K3_SIUL2_NUM_PINS);
}

static void s32k3_siul2_init(Object *obj)
{
    S32K3SIUL2State *s = S32K3_SIUL2(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    unsigned i;

    memory_region_init_io(&s->mmio, obj, &s32k3_siul2_ops, s,
                          TYPE_S32K3_SIUL2, SIUL2_SIZE);
    sysbus_init_mmio(sbd, &s->mmio);
    for (i = 0; i < S32K3_SIUL2_NUM_IRQS; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
    }
}

static void s32k3_siul2_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = s32k3_siul2_realize;
    device_class_set_props(dc, s32k3_siul2_props);
    dc->desc = "S32K3 SIUL2 GPIO and external interrupt controller";
    rc->phases.hold = s32k3_siul2_reset_hold;
}

static const TypeInfo s32k3_siul2_info = {
    .name = TYPE_S32K3_SIUL2,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(S32K3SIUL2State),
    .instance_init = s32k3_siul2_init,
    .class_init = s32k3_siul2_class_init,
};

static void s32k3_siul2_register_types(void)
{
    type_register_static(&s32k3_siul2_info);
}

type_init(s32k3_siul2_register_types)
