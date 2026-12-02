/*
 * S32K389 dual PFC and ERM register model.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "hw/misc/s32k389_flash.h"
#include "hw/core/irq.h"
#include "hw/core/resettable.h"
#include "qemu/log.h"
#include "qemu/module.h"

#define PFC_SIZE                 0x4000
#define PFC_REG_WORDS            (PFC_SIZE / sizeof(uint32_t))
#define PFC_PFCR0                0x000
#define PFC_PFCR4                0x010
#define PFC_PFAPR                0x014
#define PFC_PGM_PEADR_L          0x300
#define PFC_PGM_PEADR_P          0x304
#define PFC_PGM_XPEADR_L         0x308
#define PFC_PGM_XPEADR_P         0x30c
#define PFC_QEMU_ECC_ADDR        0xff0
#define PFC_QEMU_ECC_INJECT      0xff4
#define PFC_QEMU_ECC_SINGLE      BIT(0)
#define PFC_QEMU_ECC_MULTI       BIT(1)
#define PFC_QEMU_ECC_PORT1       BIT(8)

#define ERM_SIZE                 0x4000
#define ERM_REG_WORDS            (ERM_SIZE / sizeof(uint32_t))
#define ERM_CR0                  0x000
#define ERM_SR0                  0x010
#define ERM_EAR_BASE             0x100
#define ERM_CHANNEL_STRIDE       0x010
#define ERM_CHANNELS             24
#define ERM_CR_ENABLE_MASK       0xcccccccc

typedef struct S32K389PFCRegion {
    struct S32K389FlashState *flash;
    unsigned index;
} S32K389PFCRegion;

struct S32K389FlashState {
    SysBusDevice parent_obj;

    MemoryRegion pfc_mmio[4];
    MemoryRegion erm_mmio;
    qemu_irq irq[2];
    S32K389PFCRegion pfc_region[4];
    uint32_t pfc_regs[2][PFC_REG_WORDS];
    uint32_t pfc_ecc_address[2];
    uint32_t erm_regs[ERM_REG_WORDS];
};

static void s32k389_flash_update_irq(S32K389FlashState *s)
{
    bool single = false;
    bool multi = false;
    unsigned channel;

    for (channel = 0; channel < ERM_CHANNELS; channel++) {
        unsigned group = channel / 8;
        unsigned field = channel % 8;
        unsigned shift = 31 - 4 * field;
        uint32_t cr = s->erm_regs[(ERM_CR0 / 4) + group];
        uint32_t sr = s->erm_regs[(ERM_SR0 / 4) + group];

        single |= (cr & BIT(shift)) && (sr & BIT(shift));
        multi |= (cr & BIT(shift - 1)) && (sr & BIT(shift - 1));
    }

    qemu_set_irq(s->irq[0], single);
    qemu_set_irq(s->irq[1], multi);
}

static void s32k389_flash_report_ecc(S32K389FlashState *s, unsigned channel,
                                     uint32_t address, bool single)
{
    unsigned group = channel / 8;
    unsigned field = channel % 8;
    unsigned shift = 31 - 4 * field - (single ? 0 : 1);
    uint32_t status_offset = ERM_SR0 + group * sizeof(uint32_t);
    uint32_t status_index = status_offset / sizeof(uint32_t);
    uint32_t address_offset = ERM_EAR_BASE +
                              channel * ERM_CHANNEL_STRIDE;

    s->erm_regs[status_index] |= BIT(shift);
    s->erm_regs[address_offset / sizeof(uint32_t)] = address;
    if (single) {
        uint32_t count_offset = address_offset + 8;
        uint32_t *count = &s->erm_regs[count_offset / sizeof(uint32_t)];

        if (*count != UINT32_MAX) {
            (*count)++;
        }
    }

    s32k389_flash_update_irq(s);
}

static uint32_t s32k389_pfc_reset_value(hwaddr offset)
{
    if (offset <= 0x00c) {
        return 3;
    }
    if (offset == PFC_PFAPR) {
        return UINT32_MAX;
    }
    if (offset >= 0x340 && offset <= 0x350) {
        return UINT32_MAX;
    }
    if (offset == 0x358) {
        return 1;
    }
    if (offset >= 0x35c && offset <= 0x368) {
        return 0x0fffffff;
    }
    if (offset >= 0x3c0 && offset <= 0x45c) {
        return UINT32_MAX;
    }
    if (offset == 0x480) {
        return 0xff;
    }
    if (offset >= 0x484 && offset <= 0x4f0) {
        return UINT32_MAX;
    }
    return 0;
}

static bool s32k389_pfc_writable(hwaddr offset)
{
    if (offset <= PFC_PFAPR) {
        return true;
    }
    if (offset == PFC_PGM_PEADR_L || offset == PFC_PGM_XPEADR_L) {
        return true;
    }
    if ((offset >= 0x340 && offset <= 0x368) ||
        (offset >= 0x380 && offset <= 0x3a8)) {
        return true;
    }
    return false;
}

static uint64_t s32k389_pfc_read(void *opaque, hwaddr offset, unsigned size)
{
    S32K389PFCRegion *region = opaque;
    S32K389FlashState *s = region->flash;

    if (size != 4 || (offset & 3) || offset >= PFC_SIZE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k389.pfc%u: invalid read size %u at 0x%"
                      HWADDR_PRIx "\n", region->index, size, offset);
        return 0;
    }

    if (offset == PFC_QEMU_ECC_ADDR) {
        return s->pfc_ecc_address[region->index];
    }
    if (offset == PFC_QEMU_ECC_INJECT) {
        return 0;
    }
    if (offset == PFC_PGM_PEADR_P || offset == PFC_PGM_XPEADR_P) {
        return 0;
    }

    return s->pfc_regs[region->index][offset / sizeof(uint32_t)];
}

static void s32k389_pfc_write(void *opaque, hwaddr offset, uint64_t value,
                              unsigned size)
{
    S32K389PFCRegion *region = opaque;
    S32K389FlashState *s = region->flash;
    uint32_t data = value;

    if (size != 4 || (offset & 3) || offset >= PFC_SIZE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k389.pfc%u: invalid write size %u at 0x%"
                      HWADDR_PRIx "\n", region->index, size, offset);
        return;
    }

    if (offset == PFC_QEMU_ECC_ADDR) {
        s->pfc_ecc_address[region->index] = data;
        return;
    }
    if (offset == PFC_QEMU_ECC_INJECT) {
        unsigned error_type = data & (PFC_QEMU_ECC_SINGLE |
                                      PFC_QEMU_ECC_MULTI);
        unsigned channel = 17 + region->index * 2 +
                           !!(data & PFC_QEMU_ECC_PORT1);

        if ((data & ~(PFC_QEMU_ECC_SINGLE | PFC_QEMU_ECC_MULTI |
                      PFC_QEMU_ECC_PORT1)) ||
            (error_type != PFC_QEMU_ECC_SINGLE &&
             error_type != PFC_QEMU_ECC_MULTI)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "s32k389.pfc%u: invalid QEMU ECC injection "
                          "value 0x%08x\n", region->index, data);
            return;
        }
        qemu_log_mask(LOG_UNIMP,
                      "s32k389.pfc%u: reporting simulated %s-bit ECC "
                      "event at physical address 0x%08x\n",
                      region->index,
                      error_type == PFC_QEMU_ECC_SINGLE ? "single" : "multi",
                      s->pfc_ecc_address[region->index]);
        s32k389_flash_report_ecc(s, channel,
                                 s->pfc_ecc_address[region->index],
                                 error_type == PFC_QEMU_ECC_SINGLE);
        return;
    }

    if (offset <= 0x00c) {
        s->pfc_regs[region->index][offset / sizeof(uint32_t)] =
            data & 0x33;
        return;
    }
    if (offset == PFC_PFCR4) {
        s->pfc_regs[region->index][offset / sizeof(uint32_t)] =
            data & 0x8f;
        return;
    }
    if (s32k389_pfc_writable(offset)) {
        s->pfc_regs[region->index][offset / sizeof(uint32_t)] = data;
    }
}

static const MemoryRegionOps s32k389_pfc_ops = {
    .read = s32k389_pfc_read,
    .write = s32k389_pfc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static uint64_t s32k389_erm_read(void *opaque, hwaddr offset, unsigned size)
{
    S32K389FlashState *s = opaque;

    if (size != 4 || (offset & 3) || offset >= ERM_SIZE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k389.erm: invalid read size %u at 0x%"
                      HWADDR_PRIx "\n", size, offset);
        return 0;
    }
    return s->erm_regs[offset / sizeof(uint32_t)];
}

static void s32k389_erm_write(void *opaque, hwaddr offset, uint64_t value,
                              unsigned size)
{
    S32K389FlashState *s = opaque;
    uint32_t data = value;

    if (size != 4 || (offset & 3) || offset >= ERM_SIZE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k389.erm: invalid write size %u at 0x%"
                      HWADDR_PRIx "\n", size, offset);
        return;
    }

    if (offset <= ERM_CR0 + 8) {
        s->erm_regs[offset / sizeof(uint32_t)] = data & ERM_CR_ENABLE_MASK;
    } else if (offset >= ERM_SR0 && offset <= ERM_SR0 + 8) {
        s->erm_regs[offset / sizeof(uint32_t)] &= ~data;
    } else if (offset >= ERM_EAR_BASE && offset < 0x260 &&
               (offset & 0xf) == 8) {
        s->erm_regs[offset / sizeof(uint32_t)] = data;
    }

    s32k389_flash_update_irq(s);
}

static const MemoryRegionOps s32k389_erm_ops = {
    .read = s32k389_erm_read,
    .write = s32k389_erm_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void s32k389_flash_reset_hold(Object *obj, ResetType type)
{
    S32K389FlashState *s = S32K389_FLASH(obj);
    unsigned controller, offset;

    memset(s->pfc_regs, 0, sizeof(s->pfc_regs));
    memset(s->pfc_ecc_address, 0, sizeof(s->pfc_ecc_address));
    memset(s->erm_regs, 0, sizeof(s->erm_regs));

    for (controller = 0; controller < 2; controller++) {
        for (offset = 0; offset <= 0x4f0; offset += sizeof(uint32_t)) {
            s->pfc_regs[controller][offset / sizeof(uint32_t)] =
                s32k389_pfc_reset_value(offset);
        }
    }
    s32k389_flash_update_irq(s);
}

static void s32k389_flash_init(Object *obj)
{
    S32K389FlashState *s = S32K389_FLASH(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    static const unsigned pfc_index[] = { 0, 1, 0, 1 };
    static const char * const pfc_names[] = {
        "s32k389.pfc0", "s32k389.pfc1",
        "s32k389.pfc0_alt", "s32k389.pfc1_alt",
    };
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(pfc_index); i++) {
        s->pfc_region[i].flash = s;
        s->pfc_region[i].index = pfc_index[i];
        memory_region_init_io(&s->pfc_mmio[i], obj, &s32k389_pfc_ops,
                              &s->pfc_region[i], pfc_names[i], PFC_SIZE);
        sysbus_init_mmio(sbd, &s->pfc_mmio[i]);
    }
    memory_region_init_io(&s->erm_mmio, obj, &s32k389_erm_ops, s,
                          "s32k389.erm", ERM_SIZE);
    sysbus_init_mmio(sbd, &s->erm_mmio);
    sysbus_init_irq(sbd, &s->irq[0]);
    sysbus_init_irq(sbd, &s->irq[1]);
}

static void s32k389_flash_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "S32K389 program flash controllers and error reporter";
    rc->phases.hold = s32k389_flash_reset_hold;
}

static const TypeInfo s32k389_flash_info = {
    .name = TYPE_S32K389_FLASH,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(S32K389FlashState),
    .instance_init = s32k389_flash_init,
    .class_init = s32k389_flash_class_init,
};

static void s32k389_flash_register_types(void)
{
    type_register_static(&s32k389_flash_info);
}

type_init(s32k389_flash_register_types)
