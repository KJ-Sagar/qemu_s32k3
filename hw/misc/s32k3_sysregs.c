/*
 * S32K3 system register blocks: MSCM, MC_RGM, DCM_GPR, RTC, SXOSC, MC_ME and
 * Configuration_GPR.  Register lists and reset values come from the
 * S32K3xx Reference Manual Rev. 12 (see scripts/gen_s32k3_sysreg_tables.py).
 *
 * Behaviour implemented on top of the register files:
 *   MSCM       per-core CPX* mirrors, IRSPRCn routing registers (+LOCK)
 *   MC_RGM     DES/FES write-1-to-clear, reset-cause history that survives a
 *              system reset (DES[F_POR] at power-on, SW_DEST/SW_FUNC after a
 *              software reset requested through MC_ME)
 *   MC_ME      CTL_KEY two-write sequence, partition and core clock updates
 *              (COFBx_STAT follows COFBx_CLKEN, PUPD auto-clears), MODE_CONF
 *              reset requests
 *   RTC        free-running counter on the virtual clock, RTCVAL/APIVAL
 *              compare, RTCF/APIF/ROVRF flags, interrupt line
 *   SXOSC      OSC_STAT follows CTRL[OSCON]
 *   CONFIG_GPR read-only HSE configuration words, RW CONFIG_REG_GPR
 *
 * Not modelled: HSE-owned lock/secure-size semantics, standby entry, DCM
 * field-level side effects, RTC clock-source frequency trimming.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "hw/misc/s32k3_sysregs.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/host-utils.h"
#include "system/runstate.h"
#include "hw/core/cpu.h"

typedef struct S32K3SysReg {
    uint16_t offset;
    uint32_t reset;
    uint32_t wmask;
    const char *name;
} S32K3SysReg;

#include "s32k3_sysregs_tables.h"

typedef struct S32K3SysRegsTable {
    const S32K3SysReg *regs;
    unsigned count;
    const char *name;
} S32K3SysRegsTable;

#define TABLE(n, label) { s32k3_##n##_regs, ARRAY_SIZE(s32k3_##n##_regs), label }

static const S32K3SysRegsTable s32k3_tables[S32K3_SYSREGS_NUM_MODULES] = {
    [S32K3_SYSREGS_MSCM]       = TABLE(mscm, "mscm"),
    [S32K3_SYSREGS_MC_RGM]     = TABLE(mc_rgm, "mc_rgm"),
    [S32K3_SYSREGS_DCM]        = TABLE(dcm, "dcm"),
    [S32K3_SYSREGS_RTC]        = TABLE(rtc, "rtc"),
    [S32K3_SYSREGS_SXOSC]      = TABLE(sxosc, "sxosc"),
    [S32K3_SYSREGS_MC_ME]      = TABLE(mc_me, "mc_me"),
    [S32K3_SYSREGS_CONFIG_GPR] = TABLE(config_gpr, "config_gpr"),
    [S32K3_SYSREGS_STCU2]      = TABLE(stcu2, "stcu2"),
};

/* MSCM */
#define MSCM_IRSPRC_BASE   0x880
#define MSCM_IRSPRC_LOCK   BIT(15)
#define MSCM_IRSPRC_RESET  0x000f

/* MC_RGM */
#define RGM_DES            0x00
#define RGM_FES            0x08

/* MC_ME */
#define ME_CTL_KEY         0x00
#define ME_MODE_CONF       0x04
#define ME_MODE_UPD        0x08
#define ME_KEY             0x5af0
#define ME_KEY_INV         0xa50f
#define ME_MODE_CONF_DEST  BIT(0)
#define ME_MODE_CONF_FUNC  BIT(1)
#define ME_MODE_CONF_STBY  BIT(15)
#define ME_NUM_PRTN        3
#define ME_PRTN0_CORE2_STAT 0x188
#define ME_CORE_STAT_WFI   BIT(31)
#define ME_NUM_CORES       6

/* RTC */
#define RTC_SUPV           0x00
#define RTC_RTCC           0x04
#define RTC_RTCS           0x08
#define RTC_RTCCNT         0x0c
#define RTC_APIVAL         0x10
#define RTC_RTCVAL         0x14
#define RTCC_CNTEN         BIT(31)
#define RTCC_RTCIE         BIT(30)
#define RTCC_ROVREN        BIT(28)
#define RTCC_APIEN         BIT(15)
#define RTCC_APIIE         BIT(14)
#define RTCC_CLKSEL_SHIFT  12
#define RTCC_DIV512EN      BIT(11)
#define RTCC_DIV32EN       BIT(10)
#define RTCS_RTCF          BIT(29)
#define RTCS_APIF          BIT(13)
#define RTCS_ROVRF         BIT(10)
#define RTCS_W1C           (RTCS_RTCF | RTCS_APIF | RTCS_ROVRF)
#define RTCC_WMASK         0xf000dc01u

/* SXOSC */
#define SXOSC_CTRL         0x00
#define SXOSC_STAT         0x04
#define SXOSC_CTRL_OSCON   BIT(0)
#define SXOSC_STAT_OSC     BIT(31)

static uint32_t *sr_reg(S32K3SysRegsState *s, hwaddr off)
{
    const S32K3SysRegsTable *t = &s32k3_tables[s->module];
    unsigned i;

    if (off >= S32K3_SYSREGS_SIZE || (off & 3)) {
        return NULL;
    }
    for (i = 0; i < t->count; i++) {
        if (t->regs[i].offset == off) {
            return &s->regs[off >> 2];
        }
    }
    return NULL;
}

static const S32K3SysReg *sr_info(S32K3SysRegsState *s, hwaddr off)
{
    const S32K3SysRegsTable *t = &s32k3_tables[s->module];
    unsigned i;

    for (i = 0; i < t->count; i++) {
        if (t->regs[i].offset == off) {
            return &t->regs[i];
        }
    }
    return NULL;
}

/* ---- RTC -------------------------------------------------------------- */

static uint64_t rtc_freq(S32K3SysRegsState *s)
{
    /* RTCC[CLKSEL]: SXOSC, SIRC, FIRC, FXOSC (RM 69.2 clocking figure) */
    static const uint64_t freq[4] = { 32768, 32000, 48000000, 40000000 };
    uint32_t rtcc = s->regs[RTC_RTCC >> 2];

    return freq[(rtcc >> RTCC_CLKSEL_SHIFT) & 3];
}

static uint64_t rtc_div(S32K3SysRegsState *s)
{
    uint32_t rtcc = s->regs[RTC_RTCC >> 2];
    uint64_t d = 1;

    if (rtcc & RTCC_DIV512EN) {
        d *= 512;
    }
    if (rtcc & RTCC_DIV32EN) {
        d *= 32;
    }
    return d;
}

static uint64_t rtc_ticks_now(S32K3SysRegsState *s)
{
    int64_t elapsed;

    if (!s->rtc_running) {
        return 0;
    }
    elapsed = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->rtc_t0_ns;
    return muldiv64(elapsed, rtc_freq(s), NANOSECONDS_PER_SECOND * rtc_div(s));
}

static int64_t rtc_ticks_to_ns(S32K3SysRegsState *s, uint64_t ticks)
{
    return s->rtc_t0_ns +
           muldiv64(ticks, NANOSECONDS_PER_SECOND * rtc_div(s), rtc_freq(s)) + 1;
}

static void rtc_update_irq(S32K3SysRegsState *s)
{
    uint32_t rtcc = s->regs[RTC_RTCC >> 2];
    uint32_t rtcs = s->regs[RTC_RTCS >> 2];
    bool level = false;

    if (rtcc & RTCC_RTCIE) {
        if (rtcs & RTCS_RTCF) {
            level = true;
        }
        if ((rtcs & RTCS_ROVRF) && (rtcc & RTCC_ROVREN)) {
            level = true;
        }
    }
    if ((rtcc & RTCC_APIIE) && (rtcs & RTCS_APIF)) {
        level = true;
    }
    qemu_set_irq(s->irq, level);
}

/* Next RTC compare match strictly after tick 'after'. */
static uint64_t rtc_next_match(uint32_t val, uint64_t after)
{
    uint64_t t = (after & ~0xffffffffull) + val;

    if (t <= after) {
        t += 1ull << 32;
    }
    return t;
}

static void rtc_catch_up(S32K3SysRegsState *s)
{
    uint32_t apival = s->regs[RTC_APIVAL >> 2];
    uint32_t rtcval = s->regs[RTC_RTCVAL >> 2];
    uint32_t rtcc = s->regs[RTC_RTCC >> 2];
    uint64_t now, last = s->rtc_ticks_at_pause;

    if (!s->rtc_running) {
        return;
    }
    now = rtc_ticks_now(s);
    if (now <= last) {
        return;
    }
    if (rtcval && rtc_next_match(rtcval, last) <= now) {
        s->regs[RTC_RTCS >> 2] |= RTCS_RTCF;
    }
    if (rtc_next_match(0, last) <= now) {
        s->regs[RTC_RTCS >> 2] |= RTCS_ROVRF;
    }
    if ((rtcc & RTCC_APIEN) && apival && s->api_armed && s->api_next <= now) {
        uint64_t period = (uint64_t)apival + 1;

        s->regs[RTC_RTCS >> 2] |= RTCS_APIF;
        s->api_next += ((now - s->api_next) / period + 1) * period;
    }
    s->rtc_ticks_at_pause = now;
}

static void rtc_schedule(S32K3SysRegsState *s)
{
    uint32_t rtcc = s->regs[RTC_RTCC >> 2];
    uint32_t apival = s->regs[RTC_APIVAL >> 2];
    uint32_t rtcval = s->regs[RTC_RTCVAL >> 2];
    uint64_t last = s->rtc_ticks_at_pause, next = UINT64_MAX;
    int64_t when, now;

    if (!s->rtc_running) {
        timer_del(s->timer);
        return;
    }
    /* Only wake the main loop for events somebody asked an interrupt for. */
    if ((rtcc & RTCC_RTCIE) && rtcval) {
        next = MIN(next, rtc_next_match(rtcval, last));
    }
    if ((rtcc & RTCC_RTCIE) && (rtcc & RTCC_ROVREN)) {
        next = MIN(next, rtc_next_match(0, last));
    }
    if ((rtcc & RTCC_APIEN) && (rtcc & RTCC_APIIE) && apival && s->api_armed) {
        next = MIN(next, s->api_next);
    }
    if (next == UINT64_MAX) {
        timer_del(s->timer);
        return;
    }
    now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    when = rtc_ticks_to_ns(s, next);
    /* Avoid event storms with tiny API periods on fast clocks. */
    when = MAX(when, now + 1000);
    timer_mod(s->timer, when);
}

static void rtc_timer_cb(void *opaque)
{
    S32K3SysRegsState *s = opaque;

    rtc_catch_up(s);
    rtc_update_irq(s);
    rtc_schedule(s);
}

static void rtc_api_restart(S32K3SysRegsState *s)
{
    uint32_t apival = s->regs[RTC_APIVAL >> 2];

    s->api_armed = (s->regs[RTC_RTCC >> 2] & RTCC_APIEN) && apival;
    /* RM 69.5.6: first interrupt takes two extra cycles for synchronisation. */
    s->api_next = rtc_ticks_now(s) + apival + 1 + 2;
}

static uint32_t rtc_read(S32K3SysRegsState *s, hwaddr off)
{
    switch (off) {
    case RTC_RTCS:
        rtc_catch_up(s);
        return s->regs[RTC_RTCS >> 2];
    case RTC_RTCCNT:
        return (uint32_t)rtc_ticks_now(s);
    default:
        return s->regs[off >> 2];
    }
}

static void rtc_write(S32K3SysRegsState *s, hwaddr off, uint32_t v)
{
    uint32_t old_rtcc = s->regs[RTC_RTCC >> 2];

    rtc_catch_up(s);
    switch (off) {
    case RTC_SUPV:
        s->regs[0] = v & BIT(31);
        break;
    case RTC_RTCC:
        v &= RTCC_WMASK;
        s->regs[RTC_RTCC >> 2] = v;
        if ((v & RTCC_CNTEN) && !(old_rtcc & RTCC_CNTEN)) {
            s->rtc_running = true;
            s->rtc_t0_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            s->rtc_ticks_at_pause = 0;
            rtc_api_restart(s);
        } else if (!(v & RTCC_CNTEN) && (old_rtcc & RTCC_CNTEN)) {
            /* CNTEN=0 asynchronously resets all RTC and API logic. */
            s->rtc_running = false;
            s->rtc_ticks_at_pause = 0;
            s->api_armed = false;
            s->regs[RTC_RTCS >> 2] &= ~RTCS_W1C;
        } else if (s->rtc_running && ((v ^ old_rtcc) & RTCC_APIEN)) {
            rtc_api_restart(s);
        }
        break;
    case RTC_RTCS:
        s->regs[RTC_RTCS >> 2] &= ~(v & RTCS_W1C);
        break;
    case RTC_RTCCNT:
        break;                       /* read-only */
    case RTC_APIVAL:
        s->regs[RTC_APIVAL >> 2] = v;
        if (s->rtc_running) {
            rtc_api_restart(s);
        }
        break;
    case RTC_RTCVAL:
        s->regs[RTC_RTCVAL >> 2] = v;
        break;
    }
    rtc_update_irq(s);
    rtc_schedule(s);
}

/* ---- MC_ME ------------------------------------------------------------ */

void s32k3_sysregs_rgm_note_reset(S32K3SysRegsState *rgm, bool destructive)
{
    if (!rgm) {
        return;
    }
    if (destructive) {
        rgm->pending_des |= S32K3_RGM_DES_SW_DEST;
    } else {
        rgm->pending_fes |= S32K3_RGM_FES_SW_FUNC;
    }
}

static void me_apply_partition(S32K3SysRegsState *s, unsigned n)
{
    hwaddr pconf = 0x100 + 0x200 * n;
    uint32_t *pc = sr_reg(s, pconf), *pu = sr_reg(s, pconf + 4);
    uint32_t *st = sr_reg(s, pconf + 8);
    bool enable;
    unsigned k;

    if (!pc || !pu || !st || !(*pu & 1)) {
        return;
    }
    enable = *pc & 1;
    for (k = 0; k < 4; k++) {
        uint32_t *stat = sr_reg(s, pconf + 0x10 + 4 * k);
        uint32_t *clken = sr_reg(s, pconf + 0x30 + 4 * k);

        if (stat && clken) {
            *stat = enable ? *clken : 0;
        }
    }
    *st = (*st & ~1u) | enable;
    *pu &= ~1u;
}

static void me_apply_core(S32K3SysRegsState *s, unsigned c)
{
    hwaddr base = 0x140 + 0x20 * c;
    uint32_t *pc = sr_reg(s, base), *pu = sr_reg(s, base + 4);
    uint32_t *st = sr_reg(s, base + 8);

    if (!pc || !pu || !st || !(*pu & 1)) {
        return;
    }
    *st = (*st & ~1u) | (*pc & 1);
    *pu &= ~1u;
    if (c < S32K3_ME_NUM_CORES && s->me_core_cce[c]) {
        qemu_set_irq(s->me_core_cce[c], *pc & 1);
    }
}

uint32_t s32k3_sysregs_me_core_addr(S32K3SysRegsState *me, unsigned n)
{
    return n < S32K3_ME_NUM_CORES ? me->regs[(0x14c + 0x20 * n) >> 2] : 0;
}

void s32k3_sysregs_dcm_set_rccu_alarm(S32K3SysRegsState *dcm, unsigned n)
{
    assert(n == 1 || n == 2);
    dcm->regs[S32K3_DCM_DCMROD3 >> 2] |= S32K3_DCM_DCMROD3_RCCU1 << (n - 1);
}

static void dcm_update_cpuwait(S32K3SysRegsState *s)
{
    unsigned c;

    for (c = 0; c < 4; c++) {
        if (s->cpuwait[c]) {
            qemu_set_irq(s->cpuwait[c],
                         !!(s->regs[S32K3_DCM_DCMRWF4 >> 2] & BIT(17 + c)));
        }
    }
}

static void me_run_key_sequence(S32K3SysRegsState *s)
{
    uint32_t conf = s->regs[ME_MODE_CONF >> 2];
    unsigned i;

    for (i = 0; i < ME_NUM_PRTN; i++) {
        me_apply_partition(s, i);
    }
    for (i = 0; i < ME_NUM_CORES; i++) {
        me_apply_core(s, i);
    }
    if (s->regs[ME_MODE_UPD >> 2] & 1) {
        s->regs[ME_MODE_UPD >> 2] = 0;
        if (conf & ME_MODE_CONF_DEST) {
            s32k3_sysregs_rgm_note_reset(s->rgm, true);
            qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        } else if (conf & ME_MODE_CONF_FUNC) {
            s32k3_sysregs_rgm_note_reset(s->rgm, false);
            qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        } else if (conf & ME_MODE_CONF_STBY) {
            qemu_log_mask(LOG_UNIMP, "s32k3.mc_me: standby entry not modelled\n");
        }
    }
}

static void me_write(S32K3SysRegsState *s, hwaddr off, uint32_t v)
{
    switch (off) {
    case ME_CTL_KEY:
        v &= 0xffff;
        if (v == ME_KEY) {
            s->key_armed = true;
        } else if (v == ME_KEY_INV && s->key_armed) {
            s->key_armed = false;
            me_run_key_sequence(s);
        } else {
            s->key_armed = false;
        }
        return;
    case ME_MODE_CONF:
        s->regs[off >> 2] = v & (ME_MODE_CONF_DEST | ME_MODE_CONF_FUNC |
                                 ME_MODE_CONF_STBY);
        return;
    case ME_MODE_UPD:
        s->regs[off >> 2] = v & 1;
        return;
    }
    if (off >= 0x100) {
        unsigned rel = off & 0x1ff;
        bool is_pconf_pupd = (rel == 0 || rel == 4);        /* 0x100/104 +n*0x200 */
        bool is_core_pc = off >= 0x140 && off < 0x200 && ((off & 0x1f) < 8);

        if (is_pconf_pupd || is_core_pc) {
            s->regs[off >> 2] = v & 1;
            return;
        }
    }
    s->regs[off >> 2] = v;
}

/* ---- MSCM ------------------------------------------------------------- */

bool s32k3_mscm_irq_routed(S32K3SysRegsState *mscm, unsigned irq, unsigned core)
{
    if (!mscm || irq >= S32K3_MSCM_NUM_IRSPRC || core > 3) {
        return core == 0;
    }
    return mscm->irsprc[irq] & BIT(core);
}

static void mscm_route(S32K3SysRegsState *s, unsigned irq)
{
    unsigned c;

    for (c = 0; c < 4; c++) {
        if (s->core_irq[c][irq]) {
            qemu_set_irq(s->core_irq[c][irq],
                         s->irq_level[irq] && (s->irsprc[irq] & BIT(c)));
        }
    }
}

static void mscm_irq_in(void *opaque, int irq, int level)
{
    S32K3SysRegsState *s = opaque;

    s->irq_level[irq] = level;
    mscm_route(s, irq);
}

static unsigned mscm_this_core(void)
{
    return current_cpu ? (current_cpu->cpu_index & 3) : 0;
}

/* ---- STCU2 ------------------------------------------------------------ */

#define STCU_RUNSW        0x04
#define STCU_SKC          0x08
#define STCU_CFG          0x0c
#define STCU_ERR_STAT     0x24
#define STCU_LBSSW0       0x4c
#define STCU_LBESW0       0x5c
#define STCU_MBSSW0       0x10c
#define STCU_MBESW0       0x14c
#define STCU_KEY1         0x753f924eu
#define STCU_KEY2         0x8ac06db1u
#define STCU_CFG_WRP      BIT(8)
#define STCU_CFG_PTR(c)   (((c) >> 21) & 0x3ff)
#define STCU_RUNSW_RUN    BIT(0)
#define STCU_RUNSW_MASK   (BIT(9) | BIT(8) | BIT(0))
#define STCU_ERR_INVPSW   BIT(16)
#define STCU_ERR_ONLINE   (BIT(20) | BIT(19) | BIT(17) | BIT(16))
#define STCU_ERR_SW_MASK  (BIT(9) | BIT(8))        /* UFSF, RFSF */
#define STCU_PTR_NIL      0x3ff
#define STCU_PTR_MBIST0   0x80
#define STCU_NUM_MBIST    19

/*
 * Register-level model.  The LBIST/MBIST engines are NOT emulated: a run
 * with a valid first pointer completes immediately, reports PASS for that
 * BIST and does not perform the functional reset the RM describes.  An
 * out-of-range pointer sets ERR_STAT[INVPSW] as documented.
 */
static void stcu_run(S32K3SysRegsState *s)
{
    uint32_t ptr = STCU_CFG_PTR(s->regs[STCU_CFG >> 2]);

    s->regs[STCU_ERR_STAT >> 2] &= ~STCU_ERR_ONLINE;
    s->regs[STCU_LBSSW0 >> 2] = s->regs[STCU_LBESW0 >> 2] = 0;
    s->regs[STCU_MBSSW0 >> 2] = s->regs[STCU_MBESW0 >> 2] = 0;

    if (ptr == 0) {
        s->regs[STCU_LBSSW0 >> 2] = s->regs[STCU_LBESW0 >> 2] = 1;
    } else if (ptr >= STCU_PTR_MBIST0 &&
               ptr < STCU_PTR_MBIST0 + STCU_NUM_MBIST) {
        s->regs[STCU_MBSSW0 >> 2] = s->regs[STCU_MBESW0 >> 2] =
            BIT(ptr - STCU_PTR_MBIST0);
    } else if (ptr != STCU_PTR_NIL) {
        s->regs[STCU_ERR_STAT >> 2] |= STCU_ERR_INVPSW;
    }
    /* RUNSW self-clears and the key lock re-arms at the end of the run. */
    s->regs[STCU_RUNSW >> 2] &= ~STCU_RUNSW_RUN;
    s->stcu_unlock = 0;
}

static void stcu_write(S32K3SysRegsState *s, hwaddr off, uint32_t v,
                       uint32_t bytemask)
{
    uint32_t *r = &s->regs[off >> 2];
    bool wrp = s->regs[STCU_CFG >> 2] & STCU_CFG_WRP;

    if (off == STCU_SKC) {
        if (bytemask != 0xffffffffu) {
            s->stcu_unlock = 0;          /* byte writes are not allowed */
        } else if (v == STCU_KEY1) {
            s->stcu_unlock = 1;
        } else if (v == STCU_KEY2 && s->stcu_unlock == 1) {
            s->stcu_unlock = 2;
        } else {
            s->stcu_unlock = 0;
        }
        return;
    }
    if (s->stcu_unlock != 2) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k3.stcu2: write to 0x%" HWADDR_PRIx
                      " ignored, SKC key sequence not applied\n", off);
        return;
    }
    if (off == STCU_CFG) {
        uint32_t m = wrp ? STCU_CFG_WRP : 0xffffffffu;

        *r = (*r & ~(m & bytemask)) | (v & m & bytemask);
        return;
    }
    if (wrp) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k3.stcu2: write to 0x%" HWADDR_PRIx
                      " ignored, CFG.WRP=1\n", off);
        return;
    }
    if (off == STCU_RUNSW) {
        *r = (*r & ~bytemask) | (v & bytemask & STCU_RUNSW_MASK);
        if (*r & STCU_RUNSW_RUN) {
            stcu_run(s);
        }
        return;
    }
    if (off == STCU_ERR_STAT) {
        *r = (*r & ~(STCU_ERR_SW_MASK & bytemask)) |
             (v & bytemask & STCU_ERR_SW_MASK);
        return;
    }
    *r = (*r & ~bytemask) | (v & bytemask);
}

/* ---- generic 32-bit register access ---------------------------------- */

static uint32_t sysregs_read32(S32K3SysRegsState *s, hwaddr off)
{
    uint32_t *r = sr_reg(s, off);

    if (!r) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k3.%s: read of unmapped register 0x%" HWADDR_PRIx "\n",
                      s32k3_tables[s->module].name, off);
        return 0;
    }
    switch (s->module) {
    case S32K3_SYSREGS_MSCM:
        if (off == 0x00 || off == 0x04) {
            unsigned core = mscm_this_core();

            /* CPXTYPE/CPXNUM describe the core doing the access. */
            return off == 0x04 ? core : s->regs[(0x20 + 0x20 * core) >> 2];
        }
        if (off == 0x14) {
            return s->regs[(0x34 + 0x20 * mscm_this_core()) >> 2];
        }
        break;
    case S32K3_SYSREGS_MC_ME:
        if (off == ME_CTL_KEY) {
            return s->key_armed ? ME_KEY_INV : ME_KEY;
        }
        if (off == ME_PRTN0_CORE2_STAT) {
            /*
             * Core 2 of partition 0 is the HSE core (ADDR 0x00FFFC00).  Its
             * WFI field mirrors the live WFISTANDBY signal (RM 46.7.23).  The
             * HSE firmware is not emulated, so model it as booted and idle;
             * application clock setup polls this bit.  (Assumption.)
             */
            return *r | ME_CORE_STAT_WFI;
        }
        break;
    case S32K3_SYSREGS_RTC:
        return rtc_read(s, off);
    case S32K3_SYSREGS_STCU2:
        return off == STCU_SKC ? 0 : *r;
    default:
        break;
    }
    return *r;
}

static void sysregs_write32(S32K3SysRegsState *s, hwaddr off, uint32_t v,
                            uint32_t bytemask)
{
    uint32_t *r = sr_reg(s, off);
    const S32K3SysReg *info = sr_info(s, off);

    if (!r) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k3.%s: write to unmapped register 0x%" HWADDR_PRIx
                      "\n", s32k3_tables[s->module].name, off);
        return;
    }
    if (s->module == S32K3_SYSREGS_STCU2 && off == STCU_SKC) {
        stcu_write(s, off, v, bytemask);
        return;
    }
    if (!info->wmask) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k3.%s: write to read-only %s (0x%" HWADDR_PRIx ")\n",
                      s32k3_tables[s->module].name, info->name, off);
        return;
    }

    switch (s->module) {
    case S32K3_SYSREGS_STCU2:
        stcu_write(s, off, v, bytemask);
        return;
    case S32K3_SYSREGS_MC_RGM:
        if (off == RGM_DES || off == RGM_FES) {
            *r &= ~(v & bytemask);          /* write-1-to-clear */
            return;
        }
        break;
    case S32K3_SYSREGS_DCM:
        *r = (*r & ~bytemask) | (v & bytemask);
        if (off == S32K3_DCM_DCMRWF4) {
            dcm_update_cpuwait(s);
        }
        return;
    case S32K3_SYSREGS_MC_ME:
        if (off == ME_CTL_KEY || bytemask == 0xffffffffu) {
            me_write(s, off, v);
            return;
        }
        me_write(s, off, (*r & ~bytemask) | (v & bytemask));
        return;
    case S32K3_SYSREGS_RTC:
        if (off == RTC_RTCS) {
            rtc_write(s, off, v & bytemask);
        } else {
            rtc_write(s, off, (*r & ~bytemask) | (v & bytemask));
        }
        return;
    case S32K3_SYSREGS_SXOSC:
        if (off == SXOSC_CTRL) {
            *r = (*r & ~bytemask) | (v & bytemask);
            s->regs[SXOSC_STAT >> 2] = (*r & SXOSC_CTRL_OSCON) ? SXOSC_STAT_OSC : 0;
            return;
        }
        break;
    default:
        break;
    }
    *r = (*r & ~bytemask) | (v & bytemask);
}

static uint64_t sysregs_read(void *opaque, hwaddr offset, unsigned size)
{
    S32K3SysRegsState *s = opaque;
    uint32_t v, mask = size == 4 ? 0xffffffffu : (1u << (size * 8)) - 1;
    unsigned shift = (offset & 3) * 8;

    if (s->module == S32K3_SYSREGS_MSCM && offset >= MSCM_IRSPRC_BASE) {
        hwaddr idx = (offset - MSCM_IRSPRC_BASE) / 2;

        if (idx < S32K3_MSCM_NUM_IRSPRC && size == 2 && !(offset & 1)) {
            return s->irsprc[idx];
        }
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k3.mscm: bad IRSPRC read size %u @0x%" HWADDR_PRIx
                      "\n", size, offset);
        return 0;
    }
    v = sysregs_read32(s, offset & ~3ull);
    return (v >> shift) & mask;
}

static void sysregs_write(void *opaque, hwaddr offset, uint64_t value,
                          unsigned size)
{
    S32K3SysRegsState *s = opaque;
    uint32_t mask = size == 4 ? 0xffffffffu : (1u << (size * 8)) - 1;
    unsigned shift = (offset & 3) * 8;

    if (s->module == S32K3_SYSREGS_MSCM && offset >= MSCM_IRSPRC_BASE) {
        hwaddr idx = (offset - MSCM_IRSPRC_BASE) / 2;

        if (idx < S32K3_MSCM_NUM_IRSPRC && size == 2 && !(offset & 1)) {
            if (!(s->irsprc[idx] & MSCM_IRSPRC_LOCK)) {
                s->irsprc[idx] = value & 0x800f;
                mscm_route(s, idx);
            }
            return;
        }
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k3.mscm: bad IRSPRC write size %u @0x%" HWADDR_PRIx
                      "\n", size, offset);
        return;
    }
    sysregs_write32(s, offset & ~3ull, (uint32_t)value << shift, mask << shift);
}

static const MemoryRegionOps sysregs_ops = {
    .read = sysregs_read,
    .write = sysregs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
};

/* ---- QOM -------------------------------------------------------------- */

static void sysregs_reset_hold(Object *obj, ResetType type)
{
    S32K3SysRegsState *s = S32K3_SYSREGS(obj);
    const S32K3SysRegsTable *t = &s32k3_tables[s->module];
    uint32_t keep_des = s->regs[RGM_DES >> 2], keep_fes = s->regs[RGM_FES >> 2];
    unsigned i;

    memset(s->regs, 0, sizeof(s->regs));
    for (i = 0; i < t->count; i++) {
        s->regs[t->regs[i].offset >> 2] = t->regs[i].reset;
    }
    s->key_armed = false;
    s->stcu_unlock = 0;
    s->rtc_running = false;
    s->rtc_ticks_at_pause = 0;
    s->api_armed = false;
    if (s->timer) {
        timer_del(s->timer);
    }
    for (i = 0; i < S32K3_MSCM_NUM_IRSPRC; i++) {
        s->irsprc[i] = s->irsprc_reset & 0xf;
        if (s->module == S32K3_SYSREGS_MSCM) {
            mscm_route(s, i);
        }
    }
    if (s->module == S32K3_SYSREGS_MSCM) {
        /*
         * CPxCFG2 (RM 7.6.3.7): DTCMSZ/ITCMSZ = 8/7 (64 KB / 32 KB) in
         * decoupled mode; CM7_0 in lockstep mode doubles to 9/8 (128 / 64 KB).
         */
        for (i = 0; i < 4; i++) {
            s->regs[(0x34 + 0x20 * i) >> 2] =
                (s->lockstep && i == 0) ? 0x09080000 : 0x08070000;
        }
        s->regs[0x14 >> 2] = s->regs[0x34 >> 2];
    }
    if (s->module == S32K3_SYSREGS_DCM && s->lockstep) {
        s->regs[S32K3_DCM_DCMROF19 >> 2] |= S32K3_DCM_DCMROF19_LOCK;
    }
    if (s->module == S32K3_SYSREGS_MC_RGM) {
        /* Reset history: DES[F_POR] at power-on, then what MC_ME recorded. */
        if (!s->por_done) {
            s->regs[RGM_DES >> 2] = 1;
            s->por_done = true;
        } else {
            /* DES/FES are only cleared by power-on reset or W1C. */
            s->regs[RGM_DES >> 2] = keep_des;
            s->regs[RGM_FES >> 2] = keep_fes;
        }
        s->regs[RGM_DES >> 2] |= s->pending_des;
        s->regs[RGM_FES >> 2] |= s->pending_fes;
        s->pending_des = s->pending_fes = 0;
    }
    if (s->module == S32K3_SYSREGS_RTC) {
        qemu_set_irq(s->irq, 0);
    }
}

static void sysregs_realize(DeviceState *dev, Error **errp)
{
    S32K3SysRegsState *s = S32K3_SYSREGS(dev);

    if (s->module >= S32K3_SYSREGS_NUM_MODULES) {
        error_setg(errp, "s32k3-sysregs: invalid module %u", s->module);
        return;
    }
    memory_region_init_io(&s->mmio, OBJECT(dev), &sysregs_ops, s,
                          s32k3_tables[s->module].name, S32K3_SYSREGS_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mmio);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, rtc_timer_cb, s);
    if (s->module == S32K3_SYSREGS_MC_ME) {
        qdev_init_gpio_out_named(dev, s->me_core_cce, "core-cce",
                                 S32K3_ME_NUM_CORES);
    }
    if (s->module == S32K3_SYSREGS_DCM) {
        qdev_init_gpio_out_named(dev, s->cpuwait, "cpuwait", 4);
    }
    if (s->module == S32K3_SYSREGS_MSCM) {
        unsigned c;
        char name[16];

        qdev_init_gpio_in_named(dev, mscm_irq_in, "irq-in",
                                S32K3_MSCM_NUM_IRSPRC);
        for (c = 0; c < 4; c++) {
            snprintf(name, sizeof(name), "core-irq-%u", c);
            qdev_init_gpio_out_named(dev, s->core_irq[c], name,
                                     S32K3_MSCM_NUM_IRSPRC);
        }
    }
}

static const Property sysregs_props[] = {
    DEFINE_PROP_UINT32("module", S32K3SysRegsState, module, 0),
    DEFINE_PROP_BOOL("lockstep", S32K3SysRegsState, lockstep, false),
    DEFINE_PROP_UINT32("irsprc-reset", S32K3SysRegsState, irsprc_reset,
                       MSCM_IRSPRC_RESET),
    DEFINE_PROP_LINK("rgm", S32K3SysRegsState, rgm, TYPE_S32K3_SYSREGS,
                     S32K3SysRegsState *),
};

static void sysregs_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = sysregs_realize;
    dc->desc = "S32K3 system register block (MSCM/MC_RGM/DCM/RTC/SXOSC/MC_ME/CONFIG_GPR)";
    device_class_set_props(dc, sysregs_props);
    rc->phases.hold = sysregs_reset_hold;
}

static const TypeInfo sysregs_info = {
    .name = TYPE_S32K3_SYSREGS,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(S32K3SysRegsState),
    .class_init = sysregs_class_init,
};

static void sysregs_register_types(void)
{
    type_register_static(&sysregs_info);
}

type_init(sysregs_register_types)
