/*
 * S32K388/S32K389 system register blocks (STCU2 on both): MSCM, MC_RGM, DCM_GPR, RTC, SXOSC, MC_ME,
 * Configuration_GPR (0x4039C064) and SIUL2 pad presence.
 *
 * Expected reset values come from the S32K3xx reference manual register
 * tables (see scripts/gen_s32k3_sysreg_tables.py).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bitops.h"

#define MSCM_BASE       0x40260000
#define RTC_BASE        0x40288000
#define MC_RGM_BASE     0x4028c000
#define SIUL2_BASE      0x40290000
#define DCM_BASE        0x402ac000
#define SXOSC_BASE      0x402cc000
#define MC_ME_BASE      0x402dc000
#define CONFIG_GPR_BASE 0x4039c000

#define RTC_IRQ         102

static QTestState *start(void)
{
    return qtest_init("-machine s32k388");
}

#define STCU_BASE       0x403a0000
#define STCU_KEY1       0x753f924e
#define STCU_KEY2       0x8ac06db1

static void test_config_gpr(void)
{
    QTestState *qts = start();

    /* Previously an unimplemented read: CONFIG_REG_GPR, RM 36.5.13. */
    g_assert_cmphex(qtest_readl(qts, CONFIG_GPR_BASE + 0x64), ==, 0xa0000003);
    qtest_writel(qts, CONFIG_GPR_BASE + 0x64, 0xa0000007);
    g_assert_cmphex(qtest_readl(qts, CONFIG_GPR_BASE + 0x64), ==, 0xa0000007);
    qtest_quit(qts);
}

static void test_mscm(void)
{
    QTestState *qts = start();

    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x0c), ==, 0x06020604);
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x20), ==, 0x434d3730);
    /* Core 0 is the only CPU doing qtest accesses: CPXNUM == 0. */
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x04), ==, 0);

    /* IRSPRCn: 16-bit registers, reset 0x1 (core 0 only, see cluster), LOCK bit 15 freezes them. */
    g_assert_cmphex(qtest_readw(qts, MSCM_BASE + 0x880 + 2 * 10), ==, 0x1);
    qtest_writew(qts, MSCM_BASE + 0x880 + 2 * 10, 0x0001);
    g_assert_cmphex(qtest_readw(qts, MSCM_BASE + 0x880 + 2 * 10), ==, 0x1);
    qtest_writew(qts, MSCM_BASE + 0x880 + 2 * 10, 0x8003);
    g_assert_cmphex(qtest_readw(qts, MSCM_BASE + 0x880 + 2 * 10), ==, 0x8003);
    qtest_writew(qts, MSCM_BASE + 0x880 + 2 * 10, 0x000f);
    g_assert_cmphex(qtest_readw(qts, MSCM_BASE + 0x880 + 2 * 10), ==, 0x8003);
    /* Neighbour untouched. */
    g_assert_cmphex(qtest_readw(qts, MSCM_BASE + 0x880 + 2 * 11), ==, 0x1);
    qtest_quit(qts);
}

static void test_mc_rgm(void)
{
    QTestState *qts = start();

    /* Power-on reset is recorded in DES[F_POR]; W1C clears it. */
    g_assert_cmphex(qtest_readl(qts, MC_RGM_BASE + 0x00), ==, 1);
    g_assert_cmphex(qtest_readl(qts, MC_RGM_BASE + 0x18), ==, 0xf);
    qtest_writel(qts, MC_RGM_BASE + 0x00, 0);       /* writing 0 keeps it */
    g_assert_cmphex(qtest_readl(qts, MC_RGM_BASE + 0x00), ==, 1);
    qtest_writel(qts, MC_RGM_BASE + 0x00, 1);
    g_assert_cmphex(qtest_readl(qts, MC_RGM_BASE + 0x00), ==, 0);
    qtest_quit(qts);
}

/* STCU2 (RM ch. 54): reset values, SKC unlock, CFG.WRP, RUNSW, INVPSW. */
static void check_stcu2(const char *machine)
{
    char *args = g_strdup_printf("-machine %s", machine);
    QTestState *qts = qtest_init(args);

    g_free(args);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x14), ==, 0xffff);   /* WDG */
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x220), ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x0c), ==, 0);

    /* Locked: writes are ignored until key1 then key2 are written. */
    qtest_writel(qts, STCU_BASE + 0x2200, 0x1234);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x2200), ==, 0);
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY2);          /* wrong order */
    qtest_writel(qts, STCU_BASE + 0x2200, 0x1234);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x2200), ==, 0);
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY1);
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY2);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x08), ==, 0);    /* SKC RAZ */
    qtest_writel(qts, STCU_BASE + 0x2200, 0x1234);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x2200), ==, 0x1234);

    /* Valid first pointer (LBIST0): the run completes and reports PASS. */
    qtest_writel(qts, STCU_BASE + 0x0c, 0);
    qtest_writel(qts, STCU_BASE + 0x04, 1);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x04) & 1, ==, 0);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x4c), ==, 1);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x5c), ==, 1);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x24), ==, 0);
    /* The lock re-arms at the end of a run. */
    qtest_writel(qts, STCU_BASE + 0x2200, 0x5678);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x2200), ==, 0x1234);

    /* Invalid first pointer sets ERR_STAT[INVPSW]; MBIST3 is valid. */
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY1);
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY2);
    qtest_writel(qts, STCU_BASE + 0x0c, 5u << 21);
    qtest_writel(qts, STCU_BASE + 0x04, 1);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x24), ==, 1u << 16);
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY1);
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY2);
    qtest_writel(qts, STCU_BASE + 0x0c, (0x80u + 3) << 21);
    qtest_writel(qts, STCU_BASE + 0x04, 1);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x24), ==, 0);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x10c), ==, 1u << 3);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x14c), ==, 1u << 3);

    /* CFG.WRP blocks every other register until it is cleared again. */
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY1);
    qtest_writel(qts, STCU_BASE + 0x08, STCU_KEY2);
    qtest_writel(qts, STCU_BASE + 0x0c, 0x100);
    qtest_writel(qts, STCU_BASE + 0x2200, 0x1);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x2200), ==, 0x1234);
    qtest_writel(qts, STCU_BASE + 0x0c, 0x0);
    qtest_writel(qts, STCU_BASE + 0x2200, 0x1);
    g_assert_cmphex(qtest_readl(qts, STCU_BASE + 0x2200), ==, 0x1);
    qtest_quit(qts);
}

/* Blocks added to S32K389 with the shared RM-table model. */
static void test_s32k389_system_blocks(void)
{
    QTestState *qts = qtest_init("-machine s32k389");

    g_assert_cmphex(qtest_readl(qts, CONFIG_GPR_BASE + 0x64), ==, 0xa0000003);
    g_assert_cmphex(qtest_readl(qts, MC_RGM_BASE + 0x00), ==, 1);   /* F_POR */
    qtest_writel(qts, MC_RGM_BASE + 0x00, 1);
    g_assert_cmphex(qtest_readl(qts, MC_RGM_BASE + 0x00), ==, 0);
    /* MSCM: shared model; CPXNUM for the observing core, 4 cores' TYPE words. */
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x04), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x80), ==, 0x434d3733);
    qtest_quit(qts);
}

static void test_stcu2_s32k388(void)
{
    check_stcu2("s32k388");
}

static void test_stcu2_s32k389(void)
{
    check_stcu2("s32k389");
}

static void test_dcm(void)
{
    QTestState *qts = start();

    g_assert_cmphex(qtest_readl(qts, DCM_BASE + 0x508), ==, 0xfffffbff);
    qtest_quit(qts);
}

static void test_sxosc(void)
{
    QTestState *qts = start();

    g_assert_cmphex(qtest_readl(qts, SXOSC_BASE + 0x00), ==, 0x007d0000);
    g_assert_cmphex(qtest_readl(qts, SXOSC_BASE + 0x04), ==, 0);
    qtest_writel(qts, SXOSC_BASE + 0x00, 0x007d0001);       /* OSCON */
    g_assert_cmphex(qtest_readl(qts, SXOSC_BASE + 0x04), ==, 0x80000000);
    qtest_writel(qts, SXOSC_BASE + 0x00, 0x007d0000);
    g_assert_cmphex(qtest_readl(qts, SXOSC_BASE + 0x04), ==, 0);
    qtest_quit(qts);
}

static void me_key_sequence(QTestState *qts)
{
    qtest_writel(qts, MC_ME_BASE + 0x00, 0x5af0);
    qtest_writel(qts, MC_ME_BASE + 0x00, 0xa50f);
}

static void test_mc_me(void)
{
    QTestState *qts = start();
    const uint32_t prtn1 = MC_ME_BASE + 0x300;

    g_assert_cmphex(qtest_readl(qts, MC_ME_BASE + 0x00), ==, 0x5af0);
    g_assert_cmphex(qtest_readl(qts, MC_ME_BASE + 0x310), ==, 0x5e3f0007);
    g_assert_cmphex(qtest_readl(qts, MC_ME_BASE + 0x510), ==, 0x0600000f);
    g_assert_cmphex(qtest_readl(qts, MC_ME_BASE + 0x308), ==, 1);

    /* A request without the key sequence has no effect. */
    qtest_writel(qts, prtn1 + 0x00, 0);             /* PRTN1_PCONF: off */
    qtest_writel(qts, prtn1 + 0x04, 1);             /* PRTN1_PUPD */
    g_assert_cmphex(qtest_readl(qts, prtn1 + 0x08), ==, 1);
    g_assert_cmphex(qtest_readl(qts, prtn1 + 0x10), ==, 0x5e3f0007);

    /* A lone first key write must not arm the update either. */
    qtest_writel(qts, MC_ME_BASE + 0x00, 0x5af0);
    qtest_writel(qts, MC_ME_BASE + 0x00, 0x5af0);
    g_assert_cmphex(qtest_readl(qts, prtn1 + 0x10), ==, 0x5e3f0007);

    /* Armed state is visible as the inverted key on read-back. */
    g_assert_cmphex(qtest_readl(qts, MC_ME_BASE + 0x00), ==, 0xa50f);
    qtest_writel(qts, MC_ME_BASE + 0x00, 0xa50f);

    /* Key sequence done: partition 1 is off, PUPD self-cleared. */
    g_assert_cmphex(qtest_readl(qts, prtn1 + 0x10), ==, 0);
    g_assert_cmphex(qtest_readl(qts, prtn1 + 0x08) & 1, ==, 0);
    g_assert_cmphex(qtest_readl(qts, prtn1 + 0x04), ==, 0);

    /* Switch it back on: COFB status follows the CLKEN mask again. */
    qtest_writel(qts, prtn1 + 0x00, 1);
    qtest_writel(qts, prtn1 + 0x04, 1);
    me_key_sequence(qts);
    g_assert_cmphex(qtest_readl(qts, prtn1 + 0x10), ==, 0x5e3f0007);
    g_assert_cmphex(qtest_readl(qts, prtn1 + 0x08) & 1, ==, 1);
    qtest_quit(qts);
}

static void test_rtc(void)
{
    QTestState *qts = start();
    const uint32_t rtcc_cntn = BIT(31), rtcc_rtcie = BIT(30);
    const uint32_t rtcs_rtcf = BIT(29);

    qtest_irq_intercept_in(qts, "/machine/armv7m");
    g_assert_cmphex(qtest_readl(qts, RTC_BASE + 0x04), ==, 0);
    g_assert_cmpuint(qtest_readl(qts, RTC_BASE + 0x0c), ==, 0);

    /* CLKSEL=1 (SIRC, 32 kHz), compare at 100 ticks (~3.1 ms). */
    qtest_writel(qts, RTC_BASE + 0x14, 100);
    qtest_writel(qts, RTC_BASE + 0x04,
                 rtcc_cntn | rtcc_rtcie | (1u << 12));
    g_assert_false(qtest_get_irq(qts, RTC_IRQ));
    g_assert_cmphex(qtest_readl(qts, RTC_BASE + 0x08) & rtcs_rtcf, ==, 0);

    qtest_clock_step(qts, 1000000);                 /* 1 ms: not yet */
    g_assert_cmpuint(qtest_readl(qts, RTC_BASE + 0x0c), >, 0);
    g_assert_cmpuint(qtest_readl(qts, RTC_BASE + 0x0c), <, 100);
    g_assert_false(qtest_get_irq(qts, RTC_IRQ));

    qtest_clock_step(qts, 5000000);                 /* 6 ms total */
    g_assert_cmphex(qtest_readl(qts, RTC_BASE + 0x08) & rtcs_rtcf, ==,
                    rtcs_rtcf);
    g_assert_true(qtest_get_irq(qts, RTC_IRQ));

    qtest_writel(qts, RTC_BASE + 0x08, rtcs_rtcf);  /* W1C */
    g_assert_cmphex(qtest_readl(qts, RTC_BASE + 0x08) & rtcs_rtcf, ==, 0);
    g_assert_false(qtest_get_irq(qts, RTC_IRQ));

    /* CNTEN=0 resets the counter. */
    qtest_writel(qts, RTC_BASE + 0x04, 0);
    g_assert_cmpuint(qtest_readl(qts, RTC_BASE + 0x0c), ==, 0);
    qtest_quit(qts);
}

static void test_siul2_pads(void)
{
    QTestState *qts = start();
    const uint32_t mscr = SIUL2_BASE + 0x240;
    const uint32_t obe = BIT(21);
    unsigned absent[] = { 24, 25, 38, 39, 141, 237, 250, 323 };
    unsigned i;

    /* Present pads accept the output-buffer enable. */
    qtest_writel(qts, mscr + 4 * 5, obe);
    g_assert_cmphex(qtest_readl(qts, mscr + 4 * 5), ==, obe);
    qtest_writel(qts, mscr + 4 * 236, obe);         /* last S32K388 pad */
    g_assert_cmphex(qtest_readl(qts, mscr + 4 * 236), ==, obe);

    /*
     * S32K388_IOMUX has no pads 24, 25, 38, 39, 141 and stops at pad 236.
     * The MSCR for them is not writable: reads must stay 0 (for 237+ the
     * address is outside the S32K388 MSCR array altogether).
     */
    for (i = 0; i < G_N_ELEMENTS(absent); i++) {
        qtest_writel(qts, mscr + 4 * absent[i], obe);
        g_assert_cmphex(qtest_readl(qts, mscr + 4 * absent[i]), ==, 0);
    }
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("s32k388/sysregs/config-gpr-0x4039c064", test_config_gpr);
    qtest_add_func("s32k388/sysregs/mscm", test_mscm);
    qtest_add_func("s32k388/sysregs/mc-rgm", test_mc_rgm);
    qtest_add_func("s32k388/sysregs/dcm", test_dcm);
    qtest_add_func("s32k388/sysregs/sxosc", test_sxosc);
    qtest_add_func("s32k388/sysregs/mc-me", test_mc_me);
    qtest_add_func("s32k388/sysregs/rtc", test_rtc);
    qtest_add_func("s32k388/sysregs/stcu2", test_stcu2_s32k388);
    qtest_add_func("s32k389/sysregs/stcu2", test_stcu2_s32k389);
    qtest_add_func("s32k389/sysregs/system-blocks", test_s32k389_system_blocks);
    qtest_add_func("s32k388/siul2/pad-presence", test_siul2_pads);
    return g_test_run();
}
