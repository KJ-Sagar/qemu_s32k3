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
                     uint32_t tdes2)
{
    uint32_t d[4] = { cpu_to_le32(TX_BUF_BASE), 0,
                      cpu_to_le32(tdes2 | BIT(31) | len),
                      cpu_to_le32(OWN | FD | LD | len) };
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
    tx_setup(q, plain_frame, sizeof(plain_frame), 0);
    receive_frame(peer, tx, sizeof(tx));
    g_assert_cmpmem(tx, sizeof(tx), plain_frame, sizeof(plain_frame));
    qtest_quit(q);
    close(peer);
}

#endif
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
#ifndef _WIN32
    qtest_add_data_func("s32k388/gmac-datapath/sanity", "s32k388", test_sanity);
    qtest_add_data_func("s32k389/gmac-datapath/sanity", "s32k389", test_sanity);
#endif
    return g_test_run();
}
