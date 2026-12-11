/*
 * S32K388 SIUL2, UART and LPSPI board tests (shared models, S32K388 machine).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bitops.h"
#include "hw/ssi/s32k3_lpspi.h"
#include "hw/char/s32k3_uart.h"
#include "hw/gpio/s32k389_user_io.h"

#ifndef _WIN32
#include <sys/socket.h>
#include <unistd.h>
#endif

#define SIUL2_BASE          0x40290000
#define SIUL2_DISR0         (SIUL2_BASE + 0x10)
#define SIUL2_DIRER0        (SIUL2_BASE + 0x18)
#define SIUL2_IREER0        (SIUL2_BASE + 0x28)
#define SIUL2_MSCR0         (SIUL2_BASE + 0x240)
#define SIUL2_IMCR528       (SIUL2_BASE + 0x1280)
#define SIUL2_PGPDO0        (SIUL2_BASE + 0x1702)
#define SIUL2_PGPDI0        (SIUL2_BASE + 0x1742)
#define MSCR_IBE             BIT(19)
#define MSCR_OBE             BIT(21)
#define SIUL2_PATH           "/machine/peripheral/siul2"
#define UART_BASE            0x40334000
#define LPSPI0_BASE          0x40358000
#define USER_IO_PATH         "/machine/peripheral/board-io"

static void test_siul2_gpio_data(void)
{
    QTestState *qts = qtest_init("-machine s32k388");

    qtest_irq_intercept_out_named(qts, SIUL2_PATH, "gpio-out");
    qtest_set_irq_in(qts, SIUL2_PATH, "gpio-in", 1, 1);
    qtest_writel(qts, SIUL2_MSCR0 + 4, MSCR_IBE);
    g_assert_cmphex(qtest_readl(qts, SIUL2_MSCR0 + 4), ==, MSCR_IBE);
    g_assert_cmphex(qtest_readb(qts, SIUL2_BASE + 0x1502), ==, 1);
    g_assert_cmphex(qtest_readb(qts, SIUL2_BASE + 0x1743), ==, 0x40);
    g_assert_cmphex(qtest_readw(qts, SIUL2_PGPDI0), ==, 0x4000);

    qtest_writel(qts, SIUL2_MSCR0, MSCR_OBE | MSCR_IBE);
    qtest_writew(qts, SIUL2_PGPDO0, 0x8000);
    g_assert_true(qtest_get_irq(qts, 0));
    g_assert_cmphex(qtest_readw(qts, SIUL2_PGPDI0), ==, 0xc000);
    g_assert_cmphex(qtest_readb(qts, SIUL2_BASE + 0x1503), ==, 1);
    g_assert_cmphex(qtest_readb(qts, SIUL2_BASE + 0x1303), ==, 1);

    qtest_writel(qts, SIUL2_BASE + 0x1780, 0x80000000);
    g_assert_false(qtest_get_irq(qts, 0));
    g_assert_cmphex(qtest_readb(qts, SIUL2_BASE + 0x1303), ==, 0);

    qtest_quit(qts);
}

static void test_siul2_external_irq(void)
{
    QTestState *qts = qtest_init("-machine s32k388");

    qtest_irq_intercept_in(qts, "/machine/armv7m");
    qtest_writel(qts, SIUL2_IMCR528, 1);
    qtest_writel(qts, SIUL2_MSCR0, MSCR_IBE);
    qtest_writel(qts, SIUL2_IREER0, BIT(0));
    qtest_writel(qts, SIUL2_DIRER0, BIT(0));
    qtest_set_irq_in(qts, SIUL2_PATH, "gpio-in", 0, 1);

    g_assert_cmphex(qtest_readl(qts, SIUL2_DISR0), ==, BIT(0));
    g_assert_true(qtest_get_irq(qts, 53));
    qtest_writel(qts, SIUL2_DISR0, BIT(0));
    g_assert_cmphex(qtest_readl(qts, SIUL2_DISR0), ==, 0);
    g_assert_false(qtest_get_irq(qts, 53));
    qtest_writel(qts, SIUL2_BASE + 0x30, BIT(0));
    qtest_set_irq_in(qts, SIUL2_PATH, "gpio-in", 0, 0);
    g_assert_cmphex(qtest_readl(qts, SIUL2_DISR0), ==, BIT(0));
    g_assert_true(qtest_get_irq(qts, 53));

    qtest_quit(qts);
}

#ifndef _WIN32
static void wait_for_uart_flag(QTestState *qts, uint32_t flag)
{
    unsigned tries;

    for (tries = 0; tries < 1000; tries++) {
        if (qtest_readl(qts, UART_BASE + STAT_OFFSET) & flag) {
            return;
        }
        g_usleep(1000);
    }
    g_assert_not_reached();
}

static void test_uart_serial(void)
{
    int serial_fd;
    char byte;
    QTestState *qts = qtest_init_with_serial("-machine s32k388", &serial_fd);

    qtest_irq_intercept_in(qts, "/machine/armv7m");
    qtest_writel(qts, UART_BASE + CTRL_OFFSET, CTRL_TE | CTRL_RE | CTRL_RIE);
    qtest_writel(qts, UART_BASE + DATA_OFFSET, 'T');
    g_assert_cmpint(recv(serial_fd, &byte, 1, 0), ==, 1);
    g_assert_cmpint(byte, ==, 'T');

    g_assert_cmpint(send(serial_fd, "R", 1, 0), ==, 1);
    wait_for_uart_flag(qts, STAT_RDRF);
    g_assert_true(qtest_get_irq(qts, 144));
    g_assert_cmphex(qtest_readl(qts, UART_BASE + DATA_OFFSET), ==, 'R');
    g_assert_false(qtest_get_irq(qts, 144));

    close(serial_fd);
    qtest_quit(qts);
}

static void test_lpspi_flash_transfer(void)
{
    QTestState *qts = qtest_init(
        "-machine s32k388 -device m25p80,bus=lpspi0");
    const uint32_t base = LPSPI0_BASE;

    qtest_irq_intercept_in(qts, "/machine/armv7m");
    qtest_writel(qts, base + S32K3_LPSPI_CFGR1,
                 S32K3_LPSPI_CFGR1_MASTER);
    qtest_writel(qts, base + S32K3_LPSPI_TCR, 7);
    qtest_writel(qts, base + S32K3_LPSPI_IER, S32K3_LPSPI_IER_TCIE);
    qtest_writel(qts, base + S32K3_LPSPI_CR, S32K3_LPSPI_CR_MEN);

    qtest_writel(qts, base + S32K3_LPSPI_TDR, 0x9f);
    qtest_writel(qts, base + S32K3_LPSPI_TDR, 0x00);
    qtest_writel(qts, base + S32K3_LPSPI_TDR, 0x00);
    qtest_writel(qts, base + S32K3_LPSPI_TDR, 0x00);

    g_assert_cmphex(qtest_readl(qts, base + S32K3_LPSPI_RDR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + S32K3_LPSPI_RDR), ==, 0x20);
    g_assert_cmphex(qtest_readl(qts, base + S32K3_LPSPI_RDR), ==, 0x20);
    g_assert_cmphex(qtest_readl(qts, base + S32K3_LPSPI_RDR), ==, 0x14);
    g_assert_true(qtest_readl(qts, base + S32K3_LPSPI_SR) &
                  S32K3_LPSPI_SR_TCF);
    g_assert_true(qtest_get_irq(qts, 165));

    qtest_quit(qts);
}
#endif

static void test_user_buttons_and_leds(void)
{
    QTestState *qts = qtest_init("-machine s32k388");
    unsigned i;

    qtest_irq_intercept_out_named(qts, USER_IO_PATH, "led");
    for (i = 0; i < S32K389_USER_BUTTONS; i++) {
        uint32_t pad = S32K389_USER_BUTTON0_PAD + i;

        qtest_writel(qts, SIUL2_MSCR0 + pad * 4, MSCR_IBE);
        qtest_set_irq_in(qts, USER_IO_PATH, "button", i, 1);
        g_assert_cmphex(qtest_readb(qts, SIUL2_BASE + 0x1500 +
                                    (pad ^ 3)), ==, 1);
    }

    for (i = 0; i < S32K389_USER_LEDS; i++) {
        uint32_t pad = S32K389_USER_LED0_PAD + i;
        hwaddr gpdo = SIUL2_BASE + 0x1300 + (pad ^ 3);

        qtest_writel(qts, SIUL2_MSCR0 + pad * 4, MSCR_OBE);
        qtest_writeb(qts, gpdo, 1);
        g_assert_true(qtest_get_irq(qts, i));
        qtest_writeb(qts, gpdo, 0);
        g_assert_false(qtest_get_irq(qts, i));
    }

    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("s32k388/siul2/gpio-data", test_siul2_gpio_data);
    qtest_add_func("s32k388/user-io/buttons-leds", test_user_buttons_and_leds);
    qtest_add_func("s32k388/siul2/external-irq", test_siul2_external_irq);
#ifndef _WIN32
    qtest_add_func("s32k388/uart/serial", test_uart_serial);
    qtest_add_func("s32k388/lpspi/flash-transfer", test_lpspi_flash_transfer);
#endif
    return g_test_run();
}
