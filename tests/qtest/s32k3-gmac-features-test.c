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
#define PHYIF 0xf8
#define INT_STATUS 0xac
#define INT_ENABLE 0xb4
#define PHYIF_LNKSTS BIT(19)
#define PHYIF_SPEED_MASK (3u << 17)
#define PHYIF_FULL BIT(16)
#define C22_GOC_WRITE (1u << 2)
#define C22_GOC_READ (3u << 2)
#define C22_PA(p) ((uint32_t)(p) << 21)
#define C22_REG(rg) ((uint32_t)(rg) << 16)
#define MII_BMCR 0
#define MII_BMSR 1
#define MII_ANAR 4
#define MII_ANLPAR 5
#define MII_BMCR_AUTOEN BIT(12)
#define MII_BMCR_ANRESTART BIT(9)
#define MII_BMCR_FD BIT(8)
#define MII_BMCR_SPEED100 BIT(13)
#define MII_BMCR_SPEED1000 BIT(6)
#define MII_BMCR_PDOWN BIT(11)
#define MII_BMSR_100TX_FD BIT(14)
#define MII_BMSR_AN_COMP BIT(5)
#define MII_BMSR_LINK BIT(2)
#define MII_ANAR_10FD BIT(6)
#define MII_ANAR_10HD BIT(5)
#define MII_ANAR_100FD BIT(8)
#define MII_ANAR_100HD BIT(7)
#define MII_ANAR_CSMACD BIT(0)
#define MII_ANLPAR_ACK BIT(14)
#define PHY_10HD BIT(0)
#define PHY_10FD BIT(1)
#define PHY_100HD BIT(2)
#define PHY_100FD BIT(3)
#define PHY_1000HD BIT(4)
#define PHY_1000FD BIT(5)
#define PHY_PAUSE BIT(6)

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

static uint16_t c22_read(QTestState *q, unsigned phy, unsigned reg)
{
    w(q, MDIOD, 0);
    w(q, MDIOA, MDIO_GB | C22_PA(phy) | C22_REG(reg) | C22_GOC_READ);
    return r(q, MDIOD);
}

static void c22_write(QTestState *q, unsigned phy, unsigned reg, uint16_t value)
{
    w(q, MDIOD, value);
    w(q, MDIOA, MDIO_GB | C22_PA(phy) | C22_REG(reg) | C22_GOC_WRITE);
}

static QTestState *start_props(const char *machine, const char *props)
{
    return qtest_initf("-machine %s -global npcm-gmac.s32k3-mode=true %s", machine, props);
}

static void test_phy_an_100fd(const void *opaque)
{
    QTestState *q = start_props(opaque, "-global npcm-gmac.phy-partner-abilities=40");
    c22_write(q, 0, MII_BMCR, MII_BMCR_AUTOEN | MII_BMCR_ANRESTART | MII_BMCR_FD);
    g_assert_cmpuint(c22_read(q, 0, MII_BMSR) & (MII_BMSR_AN_COMP | MII_BMSR_LINK), ==, 0);
    qtest_clock_step(q, 1000000);
    g_assert_cmpuint(c22_read(q, 0, MII_BMSR) & (MII_BMSR_AN_COMP | MII_BMSR_LINK), ==,
                     MII_BMSR_AN_COMP | MII_BMSR_LINK);
    g_assert_true(c22_read(q, 0, MII_ANLPAR) & MII_ANLPAR_ACK);
    g_assert_cmpuint(r(q, PHYIF) & (PHYIF_LNKSTS | PHYIF_FULL | PHYIF_SPEED_MASK), ==,
                     PHYIF_LNKSTS | PHYIF_FULL | (1u << 17));
    qtest_quit(q);
}

static void test_phy_an_10hd(const void *opaque)
{
    QTestState *q = start_props(opaque, "-global npcm-gmac.phy-partner-abilities=1");
    c22_write(q, 0, MII_BMCR, MII_BMCR_AUTOEN | MII_BMCR_ANRESTART);
    qtest_clock_step(q, 1000000);
    g_assert_cmpuint(c22_read(q, 0, MII_BMSR) & (MII_BMSR_AN_COMP | MII_BMSR_LINK), ==,
                     MII_BMSR_AN_COMP | MII_BMSR_LINK);
    g_assert_false(c22_read(q, 0, MII_ANLPAR) & MII_ANAR_10FD);
    g_assert_cmpuint(r(q, PHYIF) & PHYIF_SPEED_MASK, ==, 0);
    qtest_quit(q);
}

static void test_phy_an_no_common(const void *opaque)
{
    QTestState *q = start_props(opaque, "-global npcm-gmac.phy-partner-abilities=32");
    c22_write(q, 0, MII_BMCR, MII_BMCR_AUTOEN | MII_BMCR_ANRESTART);
    qtest_clock_step(q, 1000000);
    g_assert_cmpuint(c22_read(q, 0, MII_BMSR) & (MII_BMSR_AN_COMP | MII_BMSR_LINK), ==, 0);
    qtest_quit(q);
}

static void test_phy_forced(const void *opaque)
{
    QTestState *q = start_props(opaque, "-global npcm-gmac.phy-partner-abilities=0");
    c22_write(q, 0, MII_BMCR, MII_BMCR_FD | MII_BMCR_SPEED100);
    g_assert_cmpuint(c22_read(q, 0, MII_BMSR) & MII_BMSR_LINK, ==, MII_BMSR_LINK);
    g_assert_cmpuint(r(q, PHYIF) & (PHYIF_SPEED_MASK | PHYIF_FULL), ==, (1u << 17) | PHYIF_FULL);
    qtest_quit(q);
}

static void test_phy_c45_increment_and_addr(const void *opaque)
{
    QTestState *q = start(opaque);
    g_assert_cmphex(c45_read(q, 1, 1), ==, 4);
    c45_write(q, 1, 0x123, 0x55aa);
    w(q, MDIOD, 0x123 << 16);
    w(q, MDIOA, MDIO_GB | MDIO_C45E | MDIO_GOC_POST | MDIO_PA(0) | MDIO_DEV(1));
    g_assert_cmphex(r(q, MDIOD) & 0xffff, ==, 0x55aa);
    g_assert_cmphex(r(q, MDIOD) >> 16, ==, 0x124);
    g_assert_cmphex(c22_read(q, 0, 2), ==, 0x0362);
    g_assert_cmphex(c22_read(q, 3, 2), ==, 0xffff);
    qtest_quit(q);
}

static void test_c45_standard(const void *opaque)
{
    QTestState *q = start(opaque);
    g_assert_cmphex(c45_read(q, 1, 1), ==, 4);
    g_assert_cmphex(c45_read(q, 3, 1), ==, 4);
    g_assert_cmphex(c45_read(q, 7, 1), ==, 4);
    qtest_quit(q);
}


static void test_phy_interrupt(const void *opaque)
{
    QTestState *q = start_props(opaque, "");
    w(q, INT_ENABLE, BIT(0));
    c22_write(q, 0, MII_BMCR, MII_BMCR_FD | MII_BMCR_PDOWN);
    c22_write(q, 0, MII_BMCR, MII_BMCR_FD);
    g_assert_true(r(q, INT_STATUS) & BIT(0));
    (void)r(q, PHYIF);
    g_assert_false(r(q, INT_STATUS) & BIT(0));
    qtest_quit(q);
}

static void test_rmii_abilities(const void *opaque)
{
    QTestState *q = qtest_initf("-machine %s -global npcm-gmac.s32k3-mode=true "
                                "-global npcm-gmac.phy-interface=rmii", (const char *)opaque);
    g_assert_cmpuint(c22_read(q, 0, 15) & (BIT(13) | BIT(12)), ==, 0);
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
        { "phy-an-100fd", test_phy_an_100fd }, { "phy-an-10hd", test_phy_an_10hd },
        { "phy-an-no-common", test_phy_an_no_common }, { "phy-forced", test_phy_forced },
        { "phy-interrupt", test_phy_interrupt }, { "rmii-abilities", test_rmii_abilities },
        { "c45-increment-address", test_phy_c45_increment_and_addr },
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
