/*
 * S32K388/S32K389 LPUART tests: all 16 instances (RM memory map + interrupt
 * map workbooks: LPUARTn at the listed base, IRQ 141 + n).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bitops.h"
#include "hw/char/s32k3_uart.h"

#ifndef _WIN32
#include <sys/socket.h>
#include <unistd.h>
#endif

#define NUM_LPUART 16

static const uint32_t lpuart_base[NUM_LPUART] = {
    0x40328000, 0x4032C000, 0x40330000, 0x40334000,
    0x40338000, 0x4033C000, 0x40340000, 0x40344000,
    0x4048C000, 0x40490000, 0x40494000, 0x40498000,
    0x4049C000, 0x404A0000, 0x404A4000, 0x404A8000,
};

#define LPUART_IRQ(n) (141 + (n))

/* Every instance answers on its own window and has independent state. */
static void test_all_instances(const void *machine)
{
    QTestState *qts = qtest_initf("-machine %s", (const char *)machine);

    for (int i = 0; i < NUM_LPUART; i++) {
        uint32_t b = lpuart_base[i];

        g_assert_cmphex(qtest_readl(qts, b + STAT_OFFSET) & (STAT_TDRE | STAT_TC),
                        ==, STAT_TDRE | STAT_TC);
        g_assert_cmphex(qtest_readl(qts, b + BAUD_OFFSET), ==, 0x0F000004);
        qtest_writel(qts, b + MATCH_OFFSET, 0x1000 + i);
    }
    for (int i = 0; i < NUM_LPUART; i++) {
        g_assert_cmphex(qtest_readl(qts, lpuart_base[i] + MATCH_OFFSET), ==,
                        0x1000 + i);
    }
    qtest_quit(qts);
}

/* CTRL[LOOPS]: TX is looped to RX internally on every instance. */
static void test_loopback(const void *machine)
{
    QTestState *qts = qtest_initf("-machine %s", (const char *)machine);

    qtest_irq_intercept_in(qts, "/machine/armv7m");
    for (int i = 0; i < NUM_LPUART; i++) {
        uint32_t b = lpuart_base[i];

        qtest_writel(qts, b + CTRL_OFFSET,
                     CTRL_TE | CTRL_RE | CTRL_LOOPS | CTRL_RIE);
        g_assert_false(qtest_get_irq(qts, LPUART_IRQ(i)));
        qtest_writel(qts, b + DATA_OFFSET, 0xA0 + i);
        g_assert_true(qtest_readl(qts, b + STAT_OFFSET) & STAT_RDRF);
        g_assert_true(qtest_get_irq(qts, LPUART_IRQ(i)));
        /* No other instance's line moves. */
        for (int j = 0; j < NUM_LPUART; j++) {
            if (j != i) {
                g_assert_false(qtest_get_irq(qts, LPUART_IRQ(j)));
            }
        }
        g_assert_cmphex(qtest_readl(qts, b + DATA_OFFSET) & 0xff, ==, 0xA0 + i);
        g_assert_false(qtest_readl(qts, b + STAT_OFFSET) & STAT_RDRF);
        g_assert_false(qtest_get_irq(qts, LPUART_IRQ(i)));
        qtest_writel(qts, b + CTRL_OFFSET, 0);
    }
    qtest_quit(qts);
}

/* TX interrupt per instance (TIE with TDRE set) on its own IRQ number. */
static void test_tx_irq(const void *machine)
{
    QTestState *qts = qtest_initf("-machine %s", (const char *)machine);

    qtest_irq_intercept_in(qts, "/machine/armv7m");
    for (int i = 0; i < NUM_LPUART; i++) {
        uint32_t b = lpuart_base[i];

        qtest_writel(qts, b + CTRL_OFFSET, CTRL_TE | CTRL_TIE);
        g_assert_true(qtest_get_irq(qts, LPUART_IRQ(i)));
        qtest_writel(qts, b + CTRL_OFFSET, CTRL_TE);
        g_assert_false(qtest_get_irq(qts, LPUART_IRQ(i)));
    }
    qtest_quit(qts);
}

#ifndef _WIN32
static void wait_for_flag(QTestState *qts, uint32_t base, uint32_t flag)
{
    for (unsigned tries = 0; tries < 2000; tries++) {
        if (qtest_readl(qts, base + STAT_OFFSET) & flag) {
            return;
        }
        g_usleep(1000);
    }
    g_assert_not_reached();
}

/* -serial 0 is LPUART3; -serial 1 is the first instance after it (LPUART0). */
static void test_serial_pins(const void *machine)
{
    int console_fd, second_fd;
    char byte;
    char *args;
    QTestState *qts;
    int fds[2];
    int third_fds[2];
    int sv_console[2];

    g_assert_cmpint(socketpair(PF_UNIX, SOCK_STREAM, 0, fds), ==, 0);
    g_assert_cmpint(socketpair(PF_UNIX, SOCK_STREAM, 0, third_fds), ==, 0);
    g_assert_cmpint(socketpair(PF_UNIX, SOCK_STREAM, 0, sv_console), ==, 0);

    args = g_strdup_printf("-machine %s -serial chardev:c0 -serial chardev:c1 "
                           "-serial chardev:c2 "
                           "-chardev socket,id=c0,fd=%d "
                           "-chardev socket,id=c1,fd=%d "
                           "-chardev socket,id=c2,fd=%d",
                           (const char *)machine, sv_console[1], fds[1],
                           third_fds[1]);
    qts = qtest_init(args);
    g_free(args);
    console_fd = sv_console[0];
    second_fd = fds[0];
    (void)third_fds;

    /* LPUART3 -> console fd */
    qtest_writel(qts, lpuart_base[3] + CTRL_OFFSET, CTRL_TE | CTRL_RE);
    qtest_writel(qts, lpuart_base[3] + DATA_OFFSET, 'C');
    g_assert_cmpint(recv(console_fd, &byte, 1, 0), ==, 1);
    g_assert_cmpint(byte, ==, 'C');

    /* LPUART0 -> -serial 1 */
    qtest_writel(qts, lpuart_base[0] + CTRL_OFFSET, CTRL_TE | CTRL_RE);
    qtest_writel(qts, lpuart_base[0] + DATA_OFFSET, 'Z');
    g_assert_cmpint(recv(second_fd, &byte, 1, 0), ==, 1);
    g_assert_cmpint(byte, ==, 'Z');
    g_assert_cmpint(send(second_fd, "Y", 1, 0), ==, 1);
    wait_for_flag(qts, lpuart_base[0], STAT_RDRF);
    g_assert_cmphex(qtest_readl(qts, lpuart_base[0] + DATA_OFFSET) & 0xff, ==,
                    'Y');

    /* LPUART1 -> -serial 2 */
    qtest_writel(qts, lpuart_base[1] + CTRL_OFFSET, CTRL_TE);
    qtest_writel(qts, lpuart_base[1] + DATA_OFFSET, 'W');
    g_assert_cmpint(recv(third_fds[0], &byte, 1, 0), ==, 1);
    g_assert_cmpint(byte, ==, 'W');

    close(console_fd);
    close(second_fd);
    close(third_fds[0]);
    qtest_quit(qts);
}
#endif

static void add_machine(const char *machine)
{
    g_autofree char *path = NULL;

    path = g_strdup_printf("%s/lpuart/all-instances", machine);
    qtest_add_data_func(path, machine, test_all_instances);
    g_free(path);
    path = g_strdup_printf("%s/lpuart/loopback", machine);
    qtest_add_data_func(path, machine, test_loopback);
    g_free(path);
    path = g_strdup_printf("%s/lpuart/tx-irq", machine);
    qtest_add_data_func(path, machine, test_tx_irq);
#ifndef _WIN32
    g_free(path);
    path = g_strdup_printf("%s/lpuart/serial-pins", machine);
    qtest_add_data_func(path, machine, test_serial_pins);
#endif
    path = NULL;
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    add_machine("s32k388");
    add_machine("s32k389");
    return g_test_run();
}
