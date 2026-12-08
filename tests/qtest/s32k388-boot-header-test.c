/*
 * S32K388 boot-header (IVT) vector table selection.
 *
 * The boot ROM finds the application through the IVT at the start of code
 * flash: tag 0x5AA55AA5 at +0x00 and the application boot pointer at +0x0C.
 * The model sets VTOR from it; without a valid IVT it falls back to
 * 0x402000 (INT_CODE_FLASH0_CORE0_VTOR).  SCB is only visible to the CPU, so
 * the test firmware reads SCB->VTOR itself and stores it to SRAM.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"

#define MACHINE        "s32k388"
#define FLASH_BASE     0x00400000u
#define DEFAULT_VTOR   0x00402000u
#define RESULT_ADDR    0x20400000u
#define STACK_TOP      0x20400800u
#define IVT_TAG        0x5aa55aa5u
#define IMAGE_SIZE     0x4000

static void put32(uint8_t *image, size_t off, uint32_t value)
{
    value = cpu_to_le32(value);
    memcpy(image + off, &value, sizeof(value));
}

/* Vector table with a reset handler that stores SCB->VTOR to RESULT_ADDR. */
static void put_vtor_probe(uint8_t *image, size_t table_off)
{
    static const uint16_t code[] = {
        0x4803,                 /* ldr r0, [pc, #12]  ; =0xE000ED08 */
        0x6801,                 /* ldr r1, [r0]       ; r1 = SCB->VTOR */
        0x4a03,                 /* ldr r2, [pc, #12]  ; =RESULT_ADDR */
        0x6011,                 /* str r1, [r2] */
        0xe7fe,                 /* b . */
        0xbf00, 0xbf00, 0xbf00, /* pad to literal pool */
    };
    size_t code_off = table_off + 0x80;
    unsigned i;

    put32(image, table_off + 0x0, STACK_TOP);
    put32(image, table_off + 0x4, (FLASH_BASE + code_off) | 1);
    for (i = 0; i < G_N_ELEMENTS(code); i++) {
        image[code_off + 2 * i] = code[i] & 0xff;
        image[code_off + 2 * i + 1] = code[i] >> 8;
    }
    put32(image, code_off + 0x10, 0xe000ed08);
    put32(image, code_off + 0x14, RESULT_ADDR);
}

static uint32_t run_and_read_vtor(const uint8_t *image)
{
    g_autofree char *path = NULL;
    g_autofree char *args = NULL;
    GError *error = NULL;
    QTestState *qts;
    uint32_t vtor = 0;
    unsigned tries;
    int fd;

    fd = g_file_open_tmp("s32k3-boot-header-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    g_assert_true(g_file_set_contents(path, (const gchar *)image, IMAGE_SIZE,
                                      &error));
    g_assert_no_error(error);

    args = g_strdup_printf("-machine " MACHINE " -kernel %s -accel tcg -S",
                           path);
    qts = qtest_init(args);
    g_assert_cmpint(remove(path), ==, 0);
    qtest_writel(qts, RESULT_ADDR, 0);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    for (tries = 0; tries < 2000 && !vtor; tries++) {
        g_usleep(1000);
        vtor = qtest_readl(qts, RESULT_ADDR);
    }
    qtest_quit(qts);
    return vtor;
}

static void test_ivt_selects_vtor(void)
{
    uint8_t image[IMAGE_SIZE] = { 0 };

    put32(image, 0x00, IVT_TAG);
    put32(image, 0x0c, FLASH_BASE + 0x1000);        /* boot pointer */
    put_vtor_probe(image, 0x1000);                  /* the IVT target */
    put_vtor_probe(image, 0x2000);                  /* the default; decoy */
    g_assert_cmphex(run_and_read_vtor(image), ==, FLASH_BASE + 0x1000);
}

static void test_no_ivt_uses_default(void)
{
    uint8_t image[IMAGE_SIZE] = { 0 };

    put_vtor_probe(image, 0x1000);                  /* decoy, no IVT */
    put_vtor_probe(image, 0x2000);
    g_assert_cmphex(run_and_read_vtor(image), ==, DEFAULT_VTOR);
}

static void test_bad_tag_uses_default(void)
{
    uint8_t image[IMAGE_SIZE] = { 0 };

    put32(image, 0x00, IVT_TAG ^ 1);
    put32(image, 0x0c, FLASH_BASE + 0x1000);
    put_vtor_probe(image, 0x1000);
    put_vtor_probe(image, 0x2000);
    g_assert_cmphex(run_and_read_vtor(image), ==, DEFAULT_VTOR);
}

static void test_bad_boot_pointer_uses_default(void)
{
    uint8_t image[IMAGE_SIZE] = { 0 };

    /* Valid tag, but the pointer is misaligned: VTOR needs 128-byte steps. */
    put32(image, 0x00, IVT_TAG);
    put32(image, 0x0c, FLASH_BASE + 0x1004);
    put_vtor_probe(image, 0x1000);
    put_vtor_probe(image, 0x2000);
    g_assert_cmphex(run_and_read_vtor(image), ==, DEFAULT_VTOR);

    /* Pointer outside the code-flash window. */
    put32(image, 0x0c, 0x20400000);
    g_assert_cmphex(run_and_read_vtor(image), ==, DEFAULT_VTOR);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func(MACHINE "/boot-header/ivt-selects-vtor",
                   test_ivt_selects_vtor);
    qtest_add_func(MACHINE "/boot-header/no-ivt-default",
                   test_no_ivt_uses_default);
    qtest_add_func(MACHINE "/boot-header/bad-tag-default",
                   test_bad_tag_uses_default);
    qtest_add_func(MACHINE "/boot-header/bad-boot-pointer-default",
                   test_bad_boot_pointer_uses_default);
    return g_test_run();
}
