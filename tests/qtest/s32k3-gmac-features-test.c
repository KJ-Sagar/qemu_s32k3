/* S32K3 EQOS register-level feature coverage. RM-checked, no silicon comparison. */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bitops.h"

#define BASE 0x40484000u
#define CFG 0x000
#define MDIOA 0x200
#define MDIOD 0x204
#define PTP_TCR 0x700
#define PTP_SSIR 0x704
#define PTP_STSR 0x708
#define PTP_STNSR 0x70c
#define PTP_STSUR 0x710
#define PTP_STNSUR 0x714
#define MAC_CONFIG_IPC BIT(27)
#define MDIO_GB BIT(0)
#define MDIO_C45E BIT(1)
#define MDIO_GOC_WRITE (1u << 2)
#define MDIO_GOC_READ (3u << 2)
#define MDIO_GOC_POST (2u << 2)
#define MDIO_PA(p) ((uint32_t)(p) << 21)
#define MDIO_DEV(d) ((uint32_t)(d) << 16)

static QTestState *start(const void *opaque)
{
    const char *machine = opaque;
    return qtest_initf("-machine %s", machine);
}

static uint32_t r(QTestState *q, uint32_t off)
{
    return qtest_readl(q, BASE + off);
}

static void w(QTestState *q, uint32_t off, uint32_t value)
{
    qtest_writel(q, BASE + off, value);
}

static uint16_t c45_read(QTestState *q, unsigned dev, unsigned reg)
{
    w(q, MDIOD, reg << 16);
    w(q, MDIOA, MDIO_GB | MDIO_C45E | MDIO_GOC_READ | MDIO_PA(0) |
      MDIO_DEV(dev));
    return r(q, MDIOD);
}

static void c45_write(QTestState *q, unsigned dev, unsigned reg, uint16_t value)
{
    w(q, MDIOD, (reg << 16) | value);
    w(q, MDIOA, MDIO_GB | MDIO_C45E | MDIO_GOC_WRITE | MDIO_PA(0) |
      MDIO_DEV(dev));
}

static void test_c45_standard(const void *opaque)
{
    QTestState *q = start(opaque);
    g_assert_cmphex(c45_read(q, 1, 1), ==, 4);
    g_assert_cmphex(c45_read(q, 3, 1), ==, 4);
    g_assert_cmphex(c45_read(q, 7, 1), ==, 4);
    qtest_quit(q);
}

static void test_c45_storage(const void *opaque)
{
    QTestState *q = start(opaque);
    c45_write(q, 30, 12, 0x1234);
    g_assert_cmphex(c45_read(q, 30, 12), ==, 0x1234);
    c45_write(q, 31, 31, 0xabcd);
    g_assert_cmphex(c45_read(q, 31, 31), ==, 0xabcd);
    qtest_quit(q);
}

static void test_c22_coexistence(const void *opaque)
{
    QTestState *q = start(opaque);
    w(q, MDIOD, 0x55aa);
    w(q, MDIOA, MDIO_GB | (4u << 16) | MDIO_GOC_WRITE);
    w(q, MDIOA, MDIO_GB | (3u << 16) | MDIO_GOC_READ);
    g_assert_cmphex(r(q, MDIOD) & 0xffff, ==, 0x5e6a);
    qtest_quit(q);
}

static void test_ptp_live(const void *opaque)
{
    QTestState *q = start(opaque);
    uint32_t a, b;
    w(q, PTP_TCR, BIT(0));
    a = r(q, PTP_STNSR);
    qtest_clock_step(q, 1000000);
    b = r(q, PTP_STNSR);
    g_assert_cmpuint(b, >=, a);
    qtest_quit(q);
}

static void test_ptp_set_update(const void *opaque)
{
    QTestState *q = start(opaque);
    w(q, PTP_STSR, 7);
    w(q, PTP_STNSR, 123);
    g_assert_cmphex(r(q, PTP_STSR), ==, 7);
    g_assert_cmphex(r(q, PTP_STNSR), >=, 123);
    w(q, PTP_STSUR, 9);
    w(q, PTP_STNSUR, 456);
    g_assert_cmphex(r(q, PTP_STSUR), ==, 9);
    qtest_quit(q);
}

static void test_checksum_control(const void *opaque)
{
    QTestState *q = start(opaque);
    w(q, CFG, MAC_CONFIG_IPC);
    g_assert_true(r(q, CFG) & MAC_CONFIG_IPC);
    qtest_quit(q);
}

static void test_vlan_register_state(const void *opaque)
{
    QTestState *q = start(opaque);
    w(q, 0x50, 0x00001234);
    g_assert_cmphex(r(q, 0x50), ==, 0x1234);
    w(q, 0x58, BIT(16) | 0x88a8);
    g_assert_cmphex(r(q, 0x58), ==, BIT(16) | 0x88a8);
    qtest_quit(q);
}

static void test_tsn_register_state(const void *opaque)
{
    QTestState *q = start(opaque);
    w(q, 0xc00, 0x00000003);
    g_assert_cmphex(r(q, 0xc00), ==, 3);
    w(q, 0x1000, 0x12345678);
    g_assert_cmphex(r(q, 0x1000), ==, 0x12345678);
    qtest_quit(q);
}

static void add_machine(const char *machine)
{
    static const struct { const char *name; void (*fn)(const void *); } tests[] = {
        { "c45-standard", test_c45_standard }, { "c45-storage", test_c45_storage },
        { "c22-coexistence", test_c22_coexistence }, { "ptp-live", test_ptp_live },
        { "ptp-set-update", test_ptp_set_update }, { "checksum-control", test_checksum_control },
        { "vlan-register-state", test_vlan_register_state }, { "tsn-register-state", test_tsn_register_state },
    };
    for (size_t i = 0; i < G_N_ELEMENTS(tests); i++) {
        g_autofree char *path = g_strdup_printf("%s/gmac-features/%s", machine, tests[i].name);
        qtest_add_data_func(path, machine, tests[i].fn);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    add_machine("s32k388");
    add_machine("s32k389");
    return g_test_run();
}
