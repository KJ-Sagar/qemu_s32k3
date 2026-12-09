/*
 * NXP S32K3xx FlexCAN (CAN FD) controller model.
 *
 * Register behaviour follows S32K3xx Reference Manual Rev. 11, chapter 73.
 * See hw/net/can/s32k3_flexcan.c for the implemented feature list and the
 * documented deviations.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_NET_S32K3X8_FLEXCAN_H
#define HW_NET_S32K3X8_FLEXCAN_H

#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "qemu/timer.h"
#include "net/can_emu.h"

#define TYPE_S32K3X8_FLEXCAN "s32k3x8-flexcan"
OBJECT_DECLARE_SIMPLE_TYPE(S32K3X8FlexCANState, S32K3X8_FLEXCAN)

#define S32K3X8_FLEXCAN_MMIO_SIZE   0x4000U
#define S32K3X8_FLEXCAN_MAX_MB      96
#define S32K3X8_FLEXCAN_LFIFO_DEPTH 6
#define S32K3X8_FLEXCAN_EFIFO_DEPTH 20

/*
 * Sysbus interrupt output indexes (match the interrupt map FlexCANn_x):
 *   0: message buffer line 0  (MB0-31, Legacy/Enhanced RX FIFO)  FlexCANn_1
 *   1: message buffer line 32 (MB32-63)                          FlexCANn_2
 *   2: message buffer line 64 (MB64-95, instances 0-2 only)      FlexCANn_3
 *   3: bus-off / error / warning group                           FlexCANn_0
 * The DMA request is the named GPIO output "dma-request".
 */
#define S32K3X8_FLEXCAN_IRQ_MB0     0
#define S32K3X8_FLEXCAN_IRQ_MB32    1
#define S32K3X8_FLEXCAN_IRQ_MB64    2
#define S32K3X8_FLEXCAN_IRQ_ERR     3
#define S32K3X8_FLEXCAN_NUM_IRQ     4

typedef struct S32K3FlexCANFrame {
    uint32_t id;            /* 11-bit or 29-bit identifier (not shifted) */
    uint8_t dlc;
    uint8_t len;            /* data bytes */
    bool ide, rtr, edl, brs, esi;
    uint8_t data[64];
} S32K3FlexCANFrame;

typedef struct S32K3FlexCANRxEntry {
    S32K3FlexCANFrame f;
    uint16_t idhit;
    uint16_t ts;
    uint32_t hr;
} S32K3FlexCANRxEntry;

struct S32K3X8FlexCANState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq[S32K3X8_FLEXCAN_NUM_IRQ];
    qemu_irq dma_irq;

    CanBusClientState bus_client;
    CanBusState *canbus;

    /* properties */
    uint32_t instance_id;
    uint32_t pe_clock_hz;
    uint32_t ack_check;          /* emulate ACK errors when nobody answers */
    uint32_t inject_tx_error;    /* test hook: 1 BIT1 2 BIT0 3 ACK 4 CRC 5 FRM 6 STUFF, |0x80 = data phase */
    uint32_t inject_rx_error;    /* test hook, same encoding */

    /* derived configuration */
    uint32_t num_mb;
    bool has_erf;

    /* run-time state */
    QEMUTimer *tx_timer;
    QEMUTimer *boff_timer;
    int tx_mb;                   /* MB on the wire, -1 if none */
    uint16_t tx_ts;
    bool tx_is_answer;
    S32K3FlexCANFrame tx_frame;
    uint32_t tx_pending[3];
    int64_t timer_base_ns;
    bool timer_running;
    uint32_t timer_frozen;
    bool smb_valid;              /* frame held while its MB is locked */
    int smb_idx;
    S32K3FlexCANFrame smb_frame;
    uint16_t smb_ts;
    bool boff_done;              /* 128x11 recessive bits counted */
    uint32_t txerr, rxerr, txerr_fast, rxerr_fast;
    bool bus_off, boff_wait;
    bool tx_busy_state;
    bool serviced[S32K3X8_FLEXCAN_MAX_MB];
    int locked_mb;
    uint32_t esr1_latched;       /* error flags (clear on read) + int flags */
    uint32_t erfsr_flags;        /* UFW/OVF/WMI/DA latched flags */
    S32K3FlexCANRxEntry lfifo[S32K3X8_FLEXCAN_LFIFO_DEPTH];
    int lfifo_head, lfifo_count;
    S32K3FlexCANRxEntry efifo[S32K3X8_FLEXCAN_EFIFO_DEPTH];
    int efifo_head, efifo_count;

    uint32_t regs[S32K3X8_FLEXCAN_MMIO_SIZE / sizeof(uint32_t)];
};

#endif /* HW_NET_S32K3X8_FLEXCAN_H */
