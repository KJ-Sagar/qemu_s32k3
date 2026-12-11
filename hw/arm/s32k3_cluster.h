/*
 * S32K3x8 Cortex-M7 core cluster shared by the S32K388 and S32K389 machines.
 *
 * Both parts have four Cortex-M7 cores (CM7_0..CM7_3, RM chapter 7 / 31).
 * CM7_0 and CM7_1 are split-lock capable: with lockstep enabled
 * (UTEST_MISC[LOCKSTEP_EN] -> DCMROF19[29]) CM7_1 is the checker of CM7_0 and
 * CM7_0's TCMs double (ITCM 32->64 KB, DTCM 64->128 KB).
 *
 * Results are RM/workbook-checked, with no silicon comparison.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_ARM_S32K3_CLUSTER_H
#define HW_ARM_S32K3_CLUSTER_H

#include "hw/arm/armv7m.h"
#include "hw/core/clock.h"
#include "hw/misc/s32k3_sysregs.h"
#include "system/memory.h"

#define S32K3_CLUSTER_CORES        4

/* Per-core TCM (memory-map workbook / RM 7.6.3.7) and its system-bus alias. */
#define S32K3_ITCM_DECOUPLED       (32 * KiB)
#define S32K3_DTCM_DECOUPLED       (64 * KiB)
#define S32K3_ITCM_LOCKSTEP        (64 * KiB)
#define S32K3_DTCM_LOCKSTEP        (128 * KiB)
#define S32K3_ITCM_LOCAL_BASE      0x00000000
#define S32K3_DTCM_LOCAL_BASE      0x20000000
#define S32K3_ITCM_BACKDOOR(n)     (0x11000000 + 0x400000 * (n))
#define S32K3_DTCM_BACKDOOR(n)     (0x21000000 + 0x400000 * (n))

/* IVT (RM table 206): boot configuration word and per-core start addresses. */
#define S32K3_IVT_BOOT_CFG_OFS     0x04
#define S32K3_IVT_CORE_ADDR_OFS(n) ((n) == 0 ? 0x0c : (n) == 1 ? 0x14 : \
                                    (n) == 2 ? 0x1c : 0x28)
#define S32K3_IVT_CORE_ENABLE(n)   ((n) == 3 ? BIT(8) : BIT(n))

typedef struct S32K3Cluster S32K3Cluster;

typedef struct S32K3ClusterIrq {
    S32K3Cluster *cl;
    unsigned idx;
} S32K3ClusterIrq;

struct S32K3Cluster {
    ARMv7MState core[S32K3_CLUSTER_CORES];
    MemoryRegion core_mem[S32K3_CLUSTER_CORES];     /* core 1..3 views */
    MemoryRegion itcm[S32K3_CLUSTER_CORES];
    MemoryRegion dtcm[S32K3_CLUSTER_CORES];
    MemoryRegion itcm_bd[S32K3_CLUSTER_CORES];      /* backdoor aliases */
    MemoryRegion dtcm_bd[S32K3_CLUSTER_CORES];

    bool lockstep;              /* CM7_1 checks CM7_0; CM7_0 TCMs doubled */
    bool irq_all_cores;         /* MSCM IRSPRC reset 0xF instead of 0x1 */

    Object *owner;              /* the machine */
    hwaddr flash_base;
    hwaddr flash_size;
    DeviceState *mscm;
    S32K3SysRegsState *me;      /* MC_ME: PRTN0_COREn_ADDR source */
    DeviceState *dcm;

    /* Release state per CM7 core. */
    bool requested[S32K3_CLUSTER_CORES];    /* IVT or MC_ME start request */
    bool wait[S32K3_CLUSTER_CORES];         /* DCMRWF4 CPUWAIT */
    bool running[S32K3_CLUSTER_CORES];
    S32K3ClusterIrq cce_ctx[S32K3_ME_NUM_CORES];
    S32K3ClusterIrq wait_ctx[S32K3_CLUSTER_CORES];
};

/*
 * Create the four cores, their TCMs and backdoor aliases, and the MSCM
 * interrupt router (child "mscm" of @owner, mapped at the MSCM base).  Core 0
 * lives on @sysmem; cores 1..3 get a private view with their own TCM.
 */
void s32k3_cluster_init(S32K3Cluster *cl, Object *owner,
                        MemoryRegion *sysmem, Clock *sysclk,
                        uint32_t reset_vtor, hwaddr flash_base,
                        hwaddr flash_size);

/*
 * After all peripherals exist: load the kernel into core 0, apply the IVT
 * boot addresses, wire MC_ME core-enable and DCM CPUWAIT, and register the
 * reset handler that releases the IVT-enabled cores.
 */
void s32k3_cluster_finish(S32K3Cluster *cl, const char *kernel_filename,
                          DeviceState *me, DeviceState *dcm);

/* Peripheral interrupt input: goes through the MSCM interrupt router. */
qemu_irq s32k3_periph_irq(int irq);

/* Machine property "lockstep-fault": latch the CM7 RCCU1 alarm in DCMROD3. */
void s32k3_cluster_add_fault_property(S32K3Cluster *cl, Object *machine);

#endif
