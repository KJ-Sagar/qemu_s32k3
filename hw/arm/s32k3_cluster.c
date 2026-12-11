/*
 * S32K3x8 Cortex-M7 core cluster (shared by S32K388 and S32K389).
 *
 * Boot model (RM chapter 7 MSCM, 31 reset, 46 MC_ME, IVT table 206):
 *  - CM7_0 is the boot core and always runs.
 *  - CM7_1..3 are held in reset.  They are released either by the IVT boot
 *    configuration word (CM7_n_ENABLE) when the image is loaded, or later by
 *    software through MC_ME PRTN0_COREn_PCONF[CCE] + PUPD key sequence, which
 *    starts the core at the vector table in PRTN0_COREn_ADDR.  DCM DCMRWF4
 *    CM7_n_CPUW holds a released core in wait until it is cleared.
 *  - Lockstep: CM7_1 is the checker of CM7_0.  It never runs, has no TCM, and
 *    CM7_0 gets the doubled TCMs.  DCMROF19[29] and CPxCFG2 report the mode.
 *
 * Assumptions (RM-checked, no silicon comparison): CPUWAIT is only honoured
 * for CM7_1..3; CM7_0 is not held.  The permanent CM7_2 checker pair is not
 * represented as a second CPU.  Cores 2/3 can see CM7_0's TCM at the local
 * addresses beyond their own (smaller) TCM, where real hardware bus-faults.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/qdev.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/loader.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "hw/arm/s32k3_cluster.h"
#include "hw/arm/boot.h"
#include "target/arm/cpu.h"
#include "target/arm/arm-powerctl.h"
#include "qemu/bswap.h"
#include "system/system.h"
#include "system/reset.h"
#include "qapi/visitor.h"

#define S32K3_IVT_TAG          0x5AA55AA5u
#define S32K3_IVT_BYTES        0x2c
#define S32K3_NUM_IRQ          240

/* MC_ME core index (PRTN0_COREn) driving each CM7: CM7_2 = CORE4, CM7_3 = CORE3 */
static const int cm7_to_me_core[S32K3_CLUSTER_CORES] = { 0, 1, 4, 3 };

static int me_core_to_cm7(unsigned me_core)
{
    for (int c = 0; c < S32K3_CLUSTER_CORES; c++) {
        if (cm7_to_me_core[c] == me_core) {
            return c;
        }
    }
    return -1;
}

/* Every peripheral interrupt goes through the MSCM interrupt router. */
qemu_irq s32k3_periph_irq(int irq)
{
    Object *mscm = object_resolve_path_component(
                       object_resolve_path("/machine", NULL), "mscm");

    return qdev_get_gpio_in_named(DEVICE(mscm), "irq-in", irq);
}

static bool ivt_valid(const uint32_t *ivt)
{
    return ivt && ldl_le_p(&ivt[0]) == S32K3_IVT_TAG;
}

static bool vtor_ok(S32K3Cluster *cl, uint32_t vtor)
{
    return vtor >= cl->flash_base && vtor < cl->flash_base + cl->flash_size &&
           !(vtor & 0x7f);
}

static void set_boot_vtor(ARMv7MState *core, uint32_t vtor)
{
    /* Read by the CPU reset handler, so it can be set after realize. */
    core->cpu->init_svtor = vtor;
    core->cpu->init_nsvtor = vtor;
}

static unsigned tcm_itcm_size(S32K3Cluster *cl, unsigned c)
{
    return (cl->lockstep && c == 0) ? S32K3_ITCM_LOCKSTEP
                                    : S32K3_ITCM_DECOUPLED;
}

static unsigned tcm_dtcm_size(S32K3Cluster *cl, unsigned c)
{
    return (cl->lockstep && c == 0) ? S32K3_DTCM_LOCKSTEP
                                    : S32K3_DTCM_DECOUPLED;
}

static void cluster_init_core(S32K3Cluster *cl, Object *owner,
                              MemoryRegion *sysmem, Clock *sysclk,
                              uint32_t reset_vtor, unsigned c)
{
    static const char *const names[S32K3_CLUSTER_CORES] = {
        "armv7m", "core1", "core2", "core3"
    };
    ARMv7MState *core = &cl->core[c];
    MemoryRegion *view = sysmem;
    char name[40];
    bool has_tcm = !(cl->lockstep && c == 1);

    if (c > 0) {
        /* Private view: system bus alias with this core's own TCM on top. */
        snprintf(name, sizeof(name), "%s.mem", names[c]);
        memory_region_init_alias(&cl->core_mem[c], owner, name, sysmem, 0,
                                 UINT32_MAX);
        view = &cl->core_mem[c];
    }
    if (has_tcm) {
        snprintf(name, sizeof(name), "%s.itcm", names[c]);
        memory_region_init_ram(&cl->itcm[c], NULL, name,
                               tcm_itcm_size(cl, c), &error_fatal);
        snprintf(name, sizeof(name), "%s.dtcm", names[c]);
        memory_region_init_ram(&cl->dtcm[c], NULL, name,
                               tcm_dtcm_size(cl, c), &error_fatal);
        memory_region_add_subregion_overlap(view, S32K3_ITCM_LOCAL_BASE,
                                            &cl->itcm[c], 1);
        memory_region_add_subregion_overlap(view, S32K3_DTCM_LOCAL_BASE,
                                            &cl->dtcm[c], 1);
        /* Backdoor aliases (memory-map workbook): ITCM_n / DTCM_n. */
        snprintf(name, sizeof(name), "%s.itcm-backdoor", names[c]);
        memory_region_init_alias(&cl->itcm_bd[c], owner, name, &cl->itcm[c],
                                 0, tcm_itcm_size(cl, c));
        memory_region_add_subregion(sysmem, S32K3_ITCM_BACKDOOR(c),
                                    &cl->itcm_bd[c]);
        snprintf(name, sizeof(name), "%s.dtcm-backdoor", names[c]);
        memory_region_init_alias(&cl->dtcm_bd[c], owner, name, &cl->dtcm[c],
                                 0, tcm_dtcm_size(cl, c));
        memory_region_add_subregion(sysmem, S32K3_DTCM_BACKDOOR(c),
                                    &cl->dtcm_bd[c]);
    }

    object_initialize_child(owner, names[c], core, TYPE_ARMV7M);
    qdev_prop_set_string(DEVICE(core), "cpu-type",
                         ARM_CPU_TYPE_NAME("cortex-m7"));
    qdev_prop_set_uint32(DEVICE(core), "init-svtor", reset_vtor);
    qdev_prop_set_uint32(DEVICE(core), "init-nsvtor", reset_vtor);
    qdev_prop_set_uint32(DEVICE(core), "mpu-ns-regions", 0);
    qdev_prop_set_uint32(DEVICE(core), "mpu-s-regions", 0);
    qdev_prop_set_uint8(DEVICE(core), "num-prio-bits", 4);
    qdev_prop_set_uint32(DEVICE(core), "num-irq", S32K3_NUM_IRQ);
    qdev_prop_set_bit(DEVICE(core), "start-powered-off", c != 0);
    object_property_set_link(OBJECT(core), "memory", OBJECT(view),
                             &error_abort);
    qdev_connect_clock_in(DEVICE(core), "cpuclk", sysclk);
    sysbus_realize(SYS_BUS_DEVICE(core), &error_fatal);
}

void s32k3_cluster_init(S32K3Cluster *cl, Object *owner,
                        MemoryRegion *sysmem, Clock *sysclk,
                        uint32_t reset_vtor, hwaddr flash_base,
                        hwaddr flash_size)
{
    DeviceState *dev;
    char pin[16];

    cl->owner = owner;
    cl->flash_base = flash_base;
    cl->flash_size = flash_size;

    for (unsigned c = 0; c < S32K3_CLUSTER_CORES; c++) {
        cluster_init_core(cl, owner, sysmem, sysclk, reset_vtor, c);
    }

    /*
     * MSCM with the interrupt router.  IRSPRC reset is 0x1 (core 0 only)
     * instead of the RM's 0xF: cores 1-3 are held in reset on silicon until
     * released, and software that releases them on QEMU would otherwise run
     * every ISR on all cores.  irq-all-cores=on selects the RM value 0xF.
     */
    dev = qdev_new(TYPE_S32K3_SYSREGS);
    object_property_add_child(owner, "mscm", OBJECT(dev));
    qdev_prop_set_uint32(dev, "module", S32K3_SYSREGS_MSCM);
    qdev_prop_set_uint32(dev, "irsprc-reset", cl->irq_all_cores ? 0xf : 0x1);
    qdev_prop_set_bit(dev, "lockstep", cl->lockstep);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    /* Must overlay the broad eDMA channel mapping at 0x40210000. */
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, S32K3_MSCM_BASE_ADDR, 2);
    cl->mscm = dev;
    for (unsigned c = 0; c < S32K3_CLUSTER_CORES; c++) {
        snprintf(pin, sizeof(pin), "core-irq-%u", c);
        for (int i = 0; i < S32K3_NUM_IRQ; i++) {
            qdev_connect_gpio_out_named(dev, pin, i,
                qdev_get_gpio_in(DEVICE(&cl->core[c]), i));
        }
    }
}

/* ---- core release ------------------------------------------------------ */

static void cluster_try_start(S32K3Cluster *cl, unsigned c)
{
    if (c == 0 || (cl->lockstep && c == 1)) {
        return;                 /* boot core / lockstep checker */
    }
    if (!cl->requested[c] || cl->wait[c] || cl->running[c]) {
        return;
    }
    cl->running[c] = true;
    arm_set_cpu_on_and_reset(c);
}

static void cluster_stop(S32K3Cluster *cl, unsigned c)
{
    cl->requested[c] = false;
    if (cl->running[c]) {
        cl->running[c] = false;
        arm_set_cpu_off(c);
    }
}

static void cluster_cce_handler(void *opaque, int n, int level)
{
    S32K3ClusterIrq *ctx = opaque;
    S32K3Cluster *cl = ctx->cl;
    int c = me_core_to_cm7(ctx->idx);

    if (c <= 0) {
        return;                 /* HSE (CORE2), CORE5 or the boot core */
    }
    if (cl->lockstep && c == 1) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "s32k3: CM7_1 is the lockstep checker and cannot be "
                      "started\n");
        return;
    }
    if (level) {
        uint32_t addr = s32k3_sysregs_me_core_addr(cl->me, ctx->idx);

        if (vtor_ok(cl, addr)) {
            set_boot_vtor(&cl->core[c], addr);
        }
        cl->requested[c] = true;
        cluster_try_start(cl, c);
    } else {
        cluster_stop(cl, c);
    }
}

static void cluster_wait_handler(void *opaque, int n, int level)
{
    S32K3ClusterIrq *ctx = opaque;
    S32K3Cluster *cl = ctx->cl;

    cl->wait[ctx->idx] = level;
    if (!level) {
        cluster_try_start(cl, ctx->idx);
    }
}

static void cluster_reset(void *opaque)
{
    S32K3Cluster *cl = opaque;

    /* CPU objects reset themselves (back to powered-off); drop our state. */
    for (unsigned c = 0; c < S32K3_CLUSTER_CORES; c++) {
        cl->requested[c] = cl->wait[c] = cl->running[c] = false;
    }
}

void s32k3_cluster_finish(S32K3Cluster *cl, const char *kernel_filename,
                          DeviceState *me, DeviceState *dcm)
{
    uint32_t *ivt;

    armv7m_load_kernel(cl->core[0].cpu, kernel_filename, cl->flash_base,
                       cl->flash_size);
    for (unsigned c = 1; c < S32K3_CLUSTER_CORES; c++) {
        /* NULL kernel: registers the CPU's reset handler. */
        armv7m_load_kernel(cl->core[c].cpu, NULL, cl->flash_base,
                           cl->flash_size);
    }

    /* IVT: boot address of each core and the CM7_n_ENABLE boot flags. */
    ivt = rom_ptr(cl->flash_base, S32K3_IVT_BYTES);
    if (ivt_valid(ivt)) {
        uint32_t cfg = ldl_le_p((uint8_t *)ivt + S32K3_IVT_BOOT_CFG_OFS);

        for (unsigned c = 0; c < S32K3_CLUSTER_CORES; c++) {
            uint32_t vtor = ldl_le_p((uint8_t *)ivt + S32K3_IVT_CORE_ADDR_OFS(c));

            if (vtor_ok(cl, vtor)) {
                set_boot_vtor(&cl->core[c], vtor);
            }
            if (c > 0 && (cfg & S32K3_IVT_CORE_ENABLE(c)) &&
                !(cl->lockstep && c == 1)) {
                CPU(cl->core[c].cpu)->start_powered_off = false;
            }
        }
    }

    cl->me = S32K3_SYSREGS(me);
    cl->dcm = dcm;
    for (unsigned n = 0; n < S32K3_ME_NUM_CORES; n++) {
        cl->cce_ctx[n] = (S32K3ClusterIrq){ cl, n };
        qdev_connect_gpio_out_named(me, "core-cce", n,
            qemu_allocate_irq(cluster_cce_handler, &cl->cce_ctx[n], 0));
    }
    for (unsigned c = 0; c < S32K3_CLUSTER_CORES; c++) {
        cl->wait_ctx[c] = (S32K3ClusterIrq){ cl, c };
        qdev_connect_gpio_out_named(dcm, "cpuwait", c,
            qemu_allocate_irq(cluster_wait_handler, &cl->wait_ctx[c], 0));
    }
    qemu_register_reset(cluster_reset, cl);
    s32k3_cluster_add_fault_property(cl, cl->owner);
}

/*
 * "lockstep-fault": a write-only QOM property of the machine that models the
 * CM7_0/CM7_1 comparator (RCCU1) detecting a mismatch.  Only the status is
 * modelled (DCMROD3[CM7_RCCU1_ALARM]); the reset/FCCU reaction is not.
 */
static void cluster_set_lockstep_fault(Object *obj, Visitor *v,
                                       const char *name, void *opaque,
                                       Error **errp)
{
    S32K3Cluster *cl = opaque;
    bool fault;

    if (!visit_type_bool(v, name, &fault, errp)) {
        return;
    }
    if (!cl->lockstep) {
        error_setg(errp, "lockstep-fault needs lockstep=on");
        return;
    }
    if (fault) {
        s32k3_sysregs_dcm_set_rccu_alarm(S32K3_SYSREGS(cl->dcm), 1);
    }
}

void s32k3_cluster_add_fault_property(S32K3Cluster *cl, Object *machine)
{
    object_property_add(machine, "lockstep-fault", "bool", NULL,
                        cluster_set_lockstep_fault, NULL, cl);
}
