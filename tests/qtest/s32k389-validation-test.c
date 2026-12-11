/*
 * S32K389 flash, memory-map, and guest interrupt validation.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/bitops.h"
#include "hw/adc/s32k3_adc.h"
#include "hw/char/s32k3_uart.h"
#include "hw/misc/s32k389_flash.h"

#ifndef _WIN32
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include <io.h>
#endif

#define CODE_FLASH_BASE       0x00400000
#define CODE_FLASH_SIZE       0x00c00000
#define DATA_FLASH_BASE       0x10000000
#define DATA_FLASH_SIZE       0x00040000
#define UTEST_FLASH_BASE      0x1b000000
#define UTEST_FLASH_SIZE      0x00002000
#define ERM_CR2               (S32K389_ERM0_BASE + 0x08)
#define ERM_SR2               (S32K389_ERM0_BASE + 0x18)
#define ERM_EAR17             (S32K389_ERM0_BASE + 0x210)
#define ERM_EAR18             (S32K389_ERM0_BASE + 0x220)
#define ERM_EAR19             (S32K389_ERM0_BASE + 0x230)
#define ERM_CNT17             (S32K389_ERM0_BASE + 0x218)
#define PFC_QEMU_ECC_ADDR     0xff0
#define PFC_QEMU_ECC_INJECT   0xff4
#define PFC_ECC_SINGLE        BIT(0)
#define PFC_ECC_MULTI         BIT(1)
#define PFC_ECC_PORT1         BIT(8)
#define SRAM_COUNTER          0x20400000
#define UART_IRQ              144
#define ADC0_BASE             0x400a0000

static void close_temp_fd(int fd)
{
#ifndef _WIN32
    close(fd);
#else
    _close(fd);
#endif
}

static void test_flash_ecc_reporting(void)
{
    const uint32_t cr2_enable = BIT(27) | BIT(26) | BIT(23) | BIT(22) |
                                BIT(19) | BIT(18) | BIT(15) | BIT(14);
    const uint32_t pfc0_addr = 0x00401230;
    const uint32_t pfc0_port1_addr = 0x00505670;
    const uint32_t pfc1_addr = 0x00409ab8;
    QTestState *qts = qtest_init("-machine s32k389");

    qtest_irq_intercept_in(qts, "/machine/armv7m");

    g_assert_cmphex(qtest_readl(qts, S32K389_PFC0_BASE), ==, 3);
    g_assert_cmphex(qtest_readl(qts, S32K389_PFC0_BASE + 0x10), ==, 0);
    g_assert_cmphex(qtest_readl(qts, S32K389_PFC0_BASE + 0x14),
                    ==, UINT32_MAX);
    g_assert_cmphex(qtest_readl(qts, S32K389_PFC1_BASE), ==, 3);
    g_assert_cmphex(qtest_readl(qts, S32K389_ERM0_BASE + 0x18), ==, 0);

    qtest_writel(qts, S32K389_PFC0_BASE, 0x21);
    qtest_writel(qts, S32K389_PFC1_BASE, 0x12);
    g_assert_cmphex(qtest_readl(qts, S32K389_PFC0_ALT_BASE), ==, 0x21);
    g_assert_cmphex(qtest_readl(qts, S32K389_PFC1_ALT_BASE), ==, 0x12);

    qtest_writel(qts, ERM_CR2, cr2_enable);

    qtest_writel(qts, S32K389_PFC0_BASE + PFC_QEMU_ECC_ADDR, pfc0_addr);
    qtest_writel(qts, S32K389_PFC0_BASE + PFC_QEMU_ECC_INJECT,
                 PFC_ECC_SINGLE);
    g_assert_cmphex(qtest_readl(qts, ERM_SR2), ==, BIT(27));
    g_assert_cmphex(qtest_readl(qts, ERM_EAR17), ==, pfc0_addr);
    g_assert_cmphex(qtest_readl(qts, ERM_CNT17), ==, 1);
    g_assert_true(qtest_get_irq(qts, S32K389_ERM_SINGLE_IRQ));
    g_assert_false(qtest_get_irq(qts, S32K389_ERM_MULTI_IRQ));

    qtest_writel(qts, ERM_SR2, BIT(27));
    g_assert_cmphex(qtest_readl(qts, ERM_SR2), ==, 0);
    g_assert_false(qtest_get_irq(qts, S32K389_ERM_SINGLE_IRQ));

    qtest_writel(qts, S32K389_PFC0_BASE + PFC_QEMU_ECC_ADDR,
                 pfc0_port1_addr);
    qtest_writel(qts, S32K389_PFC0_BASE + PFC_QEMU_ECC_INJECT,
                 PFC_ECC_MULTI | PFC_ECC_PORT1);
    g_assert_cmphex(qtest_readl(qts, ERM_SR2), ==, BIT(22));
    g_assert_cmphex(qtest_readl(qts, ERM_EAR18), ==, pfc0_port1_addr);
    g_assert_true(qtest_get_irq(qts, S32K389_ERM_MULTI_IRQ));
    qtest_writel(qts, ERM_SR2, BIT(22));
    g_assert_false(qtest_get_irq(qts, S32K389_ERM_MULTI_IRQ));

    qtest_writel(qts, S32K389_PFC1_BASE + PFC_QEMU_ECC_ADDR, pfc1_addr);
    qtest_writel(qts, S32K389_PFC1_BASE + PFC_QEMU_ECC_INJECT,
                 PFC_ECC_SINGLE);
    g_assert_cmphex(qtest_readl(qts, ERM_SR2), ==, BIT(19));
    g_assert_cmphex(qtest_readl(qts, ERM_EAR19), ==, pfc1_addr);
    g_assert_true(qtest_get_irq(qts, S32K389_ERM_SINGLE_IRQ));

    qtest_writel(qts, ERM_SR2, BIT(19));
    g_assert_false(qtest_get_irq(qts, S32K389_ERM_SINGLE_IRQ));
    qtest_quit(qts);
}

static void test_memory_region_boundaries(void)
{
    static const struct {
        uint32_t base;
        uint32_t size;
    } flash_blocks[] = {
        { 0x00400000, 0x00100000 }, { 0x00500000, 0x00100000 },
        { 0x00600000, 0x00200000 }, { 0x00800000, 0x00200000 },
        { 0x00a00000, 0x00100000 }, { 0x00b00000, 0x00100000 },
        { 0x00c00000, 0x00200000 }, { 0x00e00000, 0x00200000 },
    };
    static const struct {
        uint32_t base;
        uint32_t size;
    } ram_regions[] = {
        { 0x00000000, 0x00008000 }, { 0x20000000, 0x00010000 },
        { 0x11000000, 0x00008000 }, { 0x21000000, 0x00010000 },
        { 0x20400000, 0x00010000 },
        { 0x20410000, 0x00070000 }, { 0x20480000, 0x00080000 },
        { 0x20500000, 0x00080000 }, { 0x20580000, 0x00060000 },
    };
    g_autofree char *image_path = NULL;
    g_autofree uint8_t *image = g_malloc0(CODE_FLASH_SIZE);
    GError *error = NULL;
    int fd;
    QTestState *qts;
    unsigned i;

    fd = g_file_open_tmp("s32k389-flash-image-XXXXXX", &image_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close_temp_fd(fd);
    for (i = 0; i < ARRAY_SIZE(flash_blocks); i++) {
        image[flash_blocks[i].base - CODE_FLASH_BASE] = 0x20 + i;
        image[flash_blocks[i].base - CODE_FLASH_BASE +
              flash_blocks[i].size - 1] = 0x80 + i;
    }
    g_assert_true(g_file_set_contents(image_path, (const gchar *)image,
                                      CODE_FLASH_SIZE, &error));
    g_assert_no_error(error);

    qts = qtest_initf("-machine s32k389 -kernel %s", image_path);
    g_assert_cmpint(remove(image_path), ==, 0);
    for (i = 0; i < ARRAY_SIZE(flash_blocks); i++) {
        g_assert_cmphex(qtest_readb(qts, flash_blocks[i].base), ==, 0x20 + i);
        g_assert_cmphex(qtest_readb(qts, flash_blocks[i].base +
                                    flash_blocks[i].size - 1), ==, 0x80 + i);
    }
    g_assert_cmphex(qtest_readb(qts, CODE_FLASH_BASE + CODE_FLASH_SIZE),
                    ==, 0);
    g_assert_cmphex(qtest_readb(qts, DATA_FLASH_BASE), ==, 0);
    g_assert_cmphex(qtest_readb(qts, DATA_FLASH_BASE + DATA_FLASH_SIZE - 1),
                    ==, 0);
    g_assert_cmphex(qtest_readb(qts, UTEST_FLASH_BASE), ==, 0);
    g_assert_cmphex(qtest_readb(qts, UTEST_FLASH_BASE + UTEST_FLASH_SIZE - 1),
                    ==, 0);

    for (i = 0; i < ARRAY_SIZE(ram_regions); i++) {
        uint32_t start = ram_regions[i].base;
        uint32_t end = start + ram_regions[i].size - 1;
        uint8_t start_value = 0x31 + i;
        uint8_t end_value = 0xa1 + i;

        qtest_writeb(qts, start, start_value);
        qtest_writeb(qts, end, end_value);
        g_assert_cmphex(qtest_readb(qts, start), ==, start_value);
        g_assert_cmphex(qtest_readb(qts, end), ==, end_value);
    }
    g_assert_cmphex(qtest_readb(qts, 0x205e0000), ==, 0);

    qtest_quit(qts);
}

static void test_potentiometer_adc_samples(void)
{
    QTestState *qts = qtest_init("-machine s32k389 "
                                 "-global s32k3-adc.pot0-sample=291 "
                                 "-global s32k3-adc.pot1-sample=2748");

    qtest_writel(qts, ADC0_BASE + S32K3_ADC_NCMR2, BIT(0) | BIT(1));
    qtest_writel(qts, ADC0_BASE + S32K3_ADC_MCR,
                 S32K3_ADC_MCR_NSTART);

    g_assert_true(qtest_readl(qts, ADC0_BASE + S32K3_ADC_ECDR(0)) &
                  S32K3_ADC_CDR_VALID);
    g_assert_cmphex(qtest_readl(qts, ADC0_BASE + S32K3_ADC_ECDR(0)) &
                    S32K3_ADC_CDR_CDATA_MASK, ==, 291);
    g_assert_cmphex(qtest_readl(qts, ADC0_BASE + S32K3_ADC_ECDR(1)) &
                    S32K3_ADC_CDR_CDATA_MASK, ==, 2748);

    qtest_quit(qts);
}

/*
 * MSCM interrupt router: IRSPRCn steers each peripheral IRQ to the NVICs of
 * cores 0-3.  The ERM single-bit ECC interrupt (IRQ 36) is the stimulus; the
 * NVIC input of one core at a time is observed through qtest IRQ intercept.
 */
#define MSCM_BASE             0x40260000
#define MSCM_IRSPRC(n)        (MSCM_BASE + 0x880 + 2 * (n))

static void raise_erm_single(QTestState *qts)
{
    const uint32_t cr2_enable = BIT(27) | BIT(26) | BIT(23) | BIT(22) |
                                BIT(19) | BIT(18) | BIT(15) | BIT(14);

    qtest_writel(qts, ERM_CR2, cr2_enable);
    qtest_writel(qts, S32K389_PFC0_BASE + PFC_QEMU_ECC_ADDR, 0x00401230);
    qtest_writel(qts, S32K389_PFC0_BASE + PFC_QEMU_ECC_INJECT,
                 PFC_ECC_SINGLE);
    g_assert_cmphex(qtest_readl(qts, ERM_SR2), ==, BIT(27));
}

static void test_irq_routing(void)
{
    const int irq = S32K389_ERM_SINGLE_IRQ;
    QTestState *qts = qtest_init("-machine s32k389");

    qtest_irq_intercept_in(qts, "/machine/armv7m");

    /* Reset default: core 0 only (documented deviation from RM's 0xF). */
    g_assert_cmphex(qtest_readw(qts, MSCM_IRSPRC(irq)), ==, 0x1);
    raise_erm_single(qts);
    g_assert_true(qtest_get_irq(qts, irq));

    /* Steering core 0 away drops the line at its NVIC; 0 = disabled. */
    qtest_writew(qts, MSCM_IRSPRC(irq), 0x2);
    g_assert_false(qtest_get_irq(qts, irq));
    qtest_writew(qts, MSCM_IRSPRC(irq), 0x0);
    g_assert_false(qtest_get_irq(qts, irq));
    /* Re-enabling while the source is still asserted raises it again. */
    qtest_writew(qts, MSCM_IRSPRC(irq), 0xf);
    g_assert_true(qtest_get_irq(qts, irq));
    /* Clearing the source deasserts it. */
    qtest_writel(qts, ERM_SR2, BIT(27));
    g_assert_false(qtest_get_irq(qts, irq));

    /* LOCK freezes the route; neighbouring IRQs are unaffected. */
    qtest_writew(qts, MSCM_IRSPRC(irq), 0x8002);
    qtest_writew(qts, MSCM_IRSPRC(irq), 0x0001);
    g_assert_cmphex(qtest_readw(qts, MSCM_IRSPRC(irq)), ==, 0x8002);
    g_assert_cmphex(qtest_readw(qts, MSCM_IRSPRC(irq + 1)), ==, 0x1);
    /* Bits 4..14 are reserved. */
    qtest_writew(qts, MSCM_IRSPRC(irq + 1), 0x7ff3);
    g_assert_cmphex(qtest_readw(qts, MSCM_IRSPRC(irq + 1)), ==, 0x3);
    qtest_quit(qts);
}

/* Observe the NVIC input of core @core (0..3) while IRSPRC is @routes. */
static bool irq_seen_on_core(int core, const char *machine_opts,
                             uint16_t routes)
{
    const int irq = S32K389_ERM_SINGLE_IRQ;
    char *args = g_strdup_printf("-machine s32k389%s", machine_opts);
    QTestState *qts = qtest_init(args);
    bool seen;

    g_free(args);
    qtest_irq_intercept_in(qts, core ? (core == 1 ? "/machine/core1" :
                                        core == 2 ? "/machine/core2" :
                                                    "/machine/core3")
                                     : "/machine/armv7m");
    if (routes != 0xffff) {
        qtest_writew(qts, MSCM_IRSPRC(irq), routes);
    }
    raise_erm_single(qts);
    seen = qtest_get_irq(qts, irq);
    qtest_quit(qts);
    return seen;
}

static void test_irq_routing_cores(void)
{
    int c;

    /* Each core sees the interrupt exactly when its IRSPRC bit is set. */
    for (c = 0; c < 4; c++) {
        g_assert_true(irq_seen_on_core(c, "", BIT(c)));
        g_assert_false(irq_seen_on_core(c, "", 0xf & ~BIT(c)));
    }
    /* Default reset value reaches core 0 only; irq-all-cores=on is the RM's
     * 0xF reset value. */
    g_assert_true(irq_seen_on_core(0, "", 0xffff));
    for (c = 1; c < 4; c++) {
        g_assert_false(irq_seen_on_core(c, "", 0xffff));
        g_assert_true(irq_seen_on_core(c, ",irq-all-cores=on", 0xffff));
    }
}

#ifndef _WIN32
static void write_le32(uint8_t *data, size_t offset, uint32_t value)
{
    value = cpu_to_le32(value);
    memcpy(data + offset, &value, sizeof(value));
}

static char *create_uart_isr_firmware(void)
{
    static const uint8_t code[] = {
        0x09, 0x48, 0x4f, 0xf4, 0x30, 0x11, 0x01, 0x60,
        0x08, 0x48, 0x01, 0x21, 0x09, 0x04, 0x01, 0x60,
        0x07, 0x48, 0x52, 0x21, 0x01, 0x60, 0xfe, 0xe7,
        0x05, 0x48, 0x01, 0x68, 0x4f, 0xf0, 0x01, 0x50,
        0x01, 0x21, 0x01, 0x60, 0x70, 0x47, 0x00, 0x00,
        0x18, 0x40, 0x33, 0x40, 0x10, 0xe1, 0x00, 0xe0,
        0x1c, 0x40, 0x33, 0x40,
    };
    uint8_t image[0x2000 + 0x284 + sizeof(code)] = { 0 };
    uint8_t *vectors = image + 0x2000;
    g_autofree char *path = NULL;
    GError *error = NULL;
    int fd;

    write_le32(vectors, 0x000, 0x2047fff0);
    write_le32(vectors, 0x004, 0x00402285);
    write_le32(vectors, 0x280, 0x0040229d);
    memcpy(vectors + 0x284, code, sizeof(code));

    fd = g_file_open_tmp("s32k389-uart-isr-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close_temp_fd(fd);
    g_assert_true(g_file_set_contents(path, (const gchar *)image,
                                      sizeof(image), &error));
    g_assert_no_error(error);
    return g_steal_pointer(&path);
}

static void test_guest_uart_isr(void)
{
    g_autofree char *firmware_path = create_uart_isr_firmware();
    g_autofree char *args = NULL;
    int serial_fd;
    QTestState *qts;
    struct pollfd pfd = { .events = POLLIN };
    char byte;
    unsigned tries;

    args = g_strdup_printf("-machine s32k389 -kernel %s -accel tcg -S",
                           firmware_path);
    qts = qtest_init_with_serial(args, &serial_fd);
    g_assert_cmpint(remove(firmware_path), ==, 0);
    qtest_irq_intercept_in(qts, "/machine/armv7m");
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    pfd.fd = serial_fd;
    for (tries = 0; tries < 5000; tries++) {
        if (poll(&pfd, 1, 1) == 1) {
            g_assert_cmpint(recv(serial_fd, &byte, 1, 0), ==, 1);
            if (byte == 'R') {
                break;
            }
        }
    }
    g_assert_cmpuint(tries, <, 5000);
    g_assert_cmpint(send(serial_fd, "I", 1, 0), ==, 1);

    for (tries = 0; tries < 5000; tries++) {
        if (qtest_readl(qts, SRAM_COUNTER) == 1) {
            break;
        }
        g_usleep(1000);
    }
    g_assert_cmpuint(tries, <, 5000);
    g_assert_false(qtest_get_irq(qts, UART_IRQ));

    close(serial_fd);
    qtest_quit(qts);
}
#endif

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("s32k389/flash/ecc-reporting",
                   test_flash_ecc_reporting);
    qtest_add_func("s32k389/memory/region-boundaries",
                   test_memory_region_boundaries);
    qtest_add_func("s32k389/adc/potentiometer-samples",
                   test_potentiometer_adc_samples);
    qtest_add_func("s32k389/interrupt/mscm-irq-routing", test_irq_routing);
    qtest_add_func("s32k389/interrupt/mscm-irq-routing-cores",
                   test_irq_routing_cores);
#ifndef _WIN32
    qtest_add_func("s32k389/interrupt/guest-uart-isr",
                   test_guest_uart_isr);
#endif
    return g_test_run();
}
