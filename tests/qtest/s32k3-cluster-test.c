/*
 * S32K388/S32K389 four-core Cortex-M7 cluster: core count, per-core TCM,
 * lockstep configuration and status, IVT/MC_ME/CPUWAIT core release.
 *
 * Results are RM-checked (7.6.3.7 CPxCFG2, 31.11, 46.7 MC_ME, table 206 IVT);
 * there is no silicon comparison.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qemu/bswap.h"
#include "qemu/bitops.h"

#define FLASH_BASE      0x00400000u
#define IMAGE_SIZE      0x4000
#define IVT_TAG         0x5aa55aa5u
#define RESULT_ADDR     0x20400000u
#define STACK_TOP       0x20400800u
#define MSCM_BASE       0x40260000u
#define DCM_BASE        0x402ac000u
#define MC_ME_BASE      0x402dc000u
#define DCMROD3         (DCM_BASE + 0x208)
#define DCMROF19        (DCM_BASE + 0x348)
#define DCMRWF4         (DCM_BASE + 0x60c)
#define VT_OFS          0x1000

static const char *const machines[] = { "s32k388", "s32k389" };

/* MC_ME core index driving each CM7: CM7_2 = CORE4, CM7_3 = CORE3 (RM). */
static const unsigned me_core[4] = { 0, 1, 4, 3 };

static void put32(uint8_t *image, size_t off, uint32_t value)
{
    value = cpu_to_le32(value);
    memcpy(image + off, &value, sizeof(value));
}

/*
 * Reset handler: result[MSCM.CPXNUM] = CPXNUM + 1, then spin.  CPXNUM tells
 * which core executed it.
 */
static void put_core_probe(uint8_t *image, size_t table_off)
{
    static const uint16_t code[] = {
        0x4803,             /* ldr r0, [pc, #12]  ; =MSCM CPXNUM */
        0x6801,             /* ldr r1, [r0] */
        0x4a03,             /* ldr r2, [pc, #12]  ; =RESULT_ADDR */
        0xeb02, 0x0281,     /* add.w r2, r2, r1, lsl #2 */
        0x3101,             /* adds r1, #1 */
        0x6011,             /* str r1, [r2] */
        0xe7fe,             /* b . */
    };
    size_t code_off = table_off + 0x80;
    unsigned i;

    put32(image, table_off + 0x0, STACK_TOP);
    put32(image, table_off + 0x4, (FLASH_BASE + code_off) | 1);
    for (i = 0; i < G_N_ELEMENTS(code); i++) {
        image[code_off + 2 * i] = code[i] & 0xff;
        image[code_off + 2 * i + 1] = code[i] >> 8;
    }
    put32(image, code_off + 0x10, MSCM_BASE + 0x04);
    put32(image, code_off + 0x14, RESULT_ADDR);
}

/* IVT with boot configuration @cfg and every core booting from VT_OFS. */
static void put_ivt(uint8_t *image, uint32_t cfg)
{
    put32(image, 0x00, IVT_TAG);
    put32(image, 0x04, cfg);
    put32(image, 0x0c, FLASH_BASE + VT_OFS);
    put32(image, 0x14, FLASH_BASE + VT_OFS);
    put32(image, 0x1c, FLASH_BASE + VT_OFS);
    put32(image, 0x28, FLASH_BASE + VT_OFS);
    put_core_probe(image, VT_OFS);
}

static QTestState *start_image(const char *machine, const char *opts,
                               const uint8_t *image)
{
    g_autofree char *path = NULL;
    g_autofree char *args = NULL;
    GError *error = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("s32k3-cluster-XXXXXX", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    g_assert_true(g_file_set_contents(path, (const gchar *)image, IMAGE_SIZE,
                                      &error));
    args = g_strdup_printf("-machine %s%s -kernel %s -accel tcg", machine,
                           opts, path);
    qts = qtest_init(args);
    g_assert_cmpint(remove(path), ==, 0);
    return qts;
}

static bool wait_result(QTestState *qts, unsigned core, bool expect)
{
    unsigned tries;

    for (tries = 0; tries < (expect ? 3000 : 300); tries++) {
        if (qtest_readl(qts, RESULT_ADDR + 4 * core) == core + 1) {
            return true;
        }
        g_usleep(1000);
    }
    return false;
}

static void me_release_core(QTestState *qts, unsigned cm7, bool enable)
{
    uint32_t base = MC_ME_BASE + 0x140 + 0x20 * me_core[cm7];

    qtest_writel(qts, base + 0x0c, FLASH_BASE + VT_OFS);     /* ADDR */
    qtest_writel(qts, base + 0x0, enable);                    /* PCONF.CCE */
    qtest_writel(qts, base + 0x4, 1);                         /* PUPD */
    qtest_writel(qts, MC_ME_BASE + 0x0, 0x5af0);
    qtest_writel(qts, MC_ME_BASE + 0x0, 0xa50f);
}

static unsigned count_cpus(QTestState *qts)
{
    QDict *resp = qtest_qmp(qts, "{ 'execute': 'query-cpus-fast' }");
    unsigned n = qlist_size(qdict_get_qlist(resp, "return"));

    qobject_unref(resp);
    return n;
}

/* Is the byte at @addr writable and readable back? */
static bool mem_present(QTestState *qts, uint32_t addr)
{
    qtest_writeb(qts, addr, 0x5a);
    return qtest_readb(qts, addr) == 0x5a;
}

static void test_core_count(const void *machine)
{
    QTestState *qts = qtest_init(g_strdup_printf("-machine %s",
                                                 (const char *)machine));

    g_assert_cmpuint(count_cpus(qts), ==, 4);
    qtest_quit(qts);
}

static void test_tcm_decoupled(const void *machine)
{
    QTestState *qts = qtest_init(g_strdup_printf("-machine %s",
                                                 (const char *)machine));
    unsigned c;

    /* Core 0 local view: 32 KB ITCM at 0, 64 KB DTCM at 0x20000000. */
    g_assert_true(mem_present(qts, 0x00007fff));
    g_assert_false(mem_present(qts, 0x00008000));
    g_assert_true(mem_present(qts, 0x2000ffff));
    g_assert_false(mem_present(qts, 0x20010000));
    /* Backdoor aliases of every core; sizes follow the workbook. */
    for (c = 0; c < 4; c++) {
        uint32_t it = 0x11000000 + 0x400000 * c;
        uint32_t dt = 0x21000000 + 0x400000 * c;

        g_assert_true(mem_present(qts, it + 0x7fff));
        g_assert_false(mem_present(qts, it + 0x8000));
        g_assert_true(mem_present(qts, dt + 0xffff));
        g_assert_false(mem_present(qts, dt + 0x10000));
    }
    /* TCMs are private per core: core 1's ITCM is not core 0's. */
    qtest_writeb(qts, 0x11000000, 0x11);
    qtest_writeb(qts, 0x11400000, 0x22);
    g_assert_cmphex(qtest_readb(qts, 0x00000000), ==, 0x11);
    g_assert_cmphex(qtest_readb(qts, 0x11000000), ==, 0x11);
    g_assert_cmphex(qtest_readb(qts, 0x11400000), ==, 0x22);
    qtest_quit(qts);
}

static void test_status_decoupled(const void *machine)
{
    QTestState *qts = qtest_init(g_strdup_printf("-machine %s",
                                                 (const char *)machine));
    unsigned c;

    /* CPxCFG2: DTCMSZ=8 (64 KB), ITCMSZ=7 (32 KB) on every core. */
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x14), ==, 0x08070000);
    for (c = 0; c < 4; c++) {
        g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x34 + 0x20 * c), ==,
                        0x08070000);
    }
    g_assert_cmphex(qtest_readl(qts, DCMROF19) & BIT(29), ==, 0);
    g_assert_cmphex(qtest_readl(qts, DCMROD3) & (BIT(3) | BIT(4)), ==, 0);
    /* lockstep-fault needs lockstep. */
    {
        QDict *r = qtest_qmp(qts, "{ 'execute': 'qom-set', 'arguments': "
                             "{ 'path': '/machine', 'property': "
                             "'lockstep-fault', 'value': true } }");
        g_assert_true(qdict_haskey(r, "error"));
        qobject_unref(r);
    }
    qtest_quit(qts);
}

static void test_lockstep(const void *machine)
{
    QTestState *qts = qtest_init(g_strdup_printf("-machine %s,lockstep=on",
                                                 (const char *)machine));
    QDict *r;

    g_assert_cmpuint(count_cpus(qts), ==, 4);
    /* CM7_0 TCM doubles: 64 KB ITCM, 128 KB DTCM; CM7_1 (checker) has none. */
    g_assert_true(mem_present(qts, 0x0000ffff));
    g_assert_false(mem_present(qts, 0x00010000));
    g_assert_true(mem_present(qts, 0x2001ffff));
    g_assert_false(mem_present(qts, 0x20020000));
    g_assert_true(mem_present(qts, 0x1100ffff));
    g_assert_true(mem_present(qts, 0x2101ffff));
    g_assert_false(mem_present(qts, 0x11400000));
    g_assert_false(mem_present(qts, 0x21400000));
    /* CM7_2 and CM7_3 keep the decoupled sizes. */
    g_assert_true(mem_present(qts, 0x11807fff));
    g_assert_false(mem_present(qts, 0x11808000));
    g_assert_true(mem_present(qts, 0x11c07fff));

    /* CP0CFG2: DTCMSZ=9 / ITCMSZ=8; the other cores stay 8 / 7. */
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x14), ==, 0x09080000);
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x34), ==, 0x09080000);
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x54), ==, 0x08070000);
    g_assert_cmphex(qtest_readl(qts, MSCM_BASE + 0x74), ==, 0x08070000);
    /* DCMROF19[LOCKSTEP_EN] reports the mode; the RCCU alarm starts clear. */
    g_assert_cmphex(qtest_readl(qts, DCMROF19), ==, 0x60000000);
    g_assert_cmphex(qtest_readl(qts, DCMROD3) & BIT(3), ==, 0);
    r = qtest_qmp(qts, "{ 'execute': 'qom-set', 'arguments': "
                  "{ 'path': '/machine', 'property': 'lockstep-fault', "
                  "'value': true } }");
    g_assert_true(qdict_haskey(r, "return"));
    qobject_unref(r);
    g_assert_cmphex(qtest_readl(qts, DCMROD3) & BIT(3), ==, BIT(3));
    qtest_quit(qts);
}

static void test_ivt_boot_cores(const void *machine)
{
    uint8_t image[IMAGE_SIZE] = { 0 };
    QTestState *qts;

    /* Boot config 1: only CM7_0 enabled (all shipped sample ELFs). */
    put_ivt(image, 1);
    qts = start_image(machine, "", image);
    g_assert_true(wait_result(qts, 0, true));
    g_assert_false(wait_result(qts, 1, false));
    g_assert_false(wait_result(qts, 2, false));
    g_assert_false(wait_result(qts, 3, false));
    qtest_quit(qts);

    /* CM7_0/1/2/3_ENABLE = bits 0/1/2/8: all four cores start. */
    put_ivt(image, BIT(0) | BIT(1) | BIT(2) | BIT(8));
    qts = start_image(machine, "", image);
    for (unsigned c = 0; c < 4; c++) {
        g_assert_true(wait_result(qts, c, true));
    }
    qtest_quit(qts);

    /* Only CM7_3. */
    put_ivt(image, BIT(0) | BIT(8));
    qts = start_image(machine, "", image);
    g_assert_true(wait_result(qts, 0, true));
    g_assert_true(wait_result(qts, 3, true));
    g_assert_false(wait_result(qts, 1, false));
    g_assert_false(wait_result(qts, 2, false));
    qtest_quit(qts);
}

static void test_mc_me_release(const void *machine)
{
    uint8_t image[IMAGE_SIZE] = { 0 };
    QTestState *qts;

    put_ivt(image, 1);
    qts = start_image(machine, "", image);
    g_assert_true(wait_result(qts, 0, true));
    for (unsigned c = 1; c < 4; c++) {
        g_assert_false(wait_result(qts, c, false));
    }
    /* Software releases the cores through MC_ME PRTN0_COREn_PCONF[CCE]. */
    for (unsigned c = 1; c < 4; c++) {
        me_release_core(qts, c, true);
        g_assert_true(wait_result(qts, c, true));
    }
    qtest_quit(qts);
}

static void test_cpuwait(const void *machine)
{
    uint8_t image[IMAGE_SIZE] = { 0 };
    QTestState *qts;

    put_ivt(image, 1);
    qts = start_image(machine, "", image);
    g_assert_true(wait_result(qts, 0, true));

    /* CM7_1 CPUWAIT (DCMRWF4 bit 18) holds a released core in wait. */
    qtest_writel(qts, DCMRWF4, BIT(18));
    me_release_core(qts, 1, true);
    g_assert_false(wait_result(qts, 1, false));
    qtest_writel(qts, DCMRWF4, 0);
    g_assert_true(wait_result(qts, 1, true));
    qtest_quit(qts);
}

static void test_lockstep_checker_not_started(const void *machine)
{
    uint8_t image[IMAGE_SIZE] = { 0 };
    QTestState *qts;

    /* The checker core never runs, even if the IVT enables it. */
    put_ivt(image, BIT(0) | BIT(1) | BIT(2));
    qts = start_image(machine, ",lockstep=on", image);
    g_assert_true(wait_result(qts, 0, true));
    g_assert_true(wait_result(qts, 2, true));
    g_assert_false(wait_result(qts, 1, false));
    me_release_core(qts, 1, true);
    g_assert_false(wait_result(qts, 1, false));
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*fn)(const void *);
    } tests[] = {
        { "core-count", test_core_count },
        { "tcm-decoupled", test_tcm_decoupled },
        { "status-decoupled", test_status_decoupled },
        { "lockstep", test_lockstep },
        { "ivt-boot-cores", test_ivt_boot_cores },
        { "mc-me-release", test_mc_me_release },
        { "cpuwait", test_cpuwait },
        { "lockstep-checker-held", test_lockstep_checker_not_started },
    };

    g_test_init(&argc, &argv, NULL);
    for (unsigned m = 0; m < G_N_ELEMENTS(machines); m++) {
        for (unsigned t = 0; t < G_N_ELEMENTS(tests); t++) {
            g_autofree char *path = g_strdup_printf("%s/cluster/%s",
                                                    machines[m],
                                                    tests[t].name);

            qtest_add_data_func(path, machines[m],
                                (void (*)(const void *))tests[t].fn);
        }
    }
    return g_test_run();
}
