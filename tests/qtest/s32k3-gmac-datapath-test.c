/* S32K3 EQOS real-frame VLAN and checksum coverage. RM-checked, no silicon comparison. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/bitops.h"
#include "qemu/iov.h"
#include "libqtest.h"
#include "qemu/sockets.h"
#ifndef _WIN32
#include <poll.h>
#include <sys/socket.h>

#define BASE 0x40484000u
#define MAC_CONFIG 0x0000
#define MAC_PACKET_FILTER 0x0008
#define MAC_ADDR0_HI 0x0300
#define MAC_ADDR0_LO 0x0304
#define VLAN_CTRL 0x0050
#define VLAN_FILTER 0x0054
#define VLAN_HASH 0x0058
#define VLAN_INCL 0x0060
#define DMA_CTRL 0x1100
#define DMA_TX_CTRL 0x1104
#define DMA_RX_CTRL 0x1108
#define DMA_TX_DESC 0x1114
#define DMA_RX_DESC 0x111c
#define DMA_TX_TAIL 0x1120
#define DMA_RX_TAIL 0x1128
#define DMA_TX_RING 0x112c
#define DMA_RX_CTRL2 0x1130
#define DMA_STATUS 0x1160
#define RX_DESC_BASE 0x20491700u
#define RX_BUF_BASE 0x20491900u
#define TX_DESC_BASE 0x20491a00u
#define TX_BUF_BASE 0x20491c00u
#define DESC_STRIDE 32
#define DMA_CH_BASE 0x1100
#define DMA_CH_STRIDE 0x80
#define DMA_CH_RX_CTRL 0x08
#define DMA_CH_RX_DESC 0x1c
#define DMA_CH_RX_TAIL 0x28
#define DMA_CH_RX_CTRL2 0x30
#define DMA_CH_TX_CTRL 0x04
#define DMA_CH_TX_DESC 0x14
#define DMA_CH_TX_TAIL 0x20
#define DMA_CH_TX_RING 0x2c
#define MULTI_RX_DESC_BASE 0x20492000u
#define MULTI_RX_BUF_BASE 0x20492400u
#define MULTI_TX_DESC_BASE 0x20493000u
#define MULTI_TX_BUF_BASE 0x20493400u
#define OWN BIT(31)
#define FD BIT(29)
#define LD BIT(28)
#define BUF1V BIT(24)
#define RS0V BIT(25)
#define IPC BIT(27)
#define IPCE BIT(7)
#define IPV6 BIT(5)
#define IPV4 BIT(4)
#define IPHE BIT(3)
#define CIC_SHIFT 16
#define PTP_TCR_TSENA BIT(0)
#define PTP_TCR_TSCFUPDT BIT(1)
#define PTP_TCR_TSINIT BIT(2)
#define PTP_TCR_TSUPDT BIT(3)
#define PTP_TCR 0x700
#define PTP_SSIR 0x704
#define PTP_STSR 0x708
#define PTP_STNSR 0x70c
#define PTP_STSUR 0x710
#define PTP_STNSUR 0x714
#define PTP_TAR 0x718
#define PTP_TTSR 0x71c

static void send_frame(int fd, const uint8_t *frame, size_t length)
{
    uint32_t n = htonl(length);
    struct iovec iov[] = { { &n, sizeof(n) }, { (void *)frame, length } };
    g_assert_cmpint(iov_send(fd, iov, ARRAY_SIZE(iov), 0,
                             sizeof(n) + length), ==, sizeof(n) + length);
}

static void receive_frame(int fd, uint8_t *frame, size_t length)
{
    uint32_t n;
    size_t got = 0;
    while (got < sizeof(n)) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        g_assert_cmpint(poll(&pfd, 1, 1000), ==, 1);
        ssize_t ret = recv(fd, (uint8_t *)&n + got, sizeof(n) - got, MSG_DONTWAIT);
        g_assert_cmpint(ret, >, 0);
        got += ret;
    }
    g_assert_cmpuint(ntohl(n), ==, length);
    got = 0;
    while (got < length) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        g_assert_cmpint(poll(&pfd, 1, 1000), ==, 1);
        ssize_t ret = recv(fd, frame + got, length - got, MSG_DONTWAIT);
        g_assert_cmpint(ret, >, 0);
        got += ret;
    }
}

static uint32_t wait_rx(QTestState *q, uint32_t desc)
{
    uint32_t v = OWN;
    for (unsigned i = 0; i < 100 && v & OWN; i++) {
        qtest_clock_step(q, 1000000);
        v = qtest_readl(q, desc + 12);
    }
    return v;
}

static QTestState *start(const char *machine, int *peer)
{
    int sv[2];
    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), ==, 0);
    *peer = sv[0];
    return qtest_initf("-machine %s -nic socket,fd=%d,model=gmac0", machine, sv[1]);
}

static void rx_setup(QTestState *q)
{
    uint32_t d[4] = { cpu_to_le32(RX_BUF_BASE), 0, 0,
                      cpu_to_le32(OWN | BIT(30) | BUF1V) };
    uint8_t zero[256] = { 0 };
    qtest_memwrite(q, RX_DESC_BASE, d, sizeof(d));
    qtest_memwrite(q, RX_BUF_BASE, zero, sizeof(zero));
    qtest_writel(q, BASE + MAC_CONFIG, BIT(0));
    qtest_writel(q, BASE + MAC_PACKET_FILTER, BIT(0));
    qtest_writel(q, BASE + MAC_ADDR0_HI, 0x80001122);
    qtest_writel(q, BASE + MAC_ADDR0_LO, 0x33445566);
    qtest_writel(q, BASE + DMA_CTRL, 2 << 18);
    qtest_writel(q, BASE + DMA_RX_DESC, RX_DESC_BASE);
    qtest_writel(q, BASE + DMA_RX_CTRL2, 0);
    qtest_writel(q, BASE + DMA_RX_TAIL, RX_DESC_BASE + DESC_STRIDE);
    qtest_writel(q, BASE + DMA_RX_CTRL, 0x80081);
}

static void tx_setup(QTestState *q, const uint8_t *frame, size_t len,
                     uint32_t tdes2, uint32_t tdes3_extra)
{
    uint32_t d[4] = { cpu_to_le32(TX_BUF_BASE), 0,
                      cpu_to_le32(tdes2 | len),
                      cpu_to_le32(OWN | FD | LD | len | tdes3_extra) };
    qtest_memwrite(q, TX_DESC_BASE, d, sizeof(d));
    qtest_memwrite(q, TX_BUF_BASE, frame, len);
    qtest_writel(q, BASE + MAC_CONFIG, BIT(1));
    qtest_writel(q, BASE + DMA_CTRL, 2 << 18);
    qtest_writel(q, BASE + DMA_TX_DESC, TX_DESC_BASE);
    qtest_writel(q, BASE + DMA_TX_RING, 0);
    qtest_writel(q, BASE + DMA_TX_CTRL, BIT(0));
    qtest_writel(q, BASE + DMA_TX_TAIL, TX_DESC_BASE + DESC_STRIDE);
}

static const uint8_t plain_frame[60] = {
    0x66,0x55,0x44,0x33,0x22,0x11, 0x02,0,0,0,0,1, 0x08,0,
    0x45,0,0x2e,0,0,0,0,0,64,17,0,0,192,0,2,1,192,0,2,2,
    0x12,0x34,0x56,0x78,0,26,0,0, 'S','3','2','K','3','-','G','M','A','C',0,0,0,0,0,0,0,0
};

static void test_sanity(const void *opaque)
{
    int peer;
    QTestState *q = start(opaque, &peer);
    uint8_t rx[64], tx[60];
    rx_setup(q);
    send_frame(peer, plain_frame, sizeof(plain_frame));
    g_assert_cmphex(wait_rx(q, RX_DESC_BASE), ==, FD | LD | (sizeof(plain_frame) + 4));
    qtest_memread(q, RX_BUF_BASE, rx, sizeof(rx));
    g_assert_cmpmem(rx, sizeof(plain_frame), plain_frame, sizeof(plain_frame));
    tx_setup(q, plain_frame, sizeof(plain_frame), 0, 0);
    receive_frame(peer, tx, sizeof(tx));
    g_assert_cmpmem(tx, sizeof(tx), plain_frame, sizeof(plain_frame));
    qtest_quit(q);
    close(peer);
}

static uint16_t fold_csum(const uint8_t *p, size_t n)
{
    uint32_t sum = 0;
    while (n > 1) { sum += ((uint16_t)p[0] << 8) | p[1]; p += 2; n -= 2; }
    if (n) sum += (uint16_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return ~sum;
}

static void make_ipv4(uint8_t *f, uint8_t proto, bool bad)
{
    memset(f, 0, 60);
    memcpy(f, plain_frame, 12);
    f[12] = 8; f[13] = 0; f[14] = 0x45; f[16] = 0; f[17] = 46;
    f[22] = 64; f[23] = proto;
    f[26] = 192; f[27] = 0; f[28] = 2; f[29] = 1;
    f[30] = 192; f[31] = 0; f[32] = 2; f[33] = 2;
    uint16_t c = fold_csum(f + 14, 20);
    f[24] = c >> 8; f[25] = c;
    if (bad) f[24] ^= 1;
}

static void vlan_frame(uint8_t *f, uint16_t type, uint16_t tag)
{
    memset(f, 0, 60);
    memcpy(f, plain_frame, 12);
    f[12] = type >> 8; f[13] = type;
    f[14] = tag >> 8; f[15] = tag;
    f[16] = 8; f[17] = 0;
    memcpy(f + 18, plain_frame + 14, 42);
}

static uint32_t vlan_hash(const uint8_t *p)
{
    uint32_t crc = 0xffffffffu;
    for (int i = 0; i < 2; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ?
            (crc >> 1) ^ 0xedb88320u : crc >> 1;
    }
    return ~crc;
}

static void test_vlan_real(const void *opaque)
{
    uint8_t f[60], out[64];
    vlan_frame(f, 0x8100, 100);
    for (int mode = 0; mode < 4; mode++) {
        int peer; QTestState *q = start(opaque, &peer);
        rx_setup(q);
        uint32_t ctrl = BIT(24) | BIT(27);
        if (mode == 1) {
            qtest_writel(q, BASE + VLAN_CTRL, BIT(25) | BIT(27));
            qtest_writel(q, BASE + VLAN_HASH, BIT(vlan_hash(f + 14) >> 28));
        } else if (mode == 2) {
            qtest_writel(q, BASE + VLAN_CTRL, ctrl | BIT(17));
            qtest_writel(q, BASE + VLAN_FILTER, 100);
        } else {
            qtest_writel(q, BASE + VLAN_CTRL, ctrl);
            qtest_writel(q, BASE + VLAN_FILTER, mode == 3 ? 101 : 100);
        }
        send_frame(peer, f, sizeof(f));
        uint32_t d = wait_rx(q, RX_DESC_BASE);
        if (mode == 2 || mode == 3) {
            g_assert_cmphex(d & OWN, ==, OWN);
        } else {
            g_assert_false(d & OWN);
        }
        qtest_quit(q); close(peer);
    }

    int peer; QTestState *q = start(opaque, &peer);
    rx_setup(q);
    qtest_writel(q, BASE + VLAN_CTRL, BIT(24) | BIT(27) | (3 << 21));
    qtest_writel(q, BASE + VLAN_FILTER, 100);
    send_frame(peer, f, sizeof(f));
    g_assert_cmphex(wait_rx(q, RX_DESC_BASE), ==, FD | LD | BIT(25) | 60);
    qtest_memread(q, RX_BUF_BASE, out, sizeof(out));
    g_assert_cmphex(out[12] << 8 | out[13], ==, 0x0800);
    g_assert_true(qtest_readl(q, RX_DESC_BASE + 12) & RS0V);
    g_assert_cmphex(qtest_readl(q, RX_DESC_BASE), ==, 100);
    qtest_quit(q); close(peer);
}

static void test_vlan_tx_real(const void *opaque)
{
    uint8_t plain[60], tagged[60], out[64];
    memcpy(plain, plain_frame, sizeof(plain));
    vlan_frame(tagged, 0x8100, 77);
    for (int op = 1; op <= 3; op++) {
        int peer; QTestState *q = start(opaque, &peer);
        qtest_writel(q, BASE + VLAN_INCL, 0x1234 | (op == 3 ? BIT(19) : 0));
        const uint8_t *src = (op == 1 || op == 3) ? tagged : plain;
        size_t want = op == 1 ? 56 : (op == 3 ? 60 : 64);
        tx_setup(q, src, 60, op << 14, 0);
        receive_frame(peer, out, want);
        if (op == 1) g_assert_cmphex(out[12] << 8 | out[13], ==, 0x0800);
        else { g_assert_cmphex(out[12] << 8 | out[13], ==,
                               op == 3 ? 0x88a8 : 0x8100);
               g_assert_cmphex(out[14] << 8 | out[15], ==, 0x1234); }
        qtest_quit(q); close(peer);
    }
}

static void test_checksum_rx_real(const void *opaque)
{
    uint8_t f[60];
    make_ipv4(f, 253, false);
    for (int bad = 0; bad < 2; bad++) {
        int peer; QTestState *q = start(opaque, &peer);
        rx_setup(q); qtest_writel(q, BASE + MAC_CONFIG, BIT(0) | IPC);
        if (bad) f[24] ^= 1;
        send_frame(peer, f, sizeof(f));
        wait_rx(q, RX_DESC_BASE);
        uint32_t r1 = qtest_readl(q, RX_DESC_BASE + 4);
        g_assert_true(r1 & IPV4);
        g_assert_cmphex(r1 & IPHE, ==, bad ? IPHE : 0);
        g_assert_cmphex(qtest_readl(q, RX_DESC_BASE + 12) & BIT(15), ==,
                        bad ? BIT(15) : 0);
        qtest_quit(q); close(peer);
        if (bad) f[24] ^= 1;
    }
}

static uint16_t checksum_no_pseudo(const uint8_t *p, size_t n)
{
    uint32_t sum = 0;
    while (n > 1) { sum += ((uint16_t)p[0] << 8) | p[1]; p += 2; n -= 2; }
    if (n) sum += (uint16_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return ~sum;
}

static void test_queue_selection_real(const void *opaque)
{
    uint8_t tagged[64];
    vlan_frame(tagged, 0x8100, 1);
    const unsigned pcp_values[] = { 1, 3, 5 };
    const unsigned expected_channels[] = { 0, 1, 2 };

    for (unsigned test = 0; test < ARRAY_SIZE(pcp_values); test++) {
        int peer; QTestState *q = start(opaque, &peer);
        unsigned expected = expected_channels[test];
        tagged[14] = pcp_values[test] << 5;
        qtest_writel(q, BASE + MAC_CONFIG, BIT(0));
        qtest_writel(q, BASE + MAC_PACKET_FILTER, 0);
        qtest_writel(q, BASE + VLAN_CTRL, 0);
        qtest_writel(q, BASE + MAC_ADDR0_HI, 0x80001122);
        qtest_writel(q, BASE + MAC_ADDR0_LO, 0x33445566);
        qtest_writel(q, BASE + DMA_CTRL, 2 << 18);
        for (unsigned ch = 0; ch < 3; ch++) {
            uint32_t desc = MULTI_RX_DESC_BASE + ch * 0x100;
            uint32_t buf = MULTI_RX_BUF_BASE + ch * 0x200;
            uint32_t d[4] = { cpu_to_le32(buf), 0, 0,
                              cpu_to_le32(OWN | BIT(30) | BUF1V) };
            qtest_memwrite(q, desc, d, sizeof(d));
            qtest_writel(q, BASE + DMA_CH_BASE + ch * DMA_CH_STRIDE + 0x00,
                         2 << 18);
            qtest_writel(q, BASE + DMA_CH_BASE + ch * DMA_CH_STRIDE + DMA_CH_RX_DESC, desc);
            qtest_writel(q, BASE + DMA_CH_BASE + ch * DMA_CH_STRIDE + DMA_CH_RX_CTRL2, 0);
            qtest_writel(q, BASE + DMA_CH_BASE + ch * DMA_CH_STRIDE + DMA_CH_RX_TAIL,
                         desc + DESC_STRIDE);
            qtest_writel(q, BASE + DMA_CH_BASE + ch * DMA_CH_STRIDE + DMA_CH_RX_CTRL, 0x80091);
        }
        qtest_writel(q, BASE + 0xa0, 2 | (2 << 2) | (2 << 4));
        qtest_writel(q, BASE + 0xa4, 1 << 12);
        qtest_writel(q, BASE + 0xa8, BIT(1) | BIT(8 + 3) | BIT(16 + 5));
        qtest_writel(q, BASE + 0xc30, (0 << 0) | (1 << 8) | (2 << 16));
        send_frame(peer, tagged, sizeof(tagged));
        uint32_t desc = MULTI_RX_DESC_BASE + expected * 0x100;
        uint32_t status = wait_rx(q, desc);
        g_assert_cmphex(status & OWN, ==, 0);
        for (unsigned ch = 0; ch < 3; ch++) {
            if (ch != expected) {
                g_assert_true(qtest_readl(q, MULTI_RX_DESC_BASE + ch * 0x100 + 12) & OWN);
            }
        }
        qtest_quit(q); close(peer);
    }
}

static void test_tsn_registers_real(const void *opaque)
{
    int peer;
    QTestState *q = start(opaque, &peer);
    qtest_writel(q, BASE + 0x234, BIT(0));
    g_assert_cmphex(qtest_readl(q, BASE + 0x234), ==, BIT(0));
    qtest_writel(q, BASE + 0xc84, 0x00000003);
    qtest_writel(q, BASE + 0xc80, BIT(0) | BIT(16));
    g_assert_cmphex(qtest_readl(q, BASE + 0xc84), ==, 3);
    qtest_writel(q, BASE + 0xc50, BIT(0) | BIT(1));
    g_assert_cmphex(qtest_readl(q, BASE + 0xc50), ==, BIT(0) | BIT(1));
    qtest_writel(q, BASE + 0xd00, BIT(2) | (2 << 2));
    qtest_writel(q, BASE + 0xd18, 0x1234);
    g_assert_cmphex(qtest_readl(q, BASE + 0xd00), ==, BIT(2) | (2 << 2));
    g_assert_cmphex(qtest_readl(q, BASE + 0xd18), ==, 0x1234);
    qtest_quit(q);
    close(peer);
}

static void test_ptp_real(const void *opaque)
{
    for (unsigned mode = 0; mode < 2; mode++) {
        int peer; QTestState *q = start(opaque, &peer);
        qtest_writel(q, BASE + PTP_SSIR, mode ? 1 : 20);
        qtest_writel(q, BASE + PTP_TCR, PTP_TCR_TSENA);
        qtest_writel(q, BASE + PTP_STSR, 7);
        qtest_writel(q, BASE + PTP_STNSR, 123);
        g_assert_cmphex(qtest_readl(q, BASE + PTP_STSR), ==, 7);
        g_assert_cmphex(qtest_readl(q, BASE + PTP_STNSR), >=, 123);
        uint32_t before = qtest_readl(q, BASE + PTP_STNSR);
        qtest_clock_step(q, 1000000);
        uint32_t after = qtest_readl(q, BASE + PTP_STNSR);
        g_assert_cmpuint(after, !=, before);
        qtest_writel(q, BASE + PTP_STSUR, 9);
        qtest_writel(q, BASE + PTP_STNSUR, 456);
        g_assert_cmphex(qtest_readl(q, BASE + PTP_STSUR), ==, 9);
        qtest_quit(q); close(peer);
    }
}

static void test_checksum_tx_real(const void *opaque)
{
    uint8_t f[60], out[64];
    for (int proto = 6; proto <= 17; proto += 11) {
        make_ipv4(f, proto, false);
        size_t l4_len = 26;
        f[24] = f[25] = 0;
        size_t l4_sum = proto == 6 ? 50 : 40;
        f[l4_sum] = f[l4_sum + 1] = 0;
        for (int cic = 0; cic <= 3; cic++) {
            int peer; QTestState *q = start(opaque, &peer);
            tx_setup(q, f, sizeof(f), 0, (uint32_t)cic << CIC_SHIFT);
            receive_frame(peer, out, sizeof(f));
            g_assert_cmphex(out[12] << 8 | out[13], ==, 0x0800);
            if (cic == 0) {
                g_assert_cmphex(out[24] << 8 | out[25], ==, 0);
                g_assert_cmphex(out[l4_sum] << 8 | out[l4_sum + 1], ==, 0);
            } else {
                uint16_t got_ip = (out[24] << 8) | out[25];
                out[24] = out[25] = 0;
                g_assert_cmphex(got_ip, ==, fold_csum(out + 14, 20));
                if (cic == 1) {
                    g_assert_cmphex(out[l4_sum] << 8 | out[l4_sum + 1], ==, 0);
                } else {
                    uint16_t got_l4 = (out[l4_sum] << 8) | out[l4_sum + 1];
                    out[l4_sum] = out[l4_sum + 1] = 0;
                    uint16_t expected = checksum_no_pseudo(out + 34, l4_len);
                    if (cic == 3) {
                        uint32_t sum = ((uint16_t)out[26] << 8) | out[27];
                        sum += ((uint16_t)out[28] << 8) | out[29];
                        sum += ((uint16_t)out[30] << 8) | out[31];
                        sum += ((uint16_t)out[32] << 8) | out[33];
                        sum += proto + l4_len;
                        sum += checksum_no_pseudo(out + 34, l4_len);
                        while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
                        expected = ~sum;
                    }
                    g_assert_cmphex(got_l4, ==, expected);
                }
            }
            qtest_quit(q); close(peer);
        }
    }
}

#endif
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
#ifndef _WIN32
    qtest_add_data_func("s32k388/gmac-datapath/sanity", "s32k388", test_sanity);
    qtest_add_data_func("s32k389/gmac-datapath/sanity", "s32k389", test_sanity);
    qtest_add_data_func("s32k388/gmac-datapath/vlan-rx", "s32k388", test_vlan_real);
    qtest_add_data_func("s32k389/gmac-datapath/vlan-rx", "s32k389", test_vlan_real);
    qtest_add_data_func("s32k388/gmac-datapath/vlan-tx", "s32k388", test_vlan_tx_real);
    qtest_add_data_func("s32k389/gmac-datapath/vlan-tx", "s32k389", test_vlan_tx_real);
    qtest_add_data_func("s32k388/gmac-datapath/tsn-registers", "s32k388", test_tsn_registers_real);
    qtest_add_data_func("s32k389/gmac-datapath/tsn-registers", "s32k389", test_tsn_registers_real);
    qtest_add_data_func("s32k388/gmac-datapath/ptp", "s32k388", test_ptp_real);
    qtest_add_data_func("s32k389/gmac-datapath/ptp", "s32k389", test_ptp_real);
    qtest_add_data_func("s32k388/gmac-datapath/queue-selection", "s32k388", test_queue_selection_real);
    qtest_add_data_func("s32k389/gmac-datapath/queue-selection", "s32k389", test_queue_selection_real);
    qtest_add_data_func("s32k388/gmac-datapath/checksum-rx", "s32k388", test_checksum_rx_real);
    qtest_add_data_func("s32k389/gmac-datapath/checksum-rx", "s32k389", test_checksum_rx_real);
    qtest_add_data_func("s32k388/gmac-datapath/checksum-tx", "s32k388", test_checksum_tx_real);
    qtest_add_data_func("s32k389/gmac-datapath/checksum-tx", "s32k389", test_checksum_tx_real);
#endif
    return g_test_run();
}
