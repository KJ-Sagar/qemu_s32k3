/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "system/memory.h"
#include "system/address-spaces.h"
#include "system/system.h"
#include "hw/core/qdev.h"
#include "hw/core/sysbus.h"
#include "hw/arm/s32k388.h"
#include "hw/char/s32k3_uart.h"
#include "hw/net/s32k3_flexcan.h"
#include "hw/char/s32k3_flexio_uart.h"
#include "hw/ssi/s32k3_lpspi.h"
#include "hw/i2c/s32k3_lpi2c.h"
#include "hw/watchdog/s32k3_swt.h"
#include "hw/misc/s32k3_crc.h"
#include "hw/misc/s32k3_sysregs.h"
#include "hw/gpio/s32k3_siul2.h"
#include "hw/misc/s32k389_flash.h"
#include "hw/adc/s32k3_adc.h"
#include "hw/timer/s32k3_emios.h"
#include "hw/dma/s32k3_edma.h"
#include "hw/ssi/s32k3_qspi.h"
#include "hw/audio/s32k3_sai.h"
#include "hw/arm/boot.h"
#include "hw/core/loader.h"
#include "target/arm/cpu.h"
#include "qemu/bswap.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/qdev-properties.h"
#include "monitor/qdev.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/clock.h"
#include "hw/misc/unimp.h"
#include "qemu/units.h"
#include "semihosting/semihost.h"
#include "migration/vmstate.h"
#include "hw/core/irq.h"
#include <stdio.h>
#include <time.h>

static void (*const s32k388_swt_trigger_link_anchor)(uint32_t, Error **)
    __attribute__((used)) =
    s32k3_swt_trigger;

/*
 * Generic stub for the FIRC (0x402D0000), FXOSC (0x402D4000) and MC_CGM
 * (0x402D8000) ranges.  This is NOT a model of those clock modules: a plain
 * read/write array so clock-setup code does not fault, with the status
 * window firmware polls reading as all-ones.  The real MC_ME lives at
 * 0x402DC000 (RM 46.7.1) and is modelled by s32k3-sysregs.
 */
static bool s32k388_clkgen_is_status(hwaddr offset)
{
    return offset >= 0x110 && offset < 0x120;
}

static uint64_t s32k388_clkgen_read(void *opaque, hwaddr offset, unsigned size)
{
    S32K388State *s = opaque;

    if (size != 4 || offset + size > S32K3_CLKGEN_STUB_SIZE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k388.clkgen_stub: invalid read size %u "
                      "@0x%" HWADDR_PRIx "\n", size, offset);
        return 0;
    }
    if (s32k388_clkgen_is_status(offset)) {
        return UINT32_MAX;
    }
    return s->clkgen_regs[offset >> 2];
}

static void s32k388_clkgen_write(void *opaque, hwaddr offset,
                                 uint64_t value, unsigned size)
{
    S32K388State *s = opaque;

    if (size != 4 || offset + size > S32K3_CLKGEN_STUB_SIZE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k388.clkgen_stub: invalid write size %u "
                      "@0x%" HWADDR_PRIx ", value 0x%" PRIx64 "\n",
                      size, offset, value);
        return;
    }
    s->clkgen_regs[offset >> 2] = value;
}

static const MemoryRegionOps s32k388_clkgen_ops = {
    .read = s32k388_clkgen_read,
    .write = s32k388_clkgen_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/* Instantiate one s32k3-sysregs block (MSCM/MC_RGM/DCM/RTC/SXOSC/MC_ME/...). */
static DeviceState *s32k388_new_sysregs(unsigned module, hwaddr base,
                                        DeviceState *rgm, uint32_t cpxcfg2)
{
    DeviceState *dev = qdev_new(TYPE_S32K3_SYSREGS);

    qdev_prop_set_uint32(dev, "module", module);
    qdev_prop_set_uint32(dev, "cpxcfg2", cpxcfg2);
    if (rgm) {
        object_property_set_link(OBJECT(dev), "rgm", OBJECT(rgm),
                                 &error_abort);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, base, 1);
    return dev;
}

static void s32k388_init_system_blocks(S32K388State *s, ARMv7MState *armv7m)
{
    DeviceState *rgm, *rtc;

    /* MSCM CPxCFG2: DTCMSZ=9 (128 KB), ITCMSZ=8 (64 KB) */
    s->mscm_dev = s32k388_new_sysregs(S32K3_SYSREGS_MSCM, S32K3_MSCM_BASE,
                                      NULL, 0x09080000);
    rgm = s32k388_new_sysregs(S32K3_SYSREGS_MC_RGM, S32K3_MC_RGM_BASE,
                              NULL, 0);
    s->rgm_dev = rgm;
    s32k388_new_sysregs(S32K3_SYSREGS_DCM, S32K3_DCM_BASE, NULL, 0);
    s32k388_new_sysregs(S32K3_SYSREGS_SXOSC, S32K3_SXOSC_BASE, NULL, 0);
    s32k388_new_sysregs(S32K3_SYSREGS_MC_ME, S32K3_MC_ME_BASE_ADDR, rgm, 0);
    s32k388_new_sysregs(S32K3_SYSREGS_CONFIG_GPR, S32K3_CONFIG_GPR_BASE_ADDR,
                        NULL, 0);
    s32k388_new_sysregs(S32K3_SYSREGS_STCU2, S32K3_STCU2_BASE_ADDR, NULL, 0);
    rtc = s32k388_new_sysregs(S32K3_SYSREGS_RTC, S32K3_RTC_BASE, NULL, 0);
    sysbus_connect_irq(SYS_BUS_DEVICE(rtc), 0,
                       qdev_get_gpio_in(DEVICE(armv7m), S32K3_RTC_IRQ));

    memory_region_init_io(&s->clkgen_stub, NULL, &s32k388_clkgen_ops, s,
                          "s32k388.clkgen_stub", S32K3_CLKGEN_STUB_SIZE);
    memory_region_add_subregion_overlap(get_system_memory(),
                                        S32K3_CLKGEN_STUB_BASE,
                                        &s->clkgen_stub, 1);
}

static const hwaddr s32k3_lpuart_bases[S32K3_NUM_LPUART] = {
    S32K3_LPUART0_BASE,
    S32K3_LPUART1_BASE,
    S32K3_LPUART2_BASE,
    S32K3_LPUART3_BASE,
    S32K3_LPUART4_BASE,
    S32K3_LPUART5_BASE,
    S32K3_LPUART6_BASE,
    S32K3_LPUART7_BASE,
    S32K3_LPUART8_BASE,
    S32K3_LPUART9_BASE,
    S32K3_LPUART10_BASE,
    S32K3_LPUART11_BASE,
    S32K3_LPUART12_BASE,
    S32K3_LPUART13_BASE,
    S32K3_LPUART14_BASE,
    S32K3_LPUART15_BASE,
};


static bool s32k388_realize_sysbus_device(DeviceState *dev,
                                           ARMv7MState *armv7m,
                                           hwaddr base, int irq,
                                           const char *peripheral_name)
{
    Error *local_err = NULL;

    if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &local_err)) {
        error_reportf_err(local_err, "Failed to realize %s: ", peripheral_name);
        return false;
    }

    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, base, 1);
    if (irq >= 0) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0,
                           qdev_get_gpio_in(DEVICE(armv7m), irq));
    }

    return true;
}

static void s32k388_init_siul2(S32K388State *s, ARMv7MState *armv7m)
{
    DeviceState *dev = qdev_new(TYPE_S32K3_SIUL2);
    unsigned i;

    qdev_set_id(dev, g_strdup("siul2"), &error_fatal);
    /* S32K388_IOMUX workbook: GPIO indices 0..236 exist (232 pads). */
    qdev_prop_set_uint32(dev, "num-pins", 237);
    s->siul2 = dev;
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, S32K3_SIUL2_BASE, 1);
    /* SIUL IRQ0..3 are NVIC 53..56 on S32K388 (interrupt map workbook). */
    for (i = 0; i < S32K3_SIUL2_NUM_IRQS; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), i,
                           qdev_get_gpio_in(DEVICE(armv7m),
                                            S32K3_SIUL2_IRQ0 + i));
    }
}

/*
 * S32K388 has a single program-flash controller (PFC0 at 0x40268000/
 * 0x4026C000) and ERM0; PFC1 (0x40068000) is Reserved, so it is left
 * unmapped.  The model is shared with S32K389.
 */
static void s32k388_init_flash_ctrl(S32K388State *s, ARMv7MState *armv7m)
{
    DeviceState *dev = qdev_new(TYPE_S32K389_FLASH);

    qdev_set_id(dev, g_strdup("flash"), &error_fatal);
    s->flash_ctrl = dev;
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, S32K389_PFC0_BASE, 1);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 2, S32K389_PFC0_ALT_BASE, 1);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 4, S32K389_ERM0_BASE, 1);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0,
                       qdev_get_gpio_in(DEVICE(armv7m), S32K389_ERM_SINGLE_IRQ));
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 1,
                       qdev_get_gpio_in(DEVICE(armv7m), S32K389_ERM_MULTI_IRQ));
}

static void s32k388_init_flexcan(S32K388State *s, ARMv7MState *armv7m) {
    static const hwaddr flexcan_bases[S32K388_CAN_COUNT] = {
        S32K3_FLEXCAN0_BASE,
        S32K3_FLEXCAN1_BASE,
        S32K3_FLEXCAN2_BASE,
        S32K3_FLEXCAN3_BASE,
        S32K3_FLEXCAN4_BASE,
        S32K3_FLEXCAN5_BASE,
        S32K3_FLEXCAN6_BASE,
        S32K3_FLEXCAN7_BASE,
    };
    static const int flexcan_mb_irq[S32K388_CAN_COUNT] = {
        S32K3_FLEXCAN0_MB_IRQ,
        S32K3_FLEXCAN1_MB_IRQ,
        S32K3_FLEXCAN2_MB_IRQ,
        S32K3_FLEXCAN3_MB_IRQ,
        S32K3_FLEXCAN4_MB_IRQ,
        S32K3_FLEXCAN5_MB_IRQ,
        S32K3_FLEXCAN6_MB_IRQ,
        S32K3_FLEXCAN7_MB_IRQ,
    };
    /*
     * {MB line 32, MB line 64, bus-off/error group} IRQs per instance, from
     * S32K3xx_interrupt_map.xlsx (S32K388 column).  MB line 0 is
     * flexcan_mb_irq[]; -1 = line does not exist on that instance.
     */
    static const int flexcan_extra_irq[S32K388_CAN_COUNT][3] = {
        { 111, 112, 109 }, { 115, 129, 113 }, { 118, 130, 116 },
        { 131, -1, 119 }, { 132, -1, 121 }, { 133, -1, 123 },
        { 134, -1, 125 }, { 135, -1, 127 },
    };
    static const uint32_t flexcan_instance[S32K388_CAN_COUNT] = {
        0, 1, 2, 3, 4, 5, 6, 7
    };
    Error *local_err = NULL;

    qemu_log_mask(CPU_LOG_INT, "Initializing FlexCAN instances\n");

    for (int i = 0; i < S32K388_CAN_COUNT; i++) {
        DeviceState *dev = qdev_new(TYPE_S32K3X8_FLEXCAN);
        s->flexcan[i] = dev;
        qdev_set_id(dev, g_strdup_printf("flexcan%d", i), &error_fatal);

        qdev_prop_set_uint32(dev, "can-instance", flexcan_instance[i]);
        if (s->canbus[i]) {
            object_property_set_link(OBJECT(dev), "canbus", OBJECT(s->canbus[i]), &error_abort);
        }

        if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &local_err)) {
            error_reportf_err(local_err, "Failed to realize FlexCAN instance %u: ", flexcan_instance[i]);
            return;
        }

        sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, flexcan_bases[i], 1);
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, qdev_get_gpio_in(DEVICE(armv7m), flexcan_mb_irq[i]));
        for (int l = 0; l < 3; l++) {
            if (flexcan_extra_irq[i][l] >= 0) {
                sysbus_connect_irq(SYS_BUS_DEVICE(dev), 1 + l,
                                   qdev_get_gpio_in(DEVICE(armv7m),
                                                    flexcan_extra_irq[i][l]));
            }
        }
    }

    qemu_log_mask(CPU_LOG_INT, "FlexCAN instances initialized\n");
}

static void s32k388_init_lpspi(S32K388State *s, ARMv7MState *armv7m)
{
    static const hwaddr bases[S32K388_NUM_LPSPI] = {
        S32K3_LPSPI0_BASE, S32K3_LPSPI1_BASE, S32K3_LPSPI2_BASE,
        S32K3_LPSPI3_BASE, S32K3_LPSPI4_BASE, S32K3_LPSPI5_BASE,
    };
    static const int irqs[S32K388_NUM_LPSPI] = {
        S32K3_LPSPI0_IRQ, S32K3_LPSPI1_IRQ, S32K3_LPSPI2_IRQ,
        S32K3_LPSPI3_IRQ, S32K3_LPSPI4_IRQ, S32K3_LPSPI5_IRQ,
    };

    for (int i = 0; i < S32K388_NUM_LPSPI; i++) {
        DeviceState *dev = qdev_new(TYPE_S32K3_LPSPI);

        s->lpspi[i] = dev;
        qdev_prop_set_uint32(dev, "lpspi-id", i);
        if (!s32k388_realize_sysbus_device(dev, armv7m, bases[i], irqs[i],
                                            "LPSPI")) {
            return;
        }
    }
}

static void s32k388_init_lpi2c(S32K388State *s, ARMv7MState *armv7m)
{
    static const hwaddr bases[S32K388_NUM_LPI2C] = {
        S32K3_LPI2C0_BASE, S32K3_LPI2C1_BASE,
    };
    static const int irqs[S32K388_NUM_LPI2C] = {
        S32K3_LPI2C0_IRQ, S32K3_LPI2C1_IRQ,
    };

    for (int i = 0; i < S32K388_NUM_LPI2C; i++) {
        DeviceState *dev = qdev_new(TYPE_S32K3_LPI2C);

        s->lpi2c[i] = dev;
        qdev_prop_set_uint32(dev, "lpi2c-id", i);
        if (!s32k388_realize_sysbus_device(dev, armv7m, bases[i], irqs[i],
                                            "LPI2C")) {
            return;
        }
    }
}

static void s32k388_init_swt(S32K388State *s, ARMv7MState *armv7m)
{
    static const hwaddr bases[S32K388_NUM_SWT] = {
        S32K3_SWT0_BASE, S32K3_SWT1_BASE, S32K3_SWT2_BASE, S32K3_SWT3_BASE,
    };
    static const int irqs[S32K388_NUM_SWT] = {
        S32K3_SWT0_IRQ, S32K3_SWT1_IRQ, S32K3_SWT2_IRQ, S32K3_SWT3_IRQ,
    };

    for (int i = 0; i < S32K388_NUM_SWT; i++) {
        DeviceState *dev = qdev_new(TYPE_S32K3_SWT);

        s->swt[i] = dev;
        qdev_prop_set_uint32(dev, "swt-id", i);
        if (!s32k388_realize_sysbus_device(dev, armv7m, bases[i], irqs[i],
                                            "SWT")) {
            return;
        }
    }
}

static void s32k388_init_adc(S32K388State *s, ARMv7MState *armv7m)
{
    static const hwaddr bases[S32K388_NUM_ADC] = {
        S32K3_ADC0_BASE, S32K3_ADC1_BASE, S32K3_ADC2_BASE,
    };
    static const int irqs[S32K388_NUM_ADC] = {
        S32K3_ADC0_IRQ, S32K3_ADC1_IRQ, S32K3_ADC2_IRQ,
    };

    for (int i = 0; i < S32K388_NUM_ADC; i++) {
        DeviceState *dev = qdev_new(TYPE_S32K3_ADC);

        s->adc[i] = dev;
        qdev_prop_set_uint32(dev, "adc-id", i);
        if (!s32k388_realize_sysbus_device(dev, armv7m, bases[i], irqs[i],
                                            "ADC")) {
            return;
        }
    }
}

static void s32k388_init_emios(S32K388State *s, ARMv7MState *armv7m)
{
    static const hwaddr bases[S32K388_NUM_EMIOS] = {
        S32K3_EMIOS0_BASE, S32K3_EMIOS1_BASE, S32K3_EMIOS2_BASE,
    };
    static const int irqs[S32K388_NUM_EMIOS] = {
        S32K3_EMIOS0_IRQ, S32K3_EMIOS1_IRQ, S32K3_EMIOS2_IRQ,
    };

    for (int i = 0; i < S32K388_NUM_EMIOS; i++) {
        DeviceState *dev = qdev_new(TYPE_S32K3_EMIOS);

        s->emios[i] = dev;
        qdev_prop_set_uint32(dev, "emios-id", i);
        if (!s32k388_realize_sysbus_device(dev, armv7m, bases[i], irqs[i],
                                            "eMIOS")) {
            return;
        }
    }
}

static void s32k388_init_edma(S32K388State *s, ARMv7MState *armv7m)
{
    Error *local_err = NULL;
    DeviceState *dev = qdev_new(TYPE_S32K3_EDMA);

    s->edma = dev;
    if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &local_err)) {
        error_reportf_err(local_err, "Failed to realize eDMA: ");
        return;
    }

    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, S32K3_EDMA_MGMT_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, S32K3_EDMA_CH_BASE);
    for (int i = 0; i < S32K3_EDMA_NUM_CHANNELS; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), i,
                           qdev_get_gpio_in(DEVICE(armv7m),
                                            S32K3_EDMA_IRQ_BASE + i));
    }
}

/*
 * The S32K3 boot ROM locates the application through the IVT header at the
 * start of code flash: tag 0x5AA55AA5 at +0x00 and the application boot
 * (vector table) address at +0x0C.  Honour it so images whose vector table
 * is not at the default 0x402000 (e.g. 0x400100) boot correctly; otherwise
 * keep the compile-time default.
 */
#define S32K3_IVT_TAG          0x5AA55AA5u
#define S32K3_IVT_BOOT_PTR_OFS 0x0C

static void s32k3_apply_ivt_vtor(ARMv7MState *armv7m, hwaddr flash_base,
                                 hwaddr flash_size)
{
    uint32_t *ivt = rom_ptr(flash_base, 16);
    uint32_t vtor;

    if (!ivt || ldl_le_p(&ivt[0]) != S32K3_IVT_TAG) {
        return;
    }
    vtor = ldl_le_p((uint8_t *)ivt + S32K3_IVT_BOOT_PTR_OFS);
    if (vtor < flash_base || vtor >= flash_base + flash_size || (vtor & 0x7f)) {
        return;
    }
    /* Read by the CPU reset handler, so setting it after realize is fine. */
    armv7m->cpu->init_svtor = vtor;
    armv7m->cpu->init_nsvtor = vtor;
}

static void s32k388_init_gmac(S32K388State *s, MachineState *machine)
{
    static const hwaddr gmac_bases[S32K388_GMAC_COUNT] = {
        S32K388_GMAC0_BASE,
        S32K388_GMAC1_BASE,
    };
    static const int gmac_irqs[S32K388_GMAC_COUNT] = {
        S32K388_GMAC0_IRQ,
        S32K388_GMAC1_IRQ,
    };
    static const int gmac_tx_irqs[S32K388_GMAC_COUNT]
                                  [S32K388_GMAC_DMA_CHANNELS] = {
        { S32K388_GMAC0_CH0_TX_IRQ, S32K388_GMAC0_CH1_TX_IRQ,
          S32K388_GMAC0_CH2_TX_IRQ },
        { S32K388_GMAC1_CH0_TX_IRQ, S32K388_GMAC1_CH1_TX_IRQ,
          S32K388_GMAC1_CH2_TX_IRQ },
    };
    static const int gmac_rx_irqs[S32K388_GMAC_COUNT]
                                  [S32K388_GMAC_DMA_CHANNELS] = {
        { S32K388_GMAC0_CH0_RX_IRQ, S32K388_GMAC0_CH1_RX_IRQ,
          S32K388_GMAC0_CH2_RX_IRQ },
        { S32K388_GMAC1_CH0_RX_IRQ, S32K388_GMAC1_CH1_RX_IRQ,
          S32K388_GMAC1_CH2_RX_IRQ },
    };
    char name[16];

    qemu_log_mask(CPU_LOG_INT, "Initializing GMAC Ethernet instances\n");

    for (int i = 0; i < S32K388_GMAC_COUNT; i++) {
        uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, (uint8_t)i };

        snprintf(name, sizeof(name), "gmac%d", i);
        object_initialize_child(OBJECT(machine), name, &s->gmac[i],
                                TYPE_NPCM_GMAC);

        object_property_set_bool(OBJECT(&s->gmac[i]), "s32k3-mode", true,
                                 &error_fatal);
        qdev_prop_set_macaddr(DEVICE(&s->gmac[i]), "mac", mac);
        qemu_configure_nic_device(DEVICE(&s->gmac[i]), true, name);
        sysbus_realize(SYS_BUS_DEVICE(&s->gmac[i]), &error_fatal);
        sysbus_mmio_map_overlap(SYS_BUS_DEVICE(&s->gmac[i]), 0,
                                gmac_bases[i], 1);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->gmac[i]), 0,
                           qdev_get_gpio_in(DEVICE(&s->armv7m),
                                            gmac_irqs[i]));
        for (int channel = 0; channel < S32K388_GMAC_DMA_CHANNELS;
             channel++) {
            sysbus_connect_irq(SYS_BUS_DEVICE(&s->gmac[i]), channel + 1,
                               qdev_get_gpio_in(DEVICE(&s->armv7m),
                                                gmac_tx_irqs[i][channel]));
            sysbus_connect_irq(SYS_BUS_DEVICE(&s->gmac[i]),
                               channel + 1 + S32K388_GMAC_DMA_CHANNELS,
                               qdev_get_gpio_in(DEVICE(&s->armv7m),
                                                gmac_rx_irqs[i][channel]));
        }
    }

    qemu_log_mask(CPU_LOG_INT, "GMAC Ethernet instances initialized\n");
}

static void s32k388_init_qspi(S32K388State *s, ARMv7MState *armv7m)
{
    Error *local_err = NULL;
    DeviceState *dev = qdev_new(TYPE_S32K3_QSPI);

    s->qspi = dev;
    if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &local_err)) {
        error_reportf_err(local_err, "Failed to realize QuadSPI: ");
        return;
    }

    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, S32K3_QSPI_BASE, 1);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 1, S32K3_QSPI_ARDB_BASE, 1);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0,
                       qdev_get_gpio_in(DEVICE(armv7m), S32K3_QSPI_IRQ));
}

static void s32k388_init_sai(S32K388State *s, ARMv7MState *armv7m)
{
    static const hwaddr bases[S32K388_NUM_SAI] = {
        S32K3_SAI0_BASE, S32K3_SAI1_BASE,
    };
    static const uint32_t param_resets[S32K388_NUM_SAI] = {
        S32K3_SAI0_PARAM_RESET, S32K3_SAI1_PARAM_RESET,
    };
    static const int irqs[S32K388_NUM_SAI] = {
        S32K3_SAI0_IRQ, S32K3_SAI1_IRQ,
    };

    for (int i = 0; i < S32K388_NUM_SAI; i++) {
        DeviceState *dev = qdev_new(TYPE_S32K3_SAI);

        s->sai[i] = dev;
        qdev_prop_set_uint32(dev, "param-reset", param_resets[i]);
        if (!s32k388_realize_sysbus_device(dev, armv7m, bases[i], irqs[i],
                                            "SAI")) {
            return;
        }
    }
}

static void s32k388_init(MachineState* machine) {
    S32K388State* s = S32K388(machine);
    Error* error_local = NULL;
    DeviceState* dev;
    
    qemu_log_mask(CPU_LOG_INT, "Initializing S32K388\n");

    // Get system memory
    MemoryRegion* system_memory = get_system_memory();

    // Initialize memory
    qemu_log_mask(CPU_LOG_INT, "Initializing memory regions\n");
    // ITCM
    memory_region_init_ram(&s->itcm, NULL, "S32K388.itcm", INT_ITCM_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_ITCM_BASE, &s->itcm);

    // DTCM
    memory_region_init_ram(&s->dtcm, NULL, "S32K388.dtcm", INT_DTCM_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_DTCM_BASE, &s->dtcm);

    // DTCM Stack
    memory_region_init_ram(&s->dtcm_stack, NULL, "S32K388.dtcm_stack", INT_DTCM_STACK_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_DTCM_STACK_BASE, &s->dtcm_stack);

    // Flash
    memory_region_init_rom(&s->C0flash, NULL, "S32K388.C0flash", INT_CODE_FLASH0_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_CODE_FLASH0_BASE, &s->C0flash);
    memory_region_init_rom(&s->C1flash, NULL, "S32K388.C1flash", INT_CODE_FLASH1_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_CODE_FLASH1_BASE, &s->C1flash);
    memory_region_init_rom(&s->C2flash, NULL, "S32K388.C2flash", INT_CODE_FLASH2_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_CODE_FLASH2_BASE, &s->C2flash);
    memory_region_init_rom(&s->C3flash, NULL, "S32K388.C3flash", INT_CODE_FLASH3_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_CODE_FLASH3_BASE, &s->C3flash);
    memory_region_init_rom(&s->Dflash, NULL, "S32K388.Dflash", INT_DATA_FLASH_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_DATA_FLASH_BASE, &s->Dflash);
    memory_region_init_rom(&s->UNVMflash, NULL, "S32K388.UNVMflash", INT_UTEST_NVM_FLASH_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_UTEST_NVM_FLASH_BASE, &s->UNVMflash);

    // SRAM
    memory_region_init_ram(&s->sram_standby, NULL, "S32K388.sram_standby", INT_SRAM_STANDBY_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_SRAM_STANDBY_BASE, &s->sram_standby);
    memory_region_init_ram(&s->sram0, NULL, "S32K388.sram0", INT_SRAM_0_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_SRAM_0_BASE, &s->sram0);
    memory_region_init_ram(&s->sram1, NULL, "S32K388.sram1", INT_SRAM_1_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_SRAM_1_BASE, &s->sram1);
    memory_region_init_ram(&s->sram2, NULL, "S32K388.sram2", INT_SRAM_2_SIZE, &error_fatal);
    memory_region_add_subregion(system_memory, INT_SRAM_2_BASE, &s->sram2);

    qemu_log_mask(CPU_LOG_INT, "Memory regions successfully initialized\n");

    // Initialize system clock
    s->sysclk = clock_new(OBJECT(machine), "SYSCLK");
    clock_set_hz(s->sysclk, S32K3_SYSCLK_FREQ);

    // Initialize ARM core
    object_initialize_child(OBJECT(machine), "armv7m", &s->armv7m, TYPE_ARMV7M);

    // Configure CPU
    qdev_prop_set_string(DEVICE(&s->armv7m), "cpu-type", ARM_CPU_TYPE_NAME("cortex-m7"));
    qdev_prop_set_uint32(DEVICE(&s->armv7m), "init-svtor", INT_CODE_FLASH0_CORE0_VTOR);
    qdev_prop_set_uint32(DEVICE(&s->armv7m), "init-nsvtor", INT_CODE_FLASH0_CORE0_VTOR);
    qdev_prop_set_uint32(DEVICE(&s->armv7m), "mpu-ns-regions", 0);
    qdev_prop_set_uint32(DEVICE(&s->armv7m), "mpu-s-regions", 0);
    qdev_prop_set_uint8(DEVICE(&s->armv7m), "num-prio-bits", 4);
    qdev_prop_set_uint32(DEVICE(&s->armv7m), "num-irq", 240);

    // Set up system connections
    object_property_set_link(OBJECT(&s->armv7m), "memory", OBJECT(system_memory), &error_abort);
    qdev_connect_clock_in(DEVICE(&s->armv7m), "cpuclk", s->sysclk);

    // Implement system bus device
    sysbus_realize(SYS_BUS_DEVICE(&s->armv7m), &error_local);

    // Install the peripheral fallback before device windows so real models
    // can take priority over unmapped address space.
    create_unimplemented_device("s32k3x8.peripherals", S32K3_PERIPH_BASE,
                               16 * MiB);

    /*
     * All 16 LPUART instances (memory/interrupt workbooks: LPUARTn @ base,
     * IRQ 141 + n).  LPUART3 is the console on -serial 0; the remaining
     * instances take -serial 1.. in instance order.  LPUART0 is paired with
     * FlexIO for the LpuartFlexio example.
     */
    {
        int next_serial = 1;

        for (int i = 0; i < S32K3_NUM_LPUART; i++) {
            g_autofree char *name = g_strdup_printf("LPUART%d", i);
            Chardev *chr = (i == 3) ? serial_hd(0) : serial_hd(next_serial++);

            dev = qdev_new(TYPE_S32E8_LPUART);
            qdev_prop_set_chr(dev, "chardev", chr);
            qdev_prop_set_uint32(dev, "lpuart_id", i);
            s->lpuart[i] = dev;
            if (!s32k388_realize_sysbus_device(dev, &s->armv7m,
                                                s32k3_lpuart_bases[i],
                                                S32K3_LPUART_IRQ_BASE + i,
                                                name)) {
                return;
            }
        }
        s->uart = s->lpuart[3];
        s->uart0 = s->lpuart[0];
    }

    // Initialize the FlexIO UART channels used for board-level loopback
    dev = qdev_new(TYPE_S32K3_FLEXIO_UART);
    s->flexio = dev;
    s32k3_flexio_uart_set_console(S32K3_FLEXIO_UART(dev), S32K3X8_LPUART(s->uart));
    s32k3_flexio_uart_connect_lpuart(S32K3_FLEXIO_UART(dev), S32K3X8_LPUART(s->uart0));
    if (!s32k388_realize_sysbus_device(dev, &s->armv7m, S32K3_FLEXIO_BASE,
                                        S32K3_FLEXIO_IRQ, "FlexIO UART")) {
        return;
    }

    s32k388_init_lpspi(s, &s->armv7m);
    s32k388_init_lpi2c(s, &s->armv7m);
    s32k388_init_swt(s, &s->armv7m);

    dev = qdev_new(TYPE_S32K3_CRC);
    s->crc = dev;
    if (!s32k388_realize_sysbus_device(dev, &s->armv7m, S32K3_CRC_BASE, -1,
                                        "CRC")) {
        return;
    }

    s32k388_init_adc(s, &s->armv7m);
    s32k388_init_emios(s, &s->armv7m);
    s32k388_init_edma(s, &s->armv7m);

    // Initialize FlexCAN devices
    s32k388_init_flexcan(s, &s->armv7m);

    // Initialize GMAC Ethernet devices
    s32k388_init_gmac(s, machine);
    s32k388_init_qspi(s, &s->armv7m);
    s32k388_init_sai(s, &s->armv7m);

    s32k388_init_siul2(s, &s->armv7m);
    s32k388_init_flash_ctrl(s, &s->armv7m);
    s32k388_init_system_blocks(s, &s->armv7m);

    // Enabling semihosting for guest BKPT operations
    qemu_semihosting_enable();

    // Load firmware
    armv7m_load_kernel(s->armv7m.cpu, machine->kernel_filename, INT_CODE_FLASH0_BASE, INT_CODE_FLASH0_SIZE);
    s32k3_apply_ivt_vtor(&s->armv7m, INT_CODE_FLASH0_BASE, INT_CODE_FLASH0_SIZE);
}

static void s32k388_class_init(ObjectClass* oc, const void* data) {
    MachineClass* mc = MACHINE_CLASS(oc);
    mc->desc = "NXP S32K388 Development Board (Cortex-M7)";
    mc->init = s32k388_init;
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    mc->max_cpus = 1;
    mc->default_ram_size = SRAM_SIZE;
}

static void s32k388_instance_init(Object *obj)
{
    S32K388State *s = S32K388(obj);
    char name[16];

    for (int i = 0; i < S32K388_CAN_COUNT; i++) {
        snprintf(name, sizeof(name), "canbus%d", i);
        object_property_add_link(obj, name, TYPE_CAN_BUS,
                                 (Object **)&s->canbus[i],
                                 object_property_allow_set_link, 0);
    }
}

static const TypeInfo s32k388_type = {
    .name = TYPE_S32K388,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(S32K388State),
    .instance_init = s32k388_instance_init,
    .class_init = s32k388_class_init,
    .interfaces = arm_machine_interfaces,
};

// Register machine type
static void s32k388_machine_init(void) {
    qemu_log_mask(CPU_LOG_INT, "Registering S32K388 machine type\n");
    type_register_static(&s32k388_type);
}

type_init(s32k388_machine_init);
