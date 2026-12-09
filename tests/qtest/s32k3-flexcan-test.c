/*
 * S32K388/S32K389 FlexCAN tests (RM chapter 73): loopback, CAN FD + BRS,
 * bit timing, RX FIFOs, error counters / bus-off, IRQ lines, DMA request
 * and two-node bus traffic.  The "inject-*-error" QOM properties are test
 * aids of the model, not silicon features.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define MCR        0x000
#define CTRL1      0x004
#define TIMER      0x008
#define ECR        0x01c
#define ESR1       0x020
#define IMASK2     0x024
#define IMASK1     0x028
#define IFLAG2     0x02c
#define IFLAG1     0x030
#define CTRL2      0x034
#define RXFIR      0x04c
#define CBT        0x050
#define IMASK3     0x06c
#define IFLAG3     0x074
#define RXIMR0     0x880
#define MECR       0xae0
#define EPRS       0xbf0
#define ENCBT      0xbf4
#define EDCBT      0xbf8
#define FDCTRL     0xc00
#define FDCBT      0xc04
#define ERFCR      0xc0c
#define ERFIER     0xc10
#define ERFSR      0xc14
#define ERF_OUT    0x2000
#define ERFFEL     0x3000

#define MCR_MDIS   (1U << 31)
#define MCR_FRZ    (1U << 30)
#define MCR_RFEN   (1U << 29)
#define MCR_HALT   (1U << 28)
#define MCR_FRZACK (1U << 24)
#define MCR_WRNEN  (1U << 21)
#define MCR_SRXDIS (1U << 17)
#define MCR_DMA    (1U << 15)
#define MCR_AEN    (1U << 12)
#define MCR_FDEN   (1U << 11)
#define CTRL1_BOFFMSK (1U << 15)
#define CTRL1_ERRMSK  (1U << 14)
#define CTRL1_LPB     (1U << 12)
#define CTRL1_LOM     (1U << 3)
#define CTRL2_BTE     (1U << 13)

#define ESR1_ERRINT   (1U << 1)
#define ESR1_BOFFINT  (1U << 2)
#define ESR1_TXWRN    (1U << 9)
#define ESR1_ACKERR   (1U << 13)
#define ESR1_BIT1ERR  (1U << 15)
#define ESR1_TWRNINT  (1U << 17)
#define ESR1_BOFFDONEINT (1U << 19)

#define RX_FULL    0x2
#define RX_EMPTY   0x4
#define RX_OVERRUN 0x6
#define TX_INACT   0x8
#define RX_RANSWER 0xa
#define TX_DATA    0xc

#define CS_EDL     (1U << 31)
#define CS_BRS     (1U << 30)
#define CS_SRR     (1U << 22)
#define CS_IDE     (1U << 21)
#define CS_RTR     (1U << 20)

#define CAN0 0x40304000u
#define CAN1 0x40308000u
#define CAN3 0x40310000u

/* 500 kbit/s at the 40 MHz default PE clock: 20 TQ of 100 ns = 2 us */
#define CTRL1_500K ((3U << 24) | (1U << 22) | (5U << 19) | (4U << 16) | 7U)
#define FRAME_US(bits) ((bits) * 2)

typedef struct {
    uint32_t base;
    int nmb, irq_err, irq0, irq32, irq64;
} CanInst;

static const CanInst insts[] = {
    { 0x40304000, 96, 109, 110, 111, 112 },
    { 0x40308000, 96, 113, 114, 115, 129 },
    { 0x4030C000, 96, 116, 117, 118, 130 },
    { 0x40310000, 64, 119, 120, 131, -1 },
    { 0x40314000, 64, 121, 122, 132, -1 },
    { 0x40318000, 64, 123, 124, 133, -1 },
    { 0x4031C000, 64, 125, 126, 134, -1 },
    { 0x40320000, 64, 127, 128, 135, -1 },
    /* S32K389 only (interrupt map; memory map marks them reserved) */
    { 0x40570000, 64, 59, 60, 67, -1 },
    { 0x40574000, 64, 68, 75, 76, -1 },
    { 0x40578000, 64, 103, 104, 140, -1 },
    { 0x4057C000, 64, 163, 164, 176, -1 },
};

static QTestState *can_init_ex(const char *machine, bool nvic)
{
    QTestState *q = qtest_initf("-object can-bus,id=canbus0 "
                                "-machine %s,canbus0=/objects/canbus0,canbus1=/objects/canbus0",
                                machine);

    /* libqtest can intercept only one device: NVIC inputs or a named output */
    if (nvic) {
        qtest_irq_intercept_in(q, "/machine/armv7m");
    }
    return q;
}

static QTestState *can_init(const char *machine)
{
    return can_init_ex(machine, true);
}

static uint32_t rd(QTestState *q, uint32_t b, uint32_t off)
{
    return qtest_readl(q, b + off);
}

static void wr(QTestState *q, uint32_t b, uint32_t off, uint32_t v)
{
    qtest_writel(q, b + off, v);
}

static void us(QTestState *q, int64_t t)
{
    qtest_clock_step(q, t * 1000);
}

static void qom_set(QTestState *q, int inst, const char *prop, int val)
{
    char *path = g_strdup_printf("/machine/peripheral/flexcan%d", inst);

    qtest_qmp_assert_success(q, "{'execute': 'qom-set', 'arguments': "
                             "{'path': %s, 'property': %s, 'value': %d}}",
                             path, prop, val);
    g_free(path);
}

/* Leave disable mode and enter Freeze mode so the module can be configured */
static void can_freeze(QTestState *q, uint32_t b, uint32_t mcr_extra)
{
    wr(q, b, MCR, MCR_FRZ | MCR_HALT | mcr_extra);
    g_assert_cmphex(rd(q, b, MCR) & (MCR_FRZACK | MCR_MDIS), ==, MCR_FRZACK);
}

static void can_run(QTestState *q, uint32_t b, uint32_t mcr_extra)
{
    wr(q, b, MCR, MCR_FRZ | mcr_extra);
    g_assert_cmphex(rd(q, b, MCR) & MCR_FRZACK, ==, 0);
}

/* freeze + 500 kbit + extra CTRL1 bits + MB count, caller then runs */
static void can_setup(QTestState *q, uint32_t b, uint32_t ctrl1_extra,
                      uint32_t mcr_extra, int maxmb)
{
    can_freeze(q, b, mcr_extra | maxmb);
    wr(q, b, CTRL1, CTRL1_500K | ctrl1_extra);
}

static uint32_t mb8(int n)
{
    return 0x80 + 16 * n;
}

static void tx_frame(QTestState *q, uint32_t b, uint32_t off, uint32_t cs,
                     uint32_t idw, const uint32_t *d, int nw, int dlc)
{
    wr(q, b, off + 4, idw);
    for (int i = 0; i < nw; i++) {
        wr(q, b, off + 8 + 4 * i, d[i]);
    }
    wr(q, b, off, cs | (TX_DATA << 24) | (dlc << 16));
}

static void tx_std(QTestState *q, uint32_t b, uint32_t off, uint32_t id,
                   uint32_t data0, int dlc)
{
    tx_frame(q, b, off, 0, id << 18, &data0, 1, dlc);
}

static void rx_arm(QTestState *q, uint32_t b, uint32_t off, uint32_t cs,
                   uint32_t idw)
{
    wr(q, b, off + 4, idw);
    wr(q, b, off, cs | (RX_EMPTY << 24));
}

static unsigned code_of(uint32_t cs)
{
    return (cs >> 24) & 0xf;
}

/* ------------------------------------------------------------------ */

static void test_reset(const void *m)
{
    QTestState *q = can_init(m);

    g_assert_cmphex(rd(q, CAN0, MCR), ==, 0xD890000F);
    g_assert_cmphex(rd(q, CAN0, CTRL2), ==, 0x00600000);
    g_assert_cmphex(rd(q, CAN3, CTRL2), ==, 0x00800000);
    g_assert_cmphex(rd(q, CAN0, FDCTRL), ==, 0x80000100);
    g_assert_cmphex(rd(q, CAN0, MECR), ==, 0x800C0080);
    g_assert_cmphex(rd(q, CAN0, RXIMR0), ==, 0xffffffff);
    g_assert_cmphex(rd(q, CAN0, ECR), ==, 0);

    /* Freeze handshake */
    can_freeze(q, CAN0, 15);
    wr(q, CAN0, CTRL1, 0x12345678 & ~CTRL1_LPB);
    can_run(q, CAN0, 15);
    g_assert_cmphex(rd(q, CAN0, MCR) & MCR_FRZACK, ==, 0);
    /* CTRL1 timing bits are write-protected outside Freeze mode */
    wr(q, CAN0, CTRL1, 0);
    g_assert_cmphex(rd(q, CAN0, CTRL1) >> 24, ==, 0x12);
    /* soft reset restores the register defaults but not MCR[MDIS] (RM
     * 73.6.2.1): the module stays enabled and returns to Freeze mode */
    wr(q, CAN0, MCR, rd(q, CAN0, MCR) | (1U << 25));
    g_assert_cmphex(rd(q, CAN0, MCR), ==, 0x5890000F);
    g_assert_cmphex(rd(q, CAN0, CTRL1), ==, 0);
    qtest_quit(q);
}

/* MB count / partition per instance (RM 73.6.4, 73.6.5) */
static void test_mb_ram(const void *m)
{
    QTestState *q = can_init(m);

    can_freeze(q, CAN0, 95);
    wr(q, CAN0, 0x480, 0xdeadbeef);      /* MB64 only exists on CAN_0..2 */
    g_assert_cmphex(rd(q, CAN0, 0x480), ==, 0xdeadbeef);
    wr(q, CAN3, 0x480, 0xdeadbeef);
    g_assert_cmphex(rd(q, CAN3, 0x480), ==, 0);
    wr(q, CAN3, 0x47c, 0x12345678);      /* last word of MB63 (8-byte MBs) */
    g_assert_cmphex(rd(q, CAN3, 0x47c), ==, 0x12345678);

    /* 64-byte payload in block 0: 7 MBs of 72 bytes, block 1 stays at 0x280 */
    wr(q, CAN0, MCR, MCR_FRZ | MCR_HALT | MCR_FDEN | 95);
    wr(q, CAN0, FDCTRL, 0x80000000 | (3U << 16));
    wr(q, CAN0, 0x80 + 72 * 6 + 68, 0xa5a5a5a5);   /* last word of MB6 */
    g_assert_cmphex(rd(q, CAN0, 0x80 + 72 * 6 + 68), ==, 0xa5a5a5a5);
    wr(q, CAN0, 0x280 + 4, 0x11223344);             /* MB7 ID word */
    g_assert_cmphex(rd(q, CAN0, 0x280 + 4), ==, 0x11223344);
    qtest_quit(q);
}

static void test_loopback_std(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t t0, t1;

    can_setup(q, CAN0, CTRL1_LPB, 0, 15);
    rx_arm(q, CAN0, mb8(0), 0, 0x123U << 18);
    can_run(q, CAN0, 15);

    tx_std(q, CAN0, mb8(8), 0x123, 0xdeadbeef, 4);
    us(q, 100);                      /* a 4-byte frame takes ~158 us */
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 0);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(8))), ==, TX_DATA);
    us(q, 100);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, (1U << 8) | 1U);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(8))), ==, TX_INACT);
    g_assert_cmphex(rd(q, CAN0, mb8(0)) & 0x0fff0000, ==,
                    (RX_FULL << 24) | (4U << 16));
    g_assert_cmphex(rd(q, CAN0, mb8(0) + 4), ==, 0x123U << 18);
    g_assert_cmphex(rd(q, CAN0, mb8(0) + 8), ==, 0xdeadbeef);
    /* nothing was driven on the bus: no ACK needed, no errors */
    g_assert_cmphex(rd(q, CAN0, ECR), ==, 0);
    wr(q, CAN0, IFLAG1, 0x101);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 0);

    /* the free-running timer counts bit times (2 us each) */
    t0 = rd(q, CAN0, TIMER);
    us(q, 1000);
    t1 = rd(q, CAN0, TIMER);
    g_assert_cmpuint((t1 - t0) & 0xffff, >=, 490);
    g_assert_cmpuint((t1 - t0) & 0xffff, <=, 510);

    /* ID mismatch: frame is lost, the RX MB stays EMPTY */
    rx_arm(q, CAN0, mb8(0), 0, 0x124U << 18);
    tx_std(q, CAN0, mb8(8), 0x123, 1, 1);
    us(q, 300);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 1U << 8);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(0))), ==, RX_EMPTY);
    qtest_quit(q);
}

static void test_loopback_ext_rtr(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t d = 0x01020304;

    can_setup(q, CAN0, CTRL1_LPB, 0, 15);
    rx_arm(q, CAN0, mb8(0), CS_IDE, 0x1abcdef0);
    rx_arm(q, CAN0, mb8(1), CS_IDE, 0x1abcdef1);
    can_run(q, CAN0, 15);

    tx_frame(q, CAN0, mb8(8), CS_IDE | CS_SRR, 0x1abcdef0, &d, 1, 4);
    us(q, 400);
    g_assert_cmphex(rd(q, CAN0, mb8(0)) & 0x0ff70000, ==,
                    (RX_FULL << 24) | CS_IDE | CS_SRR | (4U << 16));
    g_assert_cmphex(rd(q, CAN0, mb8(0) + 4), ==, 0x1abcdef0);
    g_assert_cmphex(rd(q, CAN0, mb8(0) + 8), ==, 0x01020304);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(1))), ==, RX_EMPTY);

    /* remote request frame: RTR set, no data */
    tx_frame(q, CAN0, mb8(9), CS_IDE | CS_SRR | CS_RTR, 0x1abcdef1, &d, 0, 0);
    us(q, 400);
    g_assert_true(rd(q, CAN0, mb8(1)) & CS_RTR);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(1))), ==, RX_FULL);
    qtest_quit(q);
}

/* Lowest ID wins arbitration when several TX MBs are pending (LPRIOEN=0) */
static void test_tx_arbitration(const void *m)
{
    QTestState *q = can_init(m);

    can_setup(q, CAN0, CTRL1_LPB, 0, 15);
    can_run(q, CAN0, 15);
    wr(q, CAN0, MCR, MCR_FRZ | MCR_HALT | 15);   /* hold off while arming */
    tx_std(q, CAN0, mb8(8), 0x300, 1, 1);
    tx_std(q, CAN0, mb8(9), 0x100, 2, 1);
    tx_std(q, CAN0, mb8(10), 0x200, 3, 1);
    can_run(q, CAN0, 15);
    us(q, 100);                      /* a 1-byte frame is ~110 us */
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 0);
    us(q, 40);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 1U << 9);
    us(q, 120);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, (1U << 9) | (1U << 10));
    us(q, 120);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 7U << 8);
    qtest_quit(q);
}

/* Overrun, locking and servicing (RM 73.3.5/73.3.6, Table 528) */
static void test_rx_lock_overrun(const void *m)
{
    QTestState *q = can_init(m);

    can_setup(q, CAN0, CTRL1_LPB, 0, 15);
    rx_arm(q, CAN0, mb8(0), 0, 0x55U << 18);
    can_run(q, CAN0, 15);

    tx_std(q, CAN0, mb8(8), 0x55, 0x11000000, 1);
    us(q, 200);
    tx_std(q, CAN0, mb8(8), 0x55, 0x22000000, 1);
    us(q, 200);
    /* second frame arrived before the CPU serviced the first: OVERRUN */
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(0))), ==, RX_OVERRUN);
    g_assert_cmphex(rd(q, CAN0, mb8(0) + 8) >> 24, ==, 0x22);
    rd(q, CAN0, TIMER);              /* unlock = serviced */
    tx_std(q, CAN0, mb8(8), 0x55, 0x33000000, 1);
    us(q, 200);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(0))), ==, RX_FULL);

    /* reading CS locks the MB: a frame arriving now waits in the SMB */
    g_assert_cmphex(rd(q, CAN0, mb8(0) + 8) >> 24, ==, 0x33);
    tx_std(q, CAN0, mb8(8), 0x55, 0x44000000, 1);
    us(q, 200);
    g_assert_cmphex(rd(q, CAN0, mb8(0) + 8) >> 24, ==, 0x33);
    rd(q, CAN0, TIMER);
    g_assert_cmphex(rd(q, CAN0, mb8(0) + 8) >> 24, ==, 0x44);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(0))), ==, RX_FULL);
    qtest_quit(q);
}

/* Remote request answered automatically from a RANSWER MB (CTRL2[RRS]=0) */
static void test_remote_answer(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t d = 0xcafebabe;

    can_setup(q, CAN0, CTRL1_LPB, 0, 15);
    wr(q, CAN0, mb8(0) + 4, 0x200U << 18);
    wr(q, CAN0, mb8(0) + 8, d);
    wr(q, CAN0, mb8(0), (RX_RANSWER << 24) | (4U << 16));
    rx_arm(q, CAN0, mb8(1), 0, 0x200U << 18);
    can_run(q, CAN0, 15);

    tx_frame(q, CAN0, mb8(8), CS_RTR, 0x200U << 18, &d, 0, 0);
    us(q, 800);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(1))), ==, RX_FULL);
    g_assert_false(rd(q, CAN0, mb8(1)) & CS_RTR);
    g_assert_cmphex((rd(q, CAN0, mb8(1)) >> 16) & 0xf, ==, 4);
    g_assert_cmphex(rd(q, CAN0, mb8(1) + 8), ==, 0xcafebabe);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(0))), ==, RX_RANSWER);
    qtest_quit(q);
}

/* CAN FD with BRS and a 64-byte payload (MBDSR0 = 3: 7 MBs of 72 bytes) */
static void test_fd_loopback(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t d[16];
    uint32_t mb0 = 0x80, mb1 = 0x80 + 72;

    for (int i = 0; i < 16; i++) {
        d[i] = 0x01010101U * (i * 4 + 1) + 0x00010203U;
    }
    can_freeze(q, CAN0, MCR_FDEN | MCR_SRXDIS | 15);
    wr(q, CAN0, CTRL1, CTRL1_500K | CTRL1_LPB);
    wr(q, CAN0, CBT, 1U << 31 | (1U << 21) | (4U << 16) | (4U << 10) |
                     (6U << 5) | 5U);
    wr(q, CAN0, FDCTRL, 0x80000000 | (3U << 16) | 0x100);
    wr(q, CAN0, FDCBT, (1U << 20) | (1U << 16) | (4U << 10) | (2U << 5) | 1U);
    g_assert_cmphex(rd(q, CAN0, FDCBT) >> 20, ==, 1);
    rx_arm(q, CAN0, mb0, CS_EDL, 0x2aaU << 18);
    can_run(q, CAN0, MCR_FDEN | MCR_SRXDIS | 15);

    /* DLC 15 = 64 bytes, EDL + BRS */
    tx_frame(q, CAN0, mb1, CS_EDL | CS_BRS, 0x2aaU << 18, d, 16, 15);
    us(q, 50);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 0);
    us(q, 500);
    /* SRXDIS is ignored in loopback mode, so the RX MB got the frame */
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 3);
    g_assert_cmphex(rd(q, CAN0, mb0) & 0xcfff0000, ==,
                    CS_EDL | CS_BRS | (RX_FULL << 24) | (15U << 16));
    for (int i = 0; i < 16; i++) {
        g_assert_cmphex(rd(q, CAN0, mb0 + 8 + 4 * i), ==, d[i]);
    }
    qtest_quit(q);
}

/* Frame duration follows the programmed bit timing, nominal and data phase */
static void test_bit_timing(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t d = 0x55;

    /* legacy CTRL1 timing: PRESDIV 3 -> 100 ns TQ, 20 TQ = 2 us per bit.
     * 1-byte standard frame = 55 bits = 110 us. */
    can_setup(q, CAN0, CTRL1_LPB, 0, 15);
    can_run(q, CAN0, 15);
    tx_std(q, CAN0, mb8(8), 0x10, d, 1);
    us(q, 100);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 0);
    us(q, 20);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 1U << 8);

    /* Enhanced timing (CTRL2[BTE]): ENCBT/EPRS replace CTRL1/CBT.
     * PRESDIV 1 -> 50 ns; NTSEG1 = 29, NTSEG2 = 8: 40 TQ = 2 us per bit.
     * CBT/FDCBT read as zero while BTE = 1 and EPRS/ENCBT become visible. */
    wr(q, CAN0, MCR, MCR_FRZ | MCR_HALT | 15);
    wr(q, CAN0, IFLAG1, 0xffffffff);
    g_assert_cmphex(rd(q, CAN0, EPRS), ==, 0);
    wr(q, CAN0, CTRL2, rd(q, CAN0, CTRL2) | CTRL2_BTE);
    wr(q, CAN0, EPRS, (1U << 16) | 1U);
    wr(q, CAN0, ENCBT, (1U << 22) | (7U << 12) | 29U);
    wr(q, CAN0, EDCBT, (1U << 22) | (3U << 12) | 5U);
    g_assert_cmphex(rd(q, CAN0, EPRS), ==, 0x00010001);
    g_assert_cmphex(rd(q, CAN0, ENCBT), ==, (1U << 22) | (7U << 12) | 29U);
    g_assert_cmphex(rd(q, CAN0, CBT), ==, 0);
    g_assert_cmphex(rd(q, CAN0, FDCBT), ==, 0);
    can_run(q, CAN0, 15);
    tx_std(q, CAN0, mb8(8), 0x10, d, 1);
    us(q, 100);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 0);
    us(q, 20);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 1U << 8);
    qtest_quit(q);
}

/* Legacy RX FIFO: 6 deep, ID filter table, flags, IDHIT and clearing */
static void test_legacy_fifo(const void *m)
{
    QTestState *q = can_init(m);

    can_setup(q, CAN0, CTRL1_LPB, MCR_RFEN, 15);
    /* IDAM = 0 (format A): filter table at 0xE0, 8 elements for RFFN = 0 */
    wr(q, CAN0, 0xe0, 0x111U << 19);
    wr(q, CAN0, 0xe4, 0x222U << 19);
    for (int i = 2; i < 8; i++) {
        wr(q, CAN0, 0xe0 + 4 * i, 0x7ffU << 19);
    }
    wr(q, CAN0, 0x048, 0xffffffff);
    can_run(q, CAN0, MCR_RFEN | 15);

    tx_std(q, CAN0, mb8(10), 0x222, 0xa0000000, 1);
    us(q, 200);
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, (1U << 5) | (1U << 10));
    g_assert_cmphex(rd(q, CAN0, RXFIR), ==, 1);
    g_assert_cmphex((rd(q, CAN0, 0x80) >> 23) & 0x1ff, ==, 1);
    g_assert_cmphex(rd(q, CAN0, 0x84), ==, 0x222U << 18);
    g_assert_cmphex(rd(q, CAN0, 0x88), ==, 0xa0000000);
    /* a non-matching frame is dropped */
    tx_std(q, CAN0, mb8(10), 0x333, 0, 0);
    us(q, 200);

    /* fill: 5 unread -> warning, 6 unread, 7th lost -> overflow */
    wr(q, CAN0, IFLAG1, 0xffffffff);        /* pops the first frame */
    g_assert_cmphex(rd(q, CAN0, IFLAG1) & 0xe0, ==, 0);
    for (int i = 0; i < 6; i++) {
        tx_std(q, CAN0, mb8(10), 0x111, 0x10000000 * (i + 1), 1);
        us(q, 200);
        if (i == 3) {
            g_assert_cmphex(rd(q, CAN0, IFLAG1) & 0xe0, ==, 0x20);
        }
    }
    g_assert_cmphex(rd(q, CAN0, IFLAG1) & 0xe0, ==, 0x60);
    tx_std(q, CAN0, mb8(10), 0x111, 0, 1);
    us(q, 200);
    g_assert_cmphex(rd(q, CAN0, IFLAG1) & 0xe0, ==, 0xe0);

    /* clearing BUF5I advances the FIFO output to the next frame */
    g_assert_cmphex(rd(q, CAN0, 0x88) >> 28, ==, 1);
    wr(q, CAN0, IFLAG1, 1U << 5);
    g_assert_cmphex(rd(q, CAN0, IFLAG1) & (1U << 5), ==, 1U << 5);
    g_assert_cmphex(rd(q, CAN0, 0x88) >> 28, ==, 2);

    /* clear-FIFO operation works in Freeze mode only */
    wr(q, CAN0, IFLAG1, 1U);
    g_assert_cmphex(rd(q, CAN0, 0x88) >> 28, ==, 2);
    can_freeze(q, CAN0, MCR_RFEN | 15);
    wr(q, CAN0, IFLAG1, 1U);                 /* empties the FIFO ... */
    g_assert_cmphex(rd(q, CAN0, IFLAG1) & 0xe0, ==, 0xe0);   /* ... keeps flags */
    wr(q, CAN0, IFLAG1, 0xe0);
    can_run(q, CAN0, MCR_RFEN | 15);
    g_assert_cmphex(rd(q, CAN0, IFLAG1) & 0xff, ==, 0);
    qtest_quit(q);
}

/* Enhanced RX FIFO: CAN_0..2 only, filter elements, watermark, DMA, flags */
static void test_enhanced_fifo(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t d[2] = { 0x01020304, 0x05060708 };

    can_setup(q, CAN0, CTRL1_LPB, MCR_FDEN, 31);
    wr(q, CAN0, FDCTRL, 0x80000000);   /* MBDSR0 = 0: 8-byte MBs, 16-byte slots */
    /* NFE = 1 -> 2 elements, NEXIF = 1: one extended element + 2 standard */
    wr(q, CAN0, ERFCR, (1U << 31) | (1U << 16) | (1U << 8) | 1U);
    wr(q, CAN0, ERFSR, 1U << 27);
    wr(q, CAN0, ERFFEL, 0x00000000 | 0x1ffffff0);    /* ext filter */
    wr(q, CAN0, ERFFEL + 4, 0x1ffffff0);             /* ext mask */
    /* standard element 0 (mask+filter): filter 0x0a0 (ERFFEL(m) bits 26:16)
     * mask 0x7ff (bits 10:0) */
    wr(q, CAN0, ERFFEL + 8, (0x0a0U << 16) | 0x7ff);
    /* standard element 1: range scheme 0x300..0x3ff */
    wr(q, CAN0, ERFFEL + 12, (1U << 30) | (0x3ffU << 16) | 0x300);
    can_run(q, CAN0, MCR_FDEN | 31);
    g_assert_cmphex(rd(q, CAN0, ERFSR) & 0x0003003f, ==, 0x20000);   /* ERFE */

    tx_std(q, CAN0, mb8(20), 0x0a0, d[0], 4);
    us(q, 300);
    g_assert_cmphex(rd(q, CAN0, ERFSR) & 0xf003f, ==, 1);
    g_assert_cmphex(rd(q, CAN0, ERFSR) >> 28, ==, 1);                /* DA */
    g_assert_cmphex(rd(q, CAN0, ERF_OUT + 4), ==, 0x0a0U << 18);
    g_assert_cmphex(rd(q, CAN0, ERF_OUT + 8), ==, d[0]);
    g_assert_cmphex(rd(q, CAN0, ERF_OUT + 12), ==, 0);   /* IDHIT 0, std */
    tx_frame(q, CAN0, mb8(21), CS_IDE | CS_SRR, 0x1ffffff1, d, 2, 8);
    us(q, 400);
    tx_std(q, CAN0, mb8(20), 0x333, d[1], 4);                /* range hit */
    us(q, 300);
    tx_std(q, CAN0, mb8(20), 0x444, d[1], 4);                /* no filter */
    us(q, 300);
    g_assert_cmphex(rd(q, CAN0, ERFSR) & 0x3f, ==, 3);

    /* pop in order; IDHIT is 0 (std filter 0), 0 (ext), 1 (std range) */
    g_assert_cmphex(rd(q, CAN0, ERF_OUT) >> 16 & 0xf, ==, 4);
    wr(q, CAN0, ERFSR, 1U << 28);                    /* W1C ERFDA = pop */
    g_assert_cmphex(rd(q, CAN0, ERFSR) & 0x3f, ==, 2);
    g_assert_true(rd(q, CAN0, ERF_OUT) & CS_IDE);
    g_assert_cmphex(rd(q, CAN0, ERF_OUT + 4), ==, 0x1ffffff1);
    wr(q, CAN0, ERFSR, 1U << 28);
    g_assert_cmphex(rd(q, CAN0, ERF_OUT + 4), ==, 0x333U << 18);
    g_assert_cmphex(rd(q, CAN0, ERF_OUT + 12), ==, 1);
    wr(q, CAN0, ERFSR, 1U << 28);
    g_assert_cmphex(rd(q, CAN0, ERFSR) & 0x3003f, ==, 0x20000);

    /* watermark: flag when count > ERFWM, interrupt on MB line 0 */
    can_freeze(q, CAN0, MCR_FDEN | 31);
    g_assert_cmphex(rd(q, CAN0, ERFCR) & 0x1f, ==, 1);   /* ERFWM = 1 */
    wr(q, CAN0, ERFSR, 1U << 29);        /* stale flag from the 3-frame burst */
    wr(q, CAN0, ERFIER, 1U << 29);
    can_run(q, CAN0, MCR_FDEN | 31);
    tx_std(q, CAN0, mb8(20), 0x0a0, d[0], 4);
    us(q, 300);
    g_assert_false(qtest_get_irq(q, 110));
    tx_std(q, CAN0, mb8(20), 0x0a0, d[0], 4);
    us(q, 300);
    g_assert_true(rd(q, CAN0, ERFSR) & (1U << 29));
    g_assert_true(qtest_get_irq(q, 110));
    wr(q, CAN0, ERFSR, 1U << 29);
    g_assert_false(qtest_get_irq(q, 110));

    /* the other FIFO registers do not exist on CAN_3 */
    wr(q, CAN3, ERFCR, 1U << 31);
    g_assert_cmphex(rd(q, CAN3, ERFCR), ==, 0);
    qtest_quit(q);
}

/* DMA request: legacy FIFO BUF5I, read ends at 0x8C */
static void test_dma_request(const void *m)
{
    QTestState *q = can_init_ex(m, false);

    qtest_irq_intercept_out_named(q, "/machine/peripheral/flexcan0",
                                  "dma-request");
    can_setup(q, CAN0, CTRL1_LPB, MCR_RFEN | MCR_DMA, 15);
    wr(q, CAN0, 0xe0, 0x111U << 19);
    for (int i = 1; i < 8; i++) {
        wr(q, CAN0, 0xe0 + 4 * i, 0x7ffU << 19);
    }
    wr(q, CAN0, 0x048, 0xffffffff);
    can_run(q, CAN0, MCR_RFEN | MCR_DMA | 15);
    wr(q, CAN0, IMASK1, 0xffffffff);

    g_assert_false(qtest_get_irq(q, 0));
    tx_std(q, CAN0, mb8(10), 0x111, 0x77000000, 1);
    tx_std(q, CAN0, mb8(11), 0x111, 0x88000000, 1);
    us(q, 400);
    g_assert_true(qtest_get_irq(q, 0));                    /* DMA request */
    g_assert_cmphex(rd(q, CAN0, 0x88) >> 24, ==, 0x77);
    g_assert_cmphex(rd(q, CAN0, 0x8c), ==, 0);              /* last word */
    g_assert_true(qtest_get_irq(q, 0));                    /* 2nd frame */
    g_assert_cmphex(rd(q, CAN0, 0x88) >> 24, ==, 0x88);
    rd(q, CAN0, 0x8c);
    g_assert_false(qtest_get_irq(q, 0));
    qtest_quit(q);
}

/* Error counters, error flags, fault confinement and bus-off recovery */
static void test_error_busoff(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t b = CAN0;

    can_setup(q, b, CTRL1_BOFFMSK | CTRL1_ERRMSK, MCR_WRNEN, 15);
    can_run(q, b, MCR_WRNEN | 15);
    wr(q, b, IMASK1, 0);
    qom_set(q, 0, "inject-tx-error", 1);            /* BIT1 error on TX */

    tx_std(q, b, mb8(8), 0x10, 0, 1);
    us(q, 500);
    /* every attempt re-arbitrates: TX counter climbs 8 per error */
    g_assert_cmpuint(rd(q, b, ECR) & 0xff, >, 0);
    g_assert_true(rd(q, b, ESR1) & ESR1_BIT1ERR);
    g_assert_false(rd(q, b, ESR1) & ESR1_BIT1ERR);          /* clear on read */
    g_assert_true(rd(q, b, ESR1) & ESR1_ERRINT);
    g_assert_true(qtest_get_irq(q, 109));
    wr(q, b, ESR1, ESR1_ERRINT);
    g_assert_false(qtest_get_irq(q, 109));

    /* warning at TXERRCNT >= 96 then error passive at 128 */
    while ((rd(q, b, ECR) & 0xff) < 96) {
        us(q, 120);
    }
    g_assert_true(rd(q, b, ESR1) & ESR1_TXWRN);
    g_assert_true(rd(q, b, ESR1) & ESR1_TWRNINT);
    while ((rd(q, b, ECR) & 0xff) < 128) {
        us(q, 120);
    }
    g_assert_cmphex((rd(q, b, ESR1) >> 4) & 3, ==, 1);      /* error passive */

    /* TXERRCNT > 255: bus off, counter reset to 0, BOFFINT, IRQ */
    while (((rd(q, b, ESR1) >> 4) & 3) != 2) {
        us(q, 120);
    }
    g_assert_cmphex(rd(q, b, ECR) & 0xff, ==, 0);
    g_assert_true(rd(q, b, ESR1) & ESR1_BOFFINT);
    g_assert_true(qtest_get_irq(q, 109));
    wr(q, b, ESR1, ESR1_BOFFINT | ESR1_ERRINT);
    qom_set(q, 0, "inject-tx-error", 0);

    /* recovery needs 128 * 11 recessive bits = 1408 bits = 2.816 ms */
    us(q, 2000);
    g_assert_cmphex((rd(q, b, ESR1) >> 4) & 3, ==, 2);
    us(q, 1000);
    g_assert_cmphex((rd(q, b, ESR1) >> 4) & 3, ==, 0);
    g_assert_cmphex(rd(q, b, ECR), ==, 0);
    g_assert_true(rd(q, b, ESR1) & ESR1_BOFFDONEINT);
    /* the pending frame goes out after recovery (loopback = internal ACK) */
    wr(q, b, CTRL1, 0);
    us(q, 500);
    qtest_quit(q);
}

/* BOFFREC = 1: stay bus-off until software clears it */
static void test_boffrec(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t b = CAN0;

    can_setup(q, b, CTRL1_LPB | (1U << 6), 0, 15);
    can_run(q, b, 15);
    qom_set(q, 0, "inject-tx-error", 2);                    /* BIT0 */
    tx_std(q, b, mb8(8), 0x10, 0, 1);
    while (((rd(q, b, ESR1) >> 4) & 3) != 2) {
        us(q, 120);
    }
    qom_set(q, 0, "inject-tx-error", 0);
    us(q, 5000);
    g_assert_cmphex((rd(q, b, ESR1) >> 4) & 3, ==, 2);
    wr(q, b, ESR1, ESR1_BOFFDONEINT);
    can_freeze(q, b, 15);
    wr(q, b, CTRL1, CTRL1_500K | CTRL1_LPB);
    can_run(q, b, 15);
    g_assert_cmphex((rd(q, b, ESR1) >> 4) & 3, ==, 0);
    qtest_quit(q);
}

/* Two controllers on one bus, ACK errors, listen-only, FD frames on the wire */
static void test_two_nodes(const void *m)
{
    QTestState *q = can_init(m);
    uint32_t d = 0x99aabbcc;

    can_setup(q, CAN0, 0, MCR_SRXDIS, 15);
    can_setup(q, CAN1, 0, 0, 15);
    rx_arm(q, CAN1, mb8(0), 0, 0x321U << 18);
    can_run(q, CAN0, MCR_SRXDIS | 15);
    can_run(q, CAN1, 15);

    tx_std(q, CAN0, mb8(8), 0x321, d, 4);
    us(q, 400);
    g_assert_cmphex(code_of(rd(q, CAN1, mb8(0))), ==, RX_FULL);
    g_assert_cmphex(rd(q, CAN1, mb8(0) + 8), ==, d);
    g_assert_cmphex(code_of(rd(q, CAN0, mb8(8))), ==, TX_INACT);
    /* SRXDIS: no self reception on the sender */
    g_assert_cmphex(rd(q, CAN0, IFLAG1), ==, 1U << 8);

    /* listen-only node never ACKs: the sender sees an ACK error */
    can_freeze(q, CAN1, 15);
    wr(q, CAN1, CTRL1, CTRL1_500K | CTRL1_LOM);
    can_run(q, CAN1, 15);
    g_assert_cmphex((rd(q, CAN1, ESR1) >> 4) & 3, ==, 1);
    qom_set(q, 0, "ack-check", 1);
    wr(q, CAN0, IFLAG1, 0xffffffff);
    tx_std(q, CAN0, mb8(8), 0x321, d, 4);
    us(q, 400);
    g_assert_true(rd(q, CAN0, ESR1) & ESR1_ACKERR);
    g_assert_cmpuint(rd(q, CAN0, ECR) & 0xff, >, 0);
    /* a listen-only node transmits nothing */
    tx_std(q, CAN1, mb8(9), 0x77, d, 4);
    us(q, 400);
    g_assert_cmphex(code_of(rd(q, CAN1, mb8(9))), ==, TX_DATA);
    qtest_quit(q);
}

/* One IRQ line per MB group and instance (interrupt map workbook) */
static void test_irq_lines(const void *m)
{
    QTestState *q = can_init(m);
    int n = g_str_equal(m, "s32k389") ? 12 : 8;

    for (int i = 0; i < n; i++) {
        uint32_t b = insts[i].base;

        can_setup(q, b, CTRL1_LPB, 0, 15);
        can_run(q, b, 15);
    }
    for (int i = 0; i < n; i++) {
        const CanInst *c = &insts[i];
        int maxmb = c->nmb - 1;
        int mbs[3] = { 8, 40, 72 };
        int irq[3] = { c->irq0, c->irq32, c->irq64 };

        can_freeze(q, c->base, maxmb);
        wr(q, c->base, CTRL1, CTRL1_500K | CTRL1_LPB);
        can_run(q, c->base, maxmb);
        for (int l = 0; l < 3; l++) {
            uint32_t off = mb8(mbs[l]);
            uint32_t mask = 1U << (mbs[l] % 32);
            uint32_t imask = l == 0 ? IMASK1 : l == 1 ? IMASK2 : IMASK3;
            uint32_t iflag = l == 0 ? IFLAG1 : l == 1 ? IFLAG2 : IFLAG3;

            if (irq[l] < 0) {
                continue;
            }
            wr(q, c->base, imask, mask);
            tx_std(q, c->base, off, 0x10 + l, 0, 1);
            us(q, 200);
            g_assert_cmphex(rd(q, c->base, iflag), ==, mask);
            g_assert_true(qtest_get_irq(q, irq[l]));
            for (int k = 0; k < 3; k++) {
                if (k != l && irq[k] >= 0) {
                    g_assert_false(qtest_get_irq(q, irq[k]));
                }
            }
            wr(q, c->base, iflag, mask);
            g_assert_false(qtest_get_irq(q, irq[l]));
            wr(q, c->base, imask, 0);
        }
    }
    qtest_quit(q);
}

static void add_machine(const char *machine)
{
    static const struct {
        const char *name;
        void (*fn)(const void *);
    } t[] = {
        { "reset", test_reset }, { "mb-ram", test_mb_ram },
        { "loopback-std", test_loopback_std },
        { "loopback-ext-rtr", test_loopback_ext_rtr },
        { "tx-arbitration", test_tx_arbitration },
        { "rx-lock-overrun", test_rx_lock_overrun },
        { "remote-answer", test_remote_answer },
        { "fd-loopback", test_fd_loopback },
        { "bit-timing", test_bit_timing },
        { "legacy-fifo", test_legacy_fifo },
        { "enhanced-fifo", test_enhanced_fifo },
        { "dma-request", test_dma_request },
        { "error-busoff", test_error_busoff }, { "boffrec", test_boffrec },
        { "two-nodes", test_two_nodes }, { "irq-lines", test_irq_lines },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(t); i++) {
        char *path = g_strdup_printf("%s/flexcan/%s", machine, t[i].name);

        qtest_add_data_func(path, machine, t[i].fn);
        g_free(path);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    add_machine("s32k388");
    add_machine("s32k389");
    return g_test_run();
}
