/*
 * S32K3 system register blocks (MSCM, MC_RGM, DCM_GPR, RTC, SXOSC, MC_ME,
 * Configuration_GPR).
 *
 * One table-driven device; the "module" property selects which RM memory map
 * (generated into hw/misc/s32k3_sysregs_tables.h) and which behaviour is used.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_S32K3_SYSREGS_H
#define HW_MISC_S32K3_SYSREGS_H

#include "hw/core/sysbus.h"
#include "qemu/timer.h"
#include "qom/object.h"

#define TYPE_S32K3_SYSREGS "s32k3-sysregs"
OBJECT_DECLARE_SIMPLE_TYPE(S32K3SysRegsState, S32K3_SYSREGS)

typedef enum S32K3SysRegsModule {
    S32K3_SYSREGS_MSCM = 0,
    S32K3_SYSREGS_MC_RGM,
    S32K3_SYSREGS_DCM,
    S32K3_SYSREGS_RTC,
    S32K3_SYSREGS_SXOSC,
    S32K3_SYSREGS_MC_ME,
    S32K3_SYSREGS_CONFIG_GPR,
    S32K3_SYSREGS_STCU2,
    S32K3_SYSREGS_NUM_MODULES,
} S32K3SysRegsModule;

#define S32K3_SYSREGS_SIZE        0x4000
#define S32K3_SYSREGS_MAX_WORDS   (S32K3_SYSREGS_SIZE / 4)
#define S32K3_MSCM_NUM_IRSPRC     240

/* Chip-level base addresses; identical on S32K388 and S32K389 (memory map). */
#define S32K3_MSCM_BASE_ADDR        0x40260000
#define S32K3_RTC_BASE_ADDR         0x40288000
#define S32K3_MC_RGM_BASE_ADDR      0x4028C000
#define S32K3_DCM_BASE_ADDR         0x402AC000
#define S32K3_SXOSC_BASE_ADDR       0x402CC000
#define S32K3_MC_ME_BASE_ADDR       0x402DC000
#define S32K3_CONFIG_GPR_BASE_ADDR  0x4039C000
#define S32K3_STCU2_BASE_ADDR       0x403A0000
#define S32K3_RTC_IRQ               102

/* MC_RGM flag bits written by MC_ME software reset requests. */
#define S32K3_RGM_DES_SW_DEST       BIT(29)
#define S32K3_RGM_FES_SW_FUNC       BIT(29)

struct S32K3SysRegsState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq;

    uint32_t module;                 /* S32K3SysRegsModule */
    uint32_t cpxcfg2;                /* MSCM: DTCMSZ/ITCMSZ word (0 = leave) */
    uint32_t irsprc_reset;           /* MSCM: IRSPRCn reset value (RM: 0xF) */
    S32K3SysRegsState *rgm;          /* MC_ME link: where to log resets */

    uint32_t regs[S32K3_SYSREGS_MAX_WORDS];

    /* MSCM interrupt router (16-bit registers, 0x880 + 2n) */
    uint16_t irsprc[S32K3_MSCM_NUM_IRSPRC];
    /*
     * Interrupt fan-out: peripherals drive "irq-in" line n; the router
     * forwards it to "core-irq-<c>" line n for every core c whose IRSPRCn
     * bit is set.  Routing is re-evaluated whenever IRSPRCn changes.
     */
    bool irq_level[S32K3_MSCM_NUM_IRSPRC];
    qemu_irq core_irq[4][S32K3_MSCM_NUM_IRSPRC];

    /* MC_RGM: reset history survives system reset (DES is POR-only) */
    bool por_done;
    uint32_t pending_des;
    uint32_t pending_fes;

    /* MC_ME: two-write key sequence state */
    bool key_armed;

    /* STCU2: SKC key sequence progress (0 = locked, 1 = key1 seen, 2 = unlocked) */
    unsigned stcu_unlock;

    /* RTC */
    QEMUTimer *timer;
    bool rtc_running;
    int64_t rtc_t0_ns;               /* virtual time at CNTEN set */
    uint64_t rtc_ticks_at_pause;
    uint64_t api_next;               /* tick of the next API compare */
    bool api_armed;
};

/* Record a software reset in MC_RGM (called by MC_ME before it resets). */
void s32k3_sysregs_rgm_note_reset(S32K3SysRegsState *rgm, bool destructive);

/* MSCM interrupt routing: is IRQ n enabled for core (0..3)? */
bool s32k3_mscm_irq_routed(S32K3SysRegsState *mscm, unsigned irq,
                           unsigned core);

#endif
