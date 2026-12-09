/*
 * NXP S32K3xx FlexCAN (CAN FD) controller model.
 *
 * Reference: S32K3xx Reference Manual Rev. 11, chapter 73 (FlexCAN).
 *
 * Implemented (functional model, no silicon cross-check):
 *  - Message buffers in RAM with the CAN FD partitioning (FDCTRL[MBDSRn]:
 *    8/16/32/64-byte payloads), RX/TX codes, IDE/RTR/EDL/BRS/ESI, RXIMR /
 *    global masks, IRMQ, EACEN, RANSWER/TANSWER remote answers, locking.
 *  - TX arbitration (lowest ID or LPRIOEN priority), abort, and TX
 *    completion paced by the programmed bit timing (CTRL1, CBT, ENCBT/EDCBT
 *    when CTRL2[BTE]=1, FDCBT) - the model computes the frame duration from
 *    the nominal / data-phase bit time (no bit stuffing).
 *  - Free-running 16-bit TIMER and per-MB HR timestamps counted in bit times.
 *  - Legacy RX FIFO (6 deep, ID filter formats A/B/C, RXFGMASK/RXIMR, DMA
 *    request line, warning/overflow flags) and Enhanced RX FIFO (20 deep,
 *    ERFFELn filter elements, watermark, DMA, ERFSR flags; CAN_0..2 only).
 *  - Loopback (CTRL1[LPB]), listen-only (LOM), self-reception (SRXDIS).
 *  - Error counters (ECR), fault confinement (active/passive/bus-off),
 *    bus-off recovery timer, BOFFREC, warning flags, error flags in ESR1,
 *    "fast" (data-phase) error counters; error injection hooks via the
 *    QOM properties "inject-tx-error" / "inject-rx-error" (test aid).
 *  - Four interrupt outputs (MB0-31, MB32-63, MB64-95, error group) and
 *    a "dma-request" GPIO output.
 *
 * Not modelled: bit-accurate stuffing/CRC (CRCR/FDCRC read 0), transceiver
 * delay compensation, ECC (MECR/ERR* are plain storage), power modes other
 * than disable/freeze, pretended networking, CAN XL (absent from the RM).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qom/object.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/net/s32k3_flexcan.h"

#define B(n) (1U << (n))

/* Register offsets */
#define FC_MCR        0x000
#define FC_CTRL1      0x004
#define FC_TIMER      0x008
#define FC_RXMGMASK   0x010
#define FC_RX14MASK   0x014
#define FC_RX15MASK   0x018
#define FC_ECR        0x01c
#define FC_ESR1       0x020
#define FC_IMASK2     0x024
#define FC_IMASK1     0x028
#define FC_IFLAG2     0x02c
#define FC_IFLAG1     0x030
#define FC_CTRL2      0x034
#define FC_ESR2       0x038
#define FC_CRCR       0x044
#define FC_RXFGMASK   0x048
#define FC_RXFIR      0x04c
#define FC_CBT        0x050
#define FC_IMASK3     0x06c
#define FC_IFLAG3     0x074
#define FC_MB_BASE    0x080
#define FC_RXIMR      0x880
#define FC_MECR       0xae0
#define FC_EPRS       0xbf0
#define FC_ENCBT      0xbf4
#define FC_EDCBT      0xbf8
#define FC_ETDC       0xbfc
#define FC_FDCTRL     0xc00
#define FC_FDCBT      0xc04
#define FC_FDCRC      0xc08
#define FC_ERFCR      0xc0c
#define FC_ERFIER     0xc10
#define FC_ERFSR      0xc14
#define FC_HRTS       0xc30
#define FC_ERF_OUT    0x2000
#define FC_ERFFEL     0x3000

/* MCR */
#define MCR_MDIS      B(31)
#define MCR_FRZ       B(30)
#define MCR_RFEN      B(29)
#define MCR_HALT      B(28)
#define MCR_NOTRDY    B(27)
#define MCR_SOFTRST   B(25)
#define MCR_FRZACK    B(24)
#define MCR_WRNEN     B(21)
#define MCR_LPMACK    B(20)
#define MCR_SRXDIS    B(17)
#define MCR_IRMQ      B(16)
#define MCR_DMA       B(15)
#define MCR_LPRIOEN   B(13)
#define MCR_AEN       B(12)
#define MCR_FDEN      B(11)
#define MCR_IDAM(m)   (((m) >> 8) & 3)
#define MCR_MAXMB(m)  ((m) & 0x7f)
#define MCR_RO_MASK   (MCR_NOTRDY | MCR_FRZACK | MCR_LPMACK)
/* fields that can only be changed while the module is not running */
#define MCR_CFG_MASK  (MCR_RFEN | MCR_WRNEN | MCR_SRXDIS | MCR_IRMQ | \
                       MCR_LPRIOEN | MCR_AEN | MCR_FDEN | MCR_DMA | 0x37f)

/* CTRL1 */
#define CTRL1_BOFFMSK B(15)
#define CTRL1_ERRMSK  B(14)
#define CTRL1_LPB     B(12)
#define CTRL1_TWRNMSK B(11)
#define CTRL1_RWRNMSK B(10)
#define CTRL1_BOFFREC B(6)
#define CTRL1_LOM     B(3)
#define CTRL1_RUN_MASK (CTRL1_BOFFMSK | CTRL1_ERRMSK | CTRL1_TWRNMSK | \
                        CTRL1_RWRNMSK | CTRL1_BOFFREC)

/* CTRL2 */
#define CTRL2_ERRMSK_FAST  B(31)
#define CTRL2_BOFFDONEMSK  B(30)
#define CTRL2_ECRWRE       B(29)
#define CTRL2_MRP          B(18)
#define CTRL2_RRS          B(17)
#define CTRL2_EACEN        B(16)
#define CTRL2_BTE          B(13)
#define CTRL2_RFFN(c)      (((c) >> 24) & 0xf)
#define CTRL2_WR_MASK      0xffffffc0U

/* CBT, FDCTRL */
#define CBT_BTF       B(31)
#define FDCTRL_FDRATE B(31)

/* ESR1 */
#define ESR1_BIT1ERR_FAST B(31)
#define ESR1_BIT0ERR_FAST B(30)
#define ESR1_CRCERR_FAST  B(28)
#define ESR1_FRMERR_FAST  B(27)
#define ESR1_STFERR_FAST  B(26)
#define ESR1_ERROVR       B(21)
#define ESR1_ERRINT_FAST  B(20)
#define ESR1_BOFFDONEINT  B(19)
#define ESR1_SYNCH        B(18)
#define ESR1_TWRNINT      B(17)
#define ESR1_RWRNINT      B(16)
#define ESR1_BIT1ERR      B(15)
#define ESR1_BIT0ERR      B(14)
#define ESR1_ACKERR       B(13)
#define ESR1_CRCERR       B(12)
#define ESR1_FRMERR       B(11)
#define ESR1_STFERR       B(10)
#define ESR1_TXWRN        B(9)
#define ESR1_RXWRN        B(8)
#define ESR1_IDLE         B(7)
#define ESR1_TX           B(6)
#define ESR1_BOFFINT      B(2)
#define ESR1_ERRINT       B(1)
#define ESR1_W1C          (ESR1_ERROVR | ESR1_ERRINT_FAST | ESR1_BOFFDONEINT | \
                           ESR1_TWRNINT | ESR1_RWRNINT | ESR1_BOFFINT | \
                           ESR1_ERRINT)
#define ESR1_ERR_FLAGS    (ESR1_BIT1ERR_FAST | ESR1_BIT0ERR_FAST | \
                           ESR1_CRCERR_FAST | ESR1_FRMERR_FAST | \
                           ESR1_STFERR_FAST | ESR1_BIT1ERR | ESR1_BIT0ERR | \
                           ESR1_ACKERR | ESR1_CRCERR | ESR1_FRMERR | \
                           ESR1_STFERR)

/* message buffer codes */
#define RX_INACTIVE 0x0
#define RX_FULL     0x2
#define RX_EMPTY    0x4
#define RX_OVERRUN  0x6
#define TX_INACTIVE 0x8
#define TX_ABORT    0x9
#define RX_RANSWER  0xa
#define TX_DATA     0xc
#define TX_TANSWER  0xe

/* ERFSR */
#define ERFSR_UFW   B(31)
#define ERFSR_OVF   B(30)
#define ERFSR_WMI   B(29)
#define ERFSR_DA    B(28)
#define ERFSR_CLR   B(27)
#define ERFSR_W1C   (ERFSR_UFW | ERFSR_OVF | ERFSR_WMI | ERFSR_DA)

/* error injection codes (bits 6:0 type, bit 7 = data phase) */
enum { ERR_NONE, ERR_BIT1, ERR_BIT0, ERR_ACK, ERR_CRC, ERR_FRM, ERR_STUFF };

static inline uint32_t *fc_reg(S32K3X8FlexCANState *s, hwaddr off)
{
    return &s->regs[off >> 2];
}

static inline uint32_t fc_get(S32K3X8FlexCANState *s, hwaddr off)
{
    return s->regs[off >> 2];
}

/* ------------------------------------------------------------------ */
/* Message buffer geometry (RM 73.6.4, Table 533)                      */
/* ------------------------------------------------------------------ */

static const uint8_t fc_mb_size[4] = { 16, 24, 40, 72 };
static const uint8_t fc_mb_per_block[4] = { 32, 21, 12, 7 };

typedef struct FcMbLoc {
    uint32_t off;
    uint32_t size;
    uint32_t payload;
} FcMbLoc;

static unsigned fc_mbdsr(S32K3X8FlexCANState *s, unsigned block)
{
    if (!(fc_get(s, FC_MCR) & MCR_FDEN)) {
        return 0;
    }
    return (fc_get(s, FC_FDCTRL) >> (16 + 3 * block)) & 3;
}

static unsigned fc_total_mb(S32K3X8FlexCANState *s)
{
    unsigned total = 0;

    for (unsigned b = 0; b < s->num_mb / 32; b++) {
        total += fc_mb_per_block[fc_mbdsr(s, b)];
    }
    return total;
}

static bool fc_mb_loc(S32K3X8FlexCANState *s, unsigned idx, FcMbLoc *m)
{
    unsigned first = 0;

    for (unsigned b = 0; b < s->num_mb / 32; b++) {
        unsigned sel = fc_mbdsr(s, b);

        if (idx < first + fc_mb_per_block[sel]) {
            m->size = fc_mb_size[sel];
            m->payload = 8U << sel;
            m->off = FC_MB_BASE + b * 0x200 + (idx - first) * m->size;
            return true;
        }
        first += fc_mb_per_block[sel];
    }
    return false;
}

/* Map a register-space offset inside the MB RAM to (mb index, word). */
static bool fc_off_to_mb(S32K3X8FlexCANState *s, hwaddr off,
                         unsigned *idx, unsigned *word)
{
    unsigned first = 0;

    if (off < FC_MB_BASE || off >= FC_MB_BASE + (s->num_mb / 32) * 0x200) {
        return false;
    }
    for (unsigned b = 0; b < s->num_mb / 32; b++) {
        unsigned sel = fc_mbdsr(s, b);
        hwaddr start = FC_MB_BASE + b * 0x200;

        if (off < start + 0x200) {
            unsigned in = off - start;
            unsigned n = in / fc_mb_size[sel];

            if (n >= fc_mb_per_block[sel]) {
                return false;
            }
            *idx = first + n;
            *word = (in % fc_mb_size[sel]) / 4;
            return true;
        }
        first += fc_mb_per_block[sel];
    }
    return false;
}

/* MBs 0..5 and the filter table are not message buffers with RFEN. */
static unsigned fc_fifo_reserved_mbs(S32K3X8FlexCANState *s)
{
    uint32_t mcr = fc_get(s, FC_MCR);

    if (mcr & MCR_RFEN) {
        unsigned nfilt = (CTRL2_RFFN(fc_get(s, FC_CTRL2)) + 1) * 8;

        return 6 + nfilt / 4;
    }
    return 0;
}

static unsigned fc_eff_mb(S32K3X8FlexCANState *s)
{
    unsigned n = MCR_MAXMB(fc_get(s, FC_MCR)) + 1;
    unsigned total = fc_total_mb(s);

    return n < total ? n : total;
}

/* ------------------------------------------------------------------ */
/* MB <-> frame conversion                                             */
/* ------------------------------------------------------------------ */

static unsigned fc_dlc_len(unsigned dlc, bool edl)
{
    return edl ? can_dlc2len(dlc) : (dlc > 8 ? 8 : dlc);
}

static void fc_put_data(uint32_t *w, const uint8_t *d, unsigned len,
                        unsigned payload)
{
    for (unsigned i = 0; i < len && i < payload; i++) {
        unsigned sh = 24 - 8 * (i & 3);

        w[i >> 2] = (w[i >> 2] & ~(0xffU << sh)) | ((uint32_t)d[i] << sh);
    }
}

static void fc_get_data(const uint32_t *w, uint8_t *d, unsigned len)
{
    for (unsigned i = 0; i < len; i++) {
        d[i] = w[i >> 2] >> (24 - 8 * (i & 3));
    }
}

static uint32_t fc_cs_word(const S32K3FlexCANFrame *f, unsigned code,
                           uint16_t ts)
{
    return (f->edl ? B(31) : 0) | (f->brs ? B(30) : 0) |
           (f->esi ? B(29) : 0) | (code << 24) | (f->ide ? B(22) : 0) |
           (f->ide ? B(21) : 0) | (f->rtr ? B(20) : 0) |
           ((uint32_t)f->dlc << 16) | ts;
}

static uint32_t fc_id_word(const S32K3FlexCANFrame *f)
{
    return f->ide ? (f->id & 0x1fffffffU) : ((f->id & 0x7ffU) << 18);
}

static void fc_frame_from_mb(S32K3X8FlexCANState *s, unsigned idx,
                             S32K3FlexCANFrame *f)
{
    FcMbLoc m;
    uint32_t *w;
    uint32_t cs, id;

    memset(f, 0, sizeof(*f));
    fc_mb_loc(s, idx, &m);
    w = &s->regs[m.off >> 2];
    cs = w[0];
    id = w[1];
    f->edl = (cs >> 31) & 1;
    f->brs = (cs >> 30) & 1;
    f->esi = (cs >> 29) & 1;
    f->ide = (cs >> 21) & 1;
    f->rtr = (cs >> 20) & 1;
    f->dlc = (cs >> 16) & 0xf;
    f->id = f->ide ? (id & 0x1fffffffU) : ((id >> 18) & 0x7ffU);
    f->len = f->rtr ? 0 : fc_dlc_len(f->dlc, f->edl);
    if (f->len > m.payload) {
        f->len = m.payload;
    }
    fc_get_data(&w[2], f->data, f->len);
}

/* ------------------------------------------------------------------ */
/* Bit timing, timer                                                   */
/* ------------------------------------------------------------------ */

static const hwaddr fc_iflag_off[3] = { FC_IFLAG1, FC_IFLAG2, FC_IFLAG3 };
static const hwaddr fc_imask_off[3] = { FC_IMASK1, FC_IMASK2, FC_IMASK3 };

static bool fc_running(S32K3X8FlexCANState *s)
{
    uint32_t mcr = fc_get(s, FC_MCR);

    return !(mcr & (MCR_MDIS | MCR_HALT | MCR_SOFTRST));
}

static bool fc_frozen(S32K3X8FlexCANState *s)
{
    return fc_get(s, FC_MCR) & MCR_FRZACK;
}

/* Time-quantum duration in ns and TQ per bit for the nominal phase. */
static void fc_nominal_timing(S32K3X8FlexCANState *s, uint64_t *tq_ns,
                              unsigned *tq_per_bit)
{
    uint32_t c1 = fc_get(s, FC_CTRL1);
    uint32_t cbt = fc_get(s, FC_CBT);
    unsigned presdiv, tq;

    if (fc_get(s, FC_CTRL2) & CTRL2_BTE) {
        uint32_t eprs = fc_get(s, FC_EPRS), enc = fc_get(s, FC_ENCBT);

        presdiv = (eprs & 0x3ff) + 1;
        tq = 1 + ((enc & 0xff) + 1) + (((enc >> 12) & 0x7f) + 1);
    } else if (cbt & CBT_BTF) {
        presdiv = ((cbt >> 21) & 0x3ff) + 1;
        tq = 1 + (((cbt >> 10) & 0x3f) + 1) + (((cbt >> 5) & 0x1f) + 1) +
             ((cbt & 0x1f) + 1);
    } else {
        presdiv = (c1 >> 24) + 1;
        tq = 1 + ((c1 & 7) + 1) + (((c1 >> 19) & 7) + 1) +
             (((c1 >> 16) & 7) + 1);
    }
    *tq_ns = (uint64_t)presdiv * 1000000000ULL / s->pe_clock_hz;
    if (!*tq_ns) {
        *tq_ns = 1;
    }
    *tq_per_bit = tq;
}

static uint64_t fc_nominal_bit_ns(S32K3X8FlexCANState *s)
{
    uint64_t tq_ns;
    unsigned n;

    fc_nominal_timing(s, &tq_ns, &n);
    return tq_ns * n;
}

static uint64_t fc_data_bit_ns(S32K3X8FlexCANState *s)
{
    uint32_t fdc = fc_get(s, FC_FDCTRL);
    unsigned presdiv, tq;

    if (!(fdc & FDCTRL_FDRATE)) {
        return fc_nominal_bit_ns(s);
    }
    if (fc_get(s, FC_CTRL2) & CTRL2_BTE) {
        uint32_t eprs = fc_get(s, FC_EPRS), edc = fc_get(s, FC_EDCBT);

        presdiv = ((eprs >> 16) & 0x3ff) + 1;
        tq = 1 + ((edc & 0x1f) + 1) + (((edc >> 12) & 0xf) + 1);
    } else {
        uint32_t fcb = fc_get(s, FC_FDCBT);

        presdiv = ((fcb >> 20) & 0x3ff) + 1;
        tq = 1 + ((fcb >> 10) & 0x1f) + (((fcb >> 5) & 7) + 1) +
             ((fcb & 7) + 1);
    }
    return (uint64_t)presdiv * 1000000000ULL / s->pe_clock_hz * tq;
}

/* Rough frame time without stuffing (see file header). */
static void fc_frame_bits(const S32K3FlexCANFrame *f, unsigned *nom,
                          unsigned *data)
{
    unsigned head = f->edl ? (f->ide ? 35 : 16) : (f->ide ? 35 : 15);

    *nom = head + 12; /* ACK(2) + EOF(7) + IFS(3) */
    *data = 0;
    if (!f->edl) {
        *nom += 4 + 8 * f->len + 15 + 1;
    } else {
        unsigned fdbits = 1 + 4 + 8 * f->len + (f->len > 16 ? 21 : 17) + 4;

        *nom += 2; /* BRS, CRC delimiter */
        if (f->brs) {
            *data = fdbits;
        } else {
            *nom += fdbits;
        }
    }
}

static uint32_t fc_timer_value(S32K3X8FlexCANState *s)
{
    if (!s->timer_running) {
        return s->timer_frozen;
    }
    return (s->timer_frozen +
            (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->timer_base_ns) /
            fc_nominal_bit_ns(s)) & 0xffff;
}

/* Capture the current value so a timing change does not make it jump. */
static void fc_timer_sync(S32K3X8FlexCANState *s)
{
    s->timer_frozen = fc_timer_value(s);
    s->timer_base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void fc_timer_update_run(S32K3X8FlexCANState *s)
{
    bool run = fc_running(s);

    if (run != s->timer_running) {
        fc_timer_sync(s);
        s->timer_running = run;
    }
}

static uint16_t fc_now_ts(S32K3X8FlexCANState *s)
{
    return fc_timer_value(s) & 0xffff;
}

static uint32_t fc_now_hr(S32K3X8FlexCANState *s)
{
    return (uint32_t)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) /
                      (1000000000ULL / s->pe_clock_hz));
}

/* ------------------------------------------------------------------ */
/* Interrupts and DMA                                                  */
/* ------------------------------------------------------------------ */

static void fc_update_irq(S32K3X8FlexCANState *s)
{
    uint32_t c1 = fc_get(s, FC_CTRL1), c2 = fc_get(s, FC_CTRL2);
    uint32_t mcr = fc_get(s, FC_MCR);
    uint32_t esr1 = fc_get(s, FC_ESR1);
    uint32_t erf = fc_get(s, FC_ERFSR) & fc_get(s, FC_ERFIER);
    bool lvl[S32K3X8_FLEXCAN_NUM_IRQ] = { false, false, false, false };
    bool dma = false;

    for (unsigned l = 0; l < 3; l++) {
        uint32_t fl = fc_get(s, fc_iflag_off[l]);

        if (l == 0 && (mcr & MCR_RFEN) && (mcr & MCR_DMA)) {
            /* IFLAG1[BUF5I] drives DMA; BUF6I/BUF7I and the low MBs unused */
            dma |= (fl & B(5)) != 0;
            fl &= ~0xffU;
        }
        lvl[l] = (fl & fc_get(s, fc_imask_off[l])) != 0;
    }
    if (fc_get(s, FC_ERFCR) & B(31)) {
        if (mcr & MCR_DMA) {
            dma |= (fc_get(s, FC_ERFSR) & ERFSR_DA) != 0;
        } else if (erf) {
            lvl[0] = true;
        }
    }
    lvl[3] = ((esr1 & ESR1_BOFFINT) && (c1 & CTRL1_BOFFMSK)) ||
             ((esr1 & ESR1_ERRINT) && (c1 & CTRL1_ERRMSK)) ||
             ((esr1 & ESR1_ERRINT_FAST) && (c2 & CTRL2_ERRMSK_FAST)) ||
             ((esr1 & ESR1_TWRNINT) && (c1 & CTRL1_TWRNMSK)) ||
             ((esr1 & ESR1_RWRNINT) && (c1 & CTRL1_RWRNMSK)) ||
             ((esr1 & ESR1_BOFFDONEINT) && (c2 & CTRL2_BOFFDONEMSK));
    for (unsigned i = 0; i < S32K3X8_FLEXCAN_NUM_IRQ; i++) {
        qemu_set_irq(s->irq[i], lvl[i]);
    }
    qemu_set_irq(s->dma_irq, dma);
}

static void fc_set_iflag(S32K3X8FlexCANState *s, unsigned mb)
{
    if (mb < s->num_mb) {
        *fc_reg(s, fc_iflag_off[mb / 32]) |= B(mb % 32);
    }
}

/* ------------------------------------------------------------------ */
/* Error counters / fault confinement                                  */
/* ------------------------------------------------------------------ */

static unsigned fc_fltconf(S32K3X8FlexCANState *s)
{
    if (s->bus_off) {
        return 2;
    }
    if (s->txerr >= 128 || s->rxerr >= 128 ||
        (fc_get(s, FC_CTRL1) & CTRL1_LOM)) {
        return 1;
    }
    return 0;
}

static void fc_sync_status(S32K3X8FlexCANState *s)
{
    uint32_t esr1 = fc_get(s, FC_ESR1);
    uint32_t mcr = fc_get(s, FC_MCR);
    bool wrn = (mcr & MCR_WRNEN) != 0;

    esr1 &= ~(0x30U | ESR1_TXWRN | ESR1_RXWRN | ESR1_IDLE | ESR1_TX | B(3) |
              ESR1_SYNCH);
    esr1 |= fc_fltconf(s) << 4;
    if (wrn && s->txerr >= 96) {
        esr1 |= ESR1_TXWRN;
    }
    if (wrn && s->rxerr >= 96) {
        esr1 |= ESR1_RXWRN;
    }
    if (s->tx_mb < 0) {
        esr1 |= ESR1_IDLE;
    } else {
        esr1 |= ESR1_TX;
    }
    if (fc_running(s) && !s->bus_off) {
        esr1 |= ESR1_SYNCH;
    }
    *fc_reg(s, FC_ESR1) = esr1;

    *fc_reg(s, FC_ECR) = (s->txerr & 0xff) | ((s->rxerr & 0xff) << 8) |
                         ((s->txerr_fast & 0xff) << 16) |
                         ((s->rxerr_fast & 0xff) << 24);
    fc_update_irq(s);
}

static void fc_boff_timer_start(S32K3X8FlexCANState *s)
{
    /* 128 occurrences of 11 recessive bits */
    timer_mod(s->boff_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              128ULL * 11 * fc_nominal_bit_ns(s));
}

static void fc_enter_bus_off(S32K3X8FlexCANState *s)
{
    s->bus_off = true;
    s->boff_done = false;
    s->txerr = 0;
    *fc_reg(s, FC_ESR1) |= ESR1_BOFFINT;
    fc_boff_timer_start(s);
}

static void fc_leave_bus_off(S32K3X8FlexCANState *s)
{
    s->bus_off = false;
    s->boff_done = false;
    s->txerr = s->rxerr = s->txerr_fast = s->rxerr_fast = 0;
    fc_sync_status(s);
}

static void fc_tx_kick(S32K3X8FlexCANState *s);

static void fc_boff_timer_cb(void *opaque)
{
    S32K3X8FlexCANState *s = opaque;

    if (!s->bus_off) {
        return;
    }
    s->boff_done = true;
    *fc_reg(s, FC_ESR1) |= ESR1_BOFFDONEINT;
    if (!(fc_get(s, FC_CTRL1) & CTRL1_BOFFREC)) {
        fc_leave_bus_off(s);
        fc_tx_kick(s);
    }
    fc_sync_status(s);
}

static void fc_note_warn(S32K3X8FlexCANState *s, uint32_t old_tx,
                         uint32_t old_rx)
{
    if (fc_get(s, FC_MCR) & MCR_WRNEN) {
        if (old_tx < 96 && s->txerr >= 96) {
            *fc_reg(s, FC_ESR1) |= ESR1_TWRNINT;
        }
        if (old_rx < 96 && s->rxerr >= 96) {
            *fc_reg(s, FC_ESR1) |= ESR1_RWRNINT;
        }
    }
}

static void fc_flag_error(S32K3X8FlexCANState *s, uint32_t flag, bool fast)
{
    uint32_t esr1 = fc_get(s, FC_ESR1);

    if (esr1 & (ESR1_ERRINT | ESR1_ERRINT_FAST)) {
        esr1 |= ESR1_ERROVR;
    }
    esr1 |= flag | (fast ? ESR1_ERRINT_FAST : ESR1_ERRINT);
    *fc_reg(s, FC_ESR1) = esr1;
}

static uint32_t fc_err_flag(unsigned type, bool fast)
{
    switch (type) {
    case ERR_BIT1:
        return fast ? ESR1_BIT1ERR_FAST : ESR1_BIT1ERR;
    case ERR_BIT0:
        return fast ? ESR1_BIT0ERR_FAST : ESR1_BIT0ERR;
    case ERR_ACK:
        return ESR1_ACKERR;
    case ERR_CRC:
        return fast ? ESR1_CRCERR_FAST : ESR1_CRCERR;
    case ERR_FRM:
        return fast ? ESR1_FRMERR_FAST : ESR1_FRMERR;
    case ERR_STUFF:
        return fast ? ESR1_STFERR_FAST : ESR1_STFERR;
    default:
        return 0;
    }
}

static void fc_tx_error(S32K3X8FlexCANState *s, unsigned type, bool fast)
{
    uint32_t old_tx = s->txerr, old_rx = s->rxerr;

    fc_flag_error(s, fc_err_flag(type, fast), fast);
    /* Passive nodes do not count ACK errors (RM 73.6.2.8). */
    if (!(type == ERR_ACK && fc_fltconf(s) == 1)) {
        s->txerr += 8;
        if (fast) {
            s->txerr_fast += 8;
        }
    }
    if (s->txerr > 255) {
        fc_enter_bus_off(s);
    }
    fc_note_warn(s, old_tx, old_rx);
}

static void fc_rx_error(S32K3X8FlexCANState *s, unsigned type, bool fast)
{
    uint32_t old_tx = s->txerr, old_rx = s->rxerr;

    fc_flag_error(s, fc_err_flag(type, fast), fast);
    if (s->rxerr < 128) {
        s->rxerr++;
    }
    if (fast && s->rxerr_fast < 255) {
        s->rxerr_fast++;
    }
    fc_note_warn(s, old_tx, old_rx);
}

static void fc_tx_ok(S32K3X8FlexCANState *s, bool fast)
{
    if (s->txerr) {
        s->txerr--;
    }
    if (fast && s->txerr_fast) {
        s->txerr_fast--;
    }
}

static void fc_rx_ok(S32K3X8FlexCANState *s, bool fast)
{
    if (s->rxerr > 127) {
        s->rxerr = 120;
    } else if (s->rxerr) {
        s->rxerr--;
    }
    if (fast && s->rxerr_fast) {
        s->rxerr_fast--;
    }
}

/* ------------------------------------------------------------------ */
/* Frame <-> qemu_can_frame                                            */
/* ------------------------------------------------------------------ */

static void fc_to_qframe(const S32K3FlexCANFrame *f, qemu_can_frame *q)
{
    memset(q, 0, sizeof(*q));
    q->can_id = f->id & (f->ide ? QEMU_CAN_EFF_MASK : QEMU_CAN_SFF_MASK);
    if (f->ide) {
        q->can_id |= QEMU_CAN_EFF_FLAG;
    }
    if (f->rtr) {
        q->can_id |= QEMU_CAN_RTR_FLAG;
    }
    q->can_dlc = f->len;
    if (f->edl) {
        q->flags |= QEMU_CAN_FRMF_TYPE_FD;
        if (f->brs) {
            q->flags |= QEMU_CAN_FRMF_BRS;
        }
        if (f->esi) {
            q->flags |= QEMU_CAN_FRMF_ESI;
        }
    }
    memcpy(q->data, f->data, f->len);
}

static void fc_from_qframe(const qemu_can_frame *q, S32K3FlexCANFrame *f)
{
    memset(f, 0, sizeof(*f));
    f->ide = !!(q->can_id & QEMU_CAN_EFF_FLAG);
    f->rtr = !!(q->can_id & QEMU_CAN_RTR_FLAG);
    f->id = q->can_id & (f->ide ? QEMU_CAN_EFF_MASK : QEMU_CAN_SFF_MASK);
    f->edl = !!(q->flags & QEMU_CAN_FRMF_TYPE_FD);
    f->brs = f->edl && (q->flags & QEMU_CAN_FRMF_BRS);
    f->esi = f->edl && (q->flags & QEMU_CAN_FRMF_ESI);
    f->len = q->can_dlc > (f->edl ? 64 : 8) ? (f->edl ? 64 : 8) : q->can_dlc;
    f->dlc = f->edl ? can_len2dlc(f->len) : f->len;
    memcpy(f->data, q->data, f->len);
}

/* ------------------------------------------------------------------ */
/* Matching                                                            */
/* ------------------------------------------------------------------ */

static unsigned fc_mb_code(S32K3X8FlexCANState *s, unsigned idx)
{
    FcMbLoc m;

    fc_mb_loc(s, idx, &m);
    return (s->regs[m.off >> 2] >> 24) & 0xf;
}

static uint32_t fc_rx_mask(S32K3X8FlexCANState *s, unsigned idx)
{
    if (fc_get(s, FC_MCR) & MCR_IRMQ) {
        return fc_get(s, FC_RXIMR + 4 * idx);
    }
    if (idx == 14) {
        return fc_get(s, FC_RX14MASK);
    }
    if (idx == 15) {
        return fc_get(s, FC_RX15MASK);
    }
    return fc_get(s, FC_RXMGMASK);
}

static bool fc_mb_matches(S32K3X8FlexCANState *s, unsigned idx,
                          const S32K3FlexCANFrame *f)
{
    FcMbLoc m;
    uint32_t *w, mask, mbid, fid, idmask;
    bool mb_ide, mb_rtr;

    fc_mb_loc(s, idx, &m);
    w = &s->regs[m.off >> 2];
    mask = fc_rx_mask(s, idx);
    mb_ide = (w[0] >> 21) & 1;
    mb_rtr = (w[0] >> 20) & 1;
    mbid = w[1];
    fid = fc_id_word(f);

    if (fc_get(s, FC_CTRL2) & CTRL2_EACEN) {
        if ((mask & B(30)) && mb_ide != f->ide) {
            return false;
        }
        if ((mask & B(31)) && mb_rtr != f->rtr) {
            return false;
        }
    } else if (mb_ide != f->ide) {
        return false;
    }
    idmask = f->ide ? 0x1fffffffU : 0x1ffc0000U;
    return ((mbid ^ fid) & mask & idmask) == 0;
}

/* Legacy RX FIFO filter table (RM 73.6.6, Table 540); returns IDHIT or -1 */
static int fc_lfifo_match(S32K3X8FlexCANState *s, const S32K3FlexCANFrame *f)
{
    unsigned nwords = (CTRL2_RFFN(fc_get(s, FC_CTRL2)) + 1) * 8;
    unsigned fmt = MCR_IDAM(fc_get(s, FC_MCR));
    bool irmq = fc_get(s, FC_MCR) & MCR_IRMQ;

    for (unsigned i = 0; i < nwords; i++) {
        uint32_t t = fc_get(s, FC_MB_BASE + 0x60 + 4 * i);
        uint32_t m = irmq ? fc_get(s, FC_RXIMR + 4 * i)
                          : fc_get(s, FC_RXFGMASK);

        if (fmt == 0) {
            uint32_t w = ((uint32_t)f->rtr << 31) | ((uint32_t)f->ide << 30) |
                         (f->ide ? f->id << 1 : f->id << 19);
            uint32_t cm = 0xc0000000U | (f->ide ? 0x3ffffffeU : 0x3ff80000U);

            if (((t ^ w) & m & cm) == 0) {
                return i;
            }
        } else if (fmt == 1) {
            for (unsigned k = 0; k < 2; k++) {
                unsigned sh = 16 - 16 * k;
                uint32_t th = (t >> sh) & 0xffff, mh = (m >> sh) & 0xffff;
                uint32_t wh = ((uint32_t)f->rtr << 15) |
                              ((uint32_t)f->ide << 14) |
                              (f->ide ? (f->id >> 15) & 0x3fff
                                      : (f->id & 0x7ff) << 3);
                uint32_t cm = 0xc000U | (f->ide ? 0x3fffU : 0x3ff8U);

                if (((th ^ wh) & mh & cm) == 0) {
                    return 2 * i + k;
                }
            }
        } else if (fmt == 2) {
            for (unsigned k = 0; k < 4; k++) {
                unsigned sh = 24 - 8 * k;
                uint32_t tb = (t >> sh) & 0xff, mb = (m >> sh) & 0xff;
                uint32_t fb = f->ide ? (f->id >> 21) & 0xff
                                     : (f->id >> 3) & 0xff;

                if (((tb ^ fb) & mb) == 0) {
                    return 4 * i + k;
                }
            }
        }
    }
    return -1;
}

/* Extended-ID filter element = two words (RM Tables 502-504). */
static bool fc_ef_ext_match(uint32_t a, uint32_t b, const S32K3FlexCANFrame *f)
{
    uint32_t ida = a & 0x1fffffff, idb = b & 0x1fffffff;
    bool ra = (a >> 29) & 1, rb = (b >> 29) & 1;

    if (!f->ide) {
        return false;
    }
    switch (a >> 30) {
    case 0: /* filter (word0) + mask (word1) */
        return ((f->id ^ ida) & idb) == 0 && (!rb || f->rtr == ra);
    case 1: /* range: word0 = filter2 (high), word1 = filter1 (low) */
        return f->id >= idb && f->id <= ida && (!rb || f->rtr == ra);
    case 2: /* two filters: word0 = filter2, word1 = filter1 */
        return (f->id == idb && f->rtr == rb) || (f->id == ida && f->rtr == ra);
    default:
        return false;
    }
}

/* Enhanced RX FIFO filter elements (RM 73.3.8.1); returns IDHIT or -1 */
static int fc_efifo_match(S32K3X8FlexCANState *s, const S32K3FlexCANFrame *f)
{
    uint32_t erfcr = fc_get(s, FC_ERFCR);
    unsigned nfe = ((erfcr >> 8) & 0x3f) + 1;
    unsigned nexif = (erfcr >> 16) & 0x7f;
    unsigned nstd = nfe > nexif ? 2 * (nfe - nexif) : 0;
    unsigned next = nexif < nfe ? nexif : nfe;

    for (unsigned i = 0; i < next; i++) {
        if (fc_ef_ext_match(fc_get(s, FC_ERFFEL + 8 * i),
                            fc_get(s, FC_ERFFEL + 8 * i + 4), f)) {
            return i;
        }
    }
    for (unsigned j = 0; j < nstd; j++) {
        uint32_t a = fc_get(s, FC_ERFFEL + 4 * (2 * next + j));
        uint32_t sch = a >> 30;
        uint32_t id1 = a & 0x7ff, id2 = (a >> 16) & 0x7ff;
        bool rtr_f = (a >> 27) & 1, rtr_m = (a >> 11) & 1;
        bool ok = false;

        if (f->ide) {
            continue;
        }
        switch (sch) {
        case 0: /* filter + mask */
            ok = ((f->id ^ id2) & id1) == 0 && (!rtr_m || f->rtr == rtr_f);
            break;
        case 1: /* range, ID1 low, ID2 high */
            ok = f->id >= id1 && f->id <= id2 && (!rtr_m || f->rtr == rtr_f);
            break;
        case 2: /* two filters */
            ok = (f->id == id1 && f->rtr == rtr_m) ||
                 (f->id == id2 && f->rtr == rtr_f);
            break;
        default:
            break;
        }
        if (ok) {
            return j;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* RX FIFOs                                                            */
/* ------------------------------------------------------------------ */

static void fc_lfifo_push(S32K3X8FlexCANState *s, const S32K3FlexCANFrame *f,
                          int idhit, uint16_t ts)
{
    S32K3FlexCANRxEntry *e;

    e = &s->lfifo[(s->lfifo_head + s->lfifo_count) %
                  S32K3X8_FLEXCAN_LFIFO_DEPTH];
    e->f = *f;
    e->idhit = idhit;
    e->ts = ts;
    s->lfifo_count++;
    if (s->lfifo_count == 1) {
        *fc_reg(s, FC_IFLAG1) |= B(5);
    }
    if (s->lfifo_count == 5) {
        *fc_reg(s, FC_IFLAG1) |= B(6);
    }
}

static void fc_lfifo_pop(S32K3X8FlexCANState *s)
{
    if (s->lfifo_count) {
        s->lfifo_head = (s->lfifo_head + 1) % S32K3X8_FLEXCAN_LFIFO_DEPTH;
        s->lfifo_count--;
    }
    if (s->lfifo_count) {
        *fc_reg(s, FC_IFLAG1) |= B(5);
    } else {
        *fc_reg(s, FC_IFLAG1) &= ~B(5);
    }
}

static uint32_t fc_lfifo_read(S32K3X8FlexCANState *s, unsigned word)
{
    S32K3FlexCANRxEntry *e = &s->lfifo[s->lfifo_head];
    uint32_t w[4] = { 0 };

    if (!s->lfifo_count) {
        return 0;
    }
    w[0] = ((uint32_t)e->idhit << 23) | (e->f.ide ? B(22) | B(21) : 0) |
           (e->f.rtr ? B(20) : 0) | ((uint32_t)e->f.dlc << 16) | e->ts;
    w[1] = fc_id_word(&e->f);
    fc_put_data(&w[2], e->f.data, e->f.len > 8 ? 8 : e->f.len, 8);
    return w[word];
}

static void fc_efifo_update_flags(S32K3X8FlexCANState *s)
{
    uint32_t erfcr = fc_get(s, FC_ERFCR);
    uint32_t st = fc_get(s, FC_ERFSR) & ~(ERFSR_W1C | B(17) | B(16) | 0x3f);

    st |= s->erfsr_flags & ERFSR_W1C;
    st |= s->efifo_count;
    if (!s->efifo_count) {
        st |= B(17);
    }
    if (s->efifo_count == S32K3X8_FLEXCAN_EFIFO_DEPTH) {
        st |= B(16);
    }
    *fc_reg(s, FC_ERFSR) = st;
    (void)erfcr;
}

static void fc_efifo_push(S32K3X8FlexCANState *s, const S32K3FlexCANFrame *f,
                          int idhit, uint16_t ts)
{
    uint32_t erfcr = fc_get(s, FC_ERFCR);
    S32K3FlexCANRxEntry *e;

    e = &s->efifo[(s->efifo_head + s->efifo_count) %
                  S32K3X8_FLEXCAN_EFIFO_DEPTH];
    e->f = *f;
    e->idhit = idhit;
    e->ts = ts;
    e->hr = fc_now_hr(s);
    s->efifo_count++;
    s->erfsr_flags |= ERFSR_DA;
    if (s->efifo_count > (erfcr & 0x1f)) {
        s->erfsr_flags |= ERFSR_WMI;
    }
    fc_efifo_update_flags(s);
}

static void fc_efifo_pop(S32K3X8FlexCANState *s)
{
    if (!s->efifo_count) {
        s->erfsr_flags |= ERFSR_UFW;
    } else {
        s->efifo_head = (s->efifo_head + 1) % S32K3X8_FLEXCAN_EFIFO_DEPTH;
        s->efifo_count--;
    }
    if (s->efifo_count) {
        s->erfsr_flags |= ERFSR_DA;
    } else {
        s->erfsr_flags &= ~ERFSR_DA;
    }
    fc_efifo_update_flags(s);
}

static uint32_t fc_efifo_read(S32K3X8FlexCANState *s, unsigned word)
{
    S32K3FlexCANRxEntry *e = &s->efifo[s->efifo_head];
    uint32_t w[20] = { 0 };
    unsigned dwords, ih;

    if (!s->efifo_count) {
        return 0;
    }
    w[0] = (e->f.edl ? B(31) : 0) | (e->f.brs ? B(30) : 0) |
           (e->f.esi ? B(29) : 0) | (e->f.ide ? B(22) | B(21) : 0) |
           (e->f.rtr ? B(20) : 0) | ((uint32_t)e->f.dlc << 16) | e->ts;
    w[1] = fc_id_word(&e->f);
    fc_put_data(&w[2], e->f.data, e->f.len, 64);
    dwords = (fc_dlc_len(e->f.dlc, e->f.edl) + 3) / 4;
    ih = 2 + dwords;
    w[ih] = e->idhit;
    w[ih + 1] = e->hr;
    return word < 20 ? w[word] : 0;
}

/* ------------------------------------------------------------------ */
/* Move-in, matching/arbitration of received frames                    */
/* ------------------------------------------------------------------ */

static void fc_store_hr(S32K3X8FlexCANState *s, unsigned idx)
{
    if (idx < S32K3X8_FLEXCAN_MAX_MB) {
        *fc_reg(s, FC_HRTS + 4 * idx) = fc_now_hr(s);
    }
}

static void fc_movein(S32K3X8FlexCANState *s, unsigned idx,
                      const S32K3FlexCANFrame *f, uint16_t ts, bool overrun)
{
    FcMbLoc m;
    uint32_t *w;
    unsigned len;

    fc_mb_loc(s, idx, &m);
    w = &s->regs[m.off >> 2];
    len = f->len > m.payload ? m.payload : f->len;
    w[0] = fc_cs_word(f, overrun ? RX_OVERRUN : RX_FULL, ts);
    w[1] = fc_id_word(f);
    fc_put_data(&w[2], f->data, len, m.payload);
    s->serviced[idx] = false;
    fc_store_hr(s, idx);
    fc_set_iflag(s, idx);
}

static void fc_unlock_mb(S32K3X8FlexCANState *s)
{
    if (s->locked_mb >= 0) {
        unsigned idx = s->locked_mb;

        s->serviced[idx] = true;
        s->locked_mb = -1;
        if (s->smb_valid) {
            s->smb_valid = false;
            fc_movein(s, s->smb_idx, &s->smb_frame, s->smb_ts,
                      !s->serviced[s->smb_idx] &&
                      fc_mb_code(s, s->smb_idx) != RX_EMPTY);
        }
    }
}

static bool fc_mb_free(S32K3X8FlexCANState *s, unsigned idx)
{
    unsigned code = fc_mb_code(s, idx);

    return code == RX_EMPTY ||
           ((code == RX_FULL || code == RX_OVERRUN) && s->serviced[idx]);
}

static void fc_deliver_mb(S32K3X8FlexCANState *s, unsigned idx,
                          const S32K3FlexCANFrame *f, uint16_t ts, bool overrun)
{
    if (s->locked_mb == (int)idx) {
        /* MB is locked by the CPU: hold the frame in the SMB (RM 73.3.6.1) */
        s->smb_valid = true;
        s->smb_idx = idx;
        s->smb_frame = *f;
        s->smb_ts = ts;
        return;
    }
    fc_movein(s, idx, f, ts, overrun);
}

/* Returns true if the frame was accepted anywhere. */
static bool fc_deliver(S32K3X8FlexCANState *s, const S32K3FlexCANFrame *f,
                       uint16_t ts)
{
    uint32_t mcr = fc_get(s, FC_MCR), c2 = fc_get(s, FC_CTRL2);
    bool irmq = mcr & MCR_IRMQ, mrp = c2 & CTRL2_MRP;
    bool lfifo_en = (mcr & MCR_RFEN) && !(mcr & MCR_FDEN);
    bool efifo_en = s->has_erf && !(mcr & MCR_RFEN) &&
                    (fc_get(s, FC_ERFCR) & B(31));
    unsigned first = fc_fifo_reserved_mbs(s), emb = fc_eff_mb(s);
    int first_free = -1, last_any = -1, fidx = -1;
    bool fifo_full = false;

    if (f->edl && !(mcr & MCR_FDEN)) {
        return false;
    }

    /* Remote answer: a remote request hitting a RANSWER MB (RRS = 0) */
    if (f->rtr && !(c2 & CTRL2_RRS)) {
        for (unsigned i = first; i < emb; i++) {
            if (fc_mb_code(s, i) == RX_RANSWER && fc_mb_matches(s, i, f)) {
                FcMbLoc m;

                fc_mb_loc(s, i, &m);
                s->regs[m.off >> 2] =
                    (s->regs[m.off >> 2] & ~(0xfU << 24)) |
                    ((uint32_t)TX_TANSWER << 24);
                fc_tx_kick(s);
                return true;
            }
        }
    }

    for (unsigned i = first; i < emb; i++) {
        unsigned code = fc_mb_code(s, i);

        if (code != RX_EMPTY && code != RX_FULL && code != RX_OVERRUN) {
            continue;
        }
        if (!fc_mb_matches(s, i, f)) {
            continue;
        }
        if (first_free < 0 && fc_mb_free(s, i)) {
            first_free = i;
        }
        last_any = i;
    }

    if (lfifo_en) {
        fidx = fc_lfifo_match(s, f);
        fifo_full = s->lfifo_count == S32K3X8_FLEXCAN_LFIFO_DEPTH;
    } else if (efifo_en) {
        fidx = fc_efifo_match(s, f);
        fifo_full = s->efifo_count == S32K3X8_FLEXCAN_EFIFO_DEPTH;
    }

    if (fidx >= 0) {
        bool to_fifo = false;

        if (!mrp) {
            to_fifo = !fifo_full;
        } else if (first_free >= 0) {
            to_fifo = false;
        } else if (last_any >= 0) {
            to_fifo = irmq && !fifo_full;
        } else {
            to_fifo = !fifo_full;
        }
        if (to_fifo) {
            if (lfifo_en) {
                fc_lfifo_push(s, f, fidx, ts);
            } else {
                fc_efifo_push(s, f, fidx, ts);
            }
            return true;
        }
        if (first_free < 0 && last_any < 0 && fifo_full) {
            if (lfifo_en) {
                *fc_reg(s, FC_IFLAG1) |= B(7);
            } else {
                s->erfsr_flags |= ERFSR_OVF;
                fc_efifo_update_flags(s);
            }
            return false;
        }
    }

    if (first_free >= 0) {
        fc_deliver_mb(s, first_free, f, ts, false);
        return true;
    }
    if (last_any >= 0) {
        fc_deliver_mb(s, last_any, f, ts, true);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Transmit                                                            */
/* ------------------------------------------------------------------ */

static uint64_t fc_arb_key(S32K3X8FlexCANState *s, unsigned idx)
{
    FcMbLoc m;
    uint32_t idw, cs;
    uint64_t key;

    fc_mb_loc(s, idx, &m);
    cs = s->regs[m.off >> 2];
    idw = s->regs[(m.off >> 2) + 1];
    if (cs & B(21)) {
        key = ((uint64_t)((idw >> 18) & 0x7ff) << 20) | B(19) |
              ((idw & 0x3ffff) << 1) | ((cs >> 20) & 1);
    } else {
        key = ((uint64_t)((idw >> 18) & 0x7ff) << 20) | (((cs >> 20) & 1) << 19);
    }
    if (fc_get(s, FC_MCR) & MCR_LPRIOEN) {
        key |= (uint64_t)(idw >> 29) << 40;
    }
    return key;
}

static void fc_tx_kick(S32K3X8FlexCANState *s)
{
    unsigned first = fc_fifo_reserved_mbs(s), emb = fc_eff_mb(s);
    int best = -1;
    uint64_t bestkey = 0;
    unsigned nom, data;
    uint64_t t;

    if (s->tx_mb >= 0 || !fc_running(s) || s->bus_off ||
        (fc_get(s, FC_CTRL1) & CTRL1_LOM)) {
        return;
    }
    for (unsigned i = first; i < emb; i++) {
        unsigned code = fc_mb_code(s, i);
        uint64_t key;

        if (code != TX_DATA && code != TX_TANSWER) {
            continue;
        }
        key = fc_arb_key(s, i);
        if (best < 0 || key < bestkey) {
            best = i;
            bestkey = key;
        }
    }
    if (best < 0) {
        return;
    }
    s->tx_mb = best;
    s->tx_is_answer = fc_mb_code(s, best) == TX_TANSWER;
    fc_frame_from_mb(s, best, &s->tx_frame);
    if (!(fc_get(s, FC_MCR) & MCR_FDEN)) {
        s->tx_frame.edl = s->tx_frame.brs = false;
        s->tx_frame.len = s->tx_frame.rtr ? 0 : fc_dlc_len(s->tx_frame.dlc, 0);
    }
    s->tx_frame.esi = s->tx_frame.edl && fc_fltconf(s) == 1;
    s->tx_ts = fc_now_ts(s);
    fc_frame_bits(&s->tx_frame, &nom, &data);
    t = nom * fc_nominal_bit_ns(s);
    if (data) {
        t += data * fc_data_bit_ns(s);
    }
    timer_mod(s->tx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + t);
    fc_sync_status(s);
}

static void fc_tx_timer_cb(void *opaque)
{
    S32K3X8FlexCANState *s = opaque;
    S32K3FlexCANFrame f = s->tx_frame;
    unsigned idx, inj = s->inject_tx_error;
    bool fast = (inj & 0x80) && f.edl && f.brs;
    FcMbLoc m;
    bool lpb = fc_get(s, FC_CTRL1) & CTRL1_LPB;
    bool acked = true;

    if (s->tx_mb < 0) {
        return;
    }
    idx = s->tx_mb;
    s->tx_mb = -1;
    fc_mb_loc(s, idx, &m);

    if ((inj & 0x7f) != ERR_NONE) {
        fc_tx_error(s, inj & 0x7f, fast);
        fc_sync_status(s);
        fc_tx_kick(s);
        return;
    }

    if (!lpb && s->canbus && s->bus_client.bus) {
        qemu_can_frame q;

        fc_to_qframe(&f, &q);
        acked = can_bus_client_send(&s->bus_client, &q, 1) > 0;
        if (!acked && s->ack_check) {
            fc_tx_error(s, ERR_ACK, false);
            fc_sync_status(s);
            fc_tx_kick(s);
            return;
        }
    }

    /* successful transmission */
    {
        uint32_t *w = &s->regs[m.off >> 2];
        uint32_t cs = w[0];

        cs = (cs & ~(0xfU << 24 | 0xffff)) |
             ((uint32_t)(s->tx_is_answer ? RX_RANSWER : TX_INACTIVE) << 24) |
             s->tx_ts;
        if (f.edl) {
            cs = (cs & ~B(29)) | (f.esi ? B(29) : 0);
        }
        w[0] = cs;
        fc_store_hr(s, idx);
        fc_set_iflag(s, idx);
    }
    fc_tx_ok(s, f.edl && f.brs);

    /* self-reception (loopback ignores SRXDIS) */
    if (lpb || !(fc_get(s, FC_MCR) & MCR_SRXDIS)) {
        fc_deliver(s, &f, s->tx_ts);
    }
    fc_sync_status(s);
    fc_tx_kick(s);
}

/* ------------------------------------------------------------------ */
/* CAN bus client                                                      */
/* ------------------------------------------------------------------ */

static bool fc_can_receive(CanBusClientState *client)
{
    S32K3X8FlexCANState *s = container_of(client, S32K3X8FlexCANState,
                                          bus_client);

    return fc_running(s) && !s->bus_off &&
           !(fc_get(s, FC_CTRL1) & CTRL1_LPB);
}

static ssize_t fc_bus_receive(CanBusClientState *client,
                              const qemu_can_frame *frames, size_t cnt)
{
    S32K3X8FlexCANState *s = container_of(client, S32K3X8FlexCANState,
                                          bus_client);
    ssize_t accepted = 0;

    for (size_t i = 0; i < cnt; i++) {
        S32K3FlexCANFrame f;
        bool fast;

        if (frames[i].can_id & QEMU_CAN_ERR_FLAG) {
            continue;
        }
        fc_from_qframe(&frames[i], &f);
        fast = f.edl && f.brs;
        if (s->inject_rx_error & 0x7f) {
            fc_rx_error(s, s->inject_rx_error & 0x7f,
                        (s->inject_rx_error & 0x80) && fast);
            fc_sync_status(s);
            continue;
        }
        fc_deliver(s, &f, fc_now_ts(s));
        if (!(fc_get(s, FC_CTRL1) & CTRL1_LOM)) {
            accepted++; /* seen and acknowledged on the bus; LOM never ACKs */
        }
        fc_rx_ok(s, fast);
        fc_sync_status(s);
    }
    return accepted;
}

static CanBusClientInfo fc_bus_client_info = {
    .can_receive = fc_can_receive,
    .receive = fc_bus_receive,
};

/* ------------------------------------------------------------------ */
/* Reset                                                               */
/* ------------------------------------------------------------------ */

static void fc_reset_state(S32K3X8FlexCANState *s)
{
    timer_del(s->tx_timer);
    timer_del(s->boff_timer);
    s->tx_mb = -1;
    s->bus_off = s->boff_done = false;
    s->txerr = s->rxerr = s->txerr_fast = s->rxerr_fast = 0;
    s->locked_mb = -1;
    s->smb_valid = false;
    s->lfifo_head = s->lfifo_count = 0;
    s->efifo_head = s->efifo_count = 0;
    s->erfsr_flags = 0;
    memset(s->serviced, 0, sizeof(s->serviced));
    s->timer_base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->timer_frozen = 0;
    s->timer_running = false;
}

/* Soft reset keeps the RAM-backed areas: MBs, RXIMR and ERFFEL. */
static void fc_reset_regs(S32K3X8FlexCANState *s, bool hard)
{
    /* Soft reset does not affect MCR[MDIS] (RM 73.6.2.1) */
    uint32_t keep_mdis = hard ? MCR_MDIS : (fc_get(s, FC_MCR) & MCR_MDIS);

    if (hard) {
        memset(s->regs, 0, sizeof(s->regs));
        for (unsigned i = 0; i < S32K3X8_FLEXCAN_MAX_MB; i++) {
            s->regs[(FC_RXIMR >> 2) + i] = 0xffffffffU;
        }
    } else {
        memset(&s->regs[0], 0, FC_MB_BASE);
        memset(&s->regs[0xa00 >> 2], 0, 0x2000 - 0xa00);
    }
    fc_reset_state(s);
    *fc_reg(s, FC_MCR) = (0xd890000fU & ~MCR_MDIS) | keep_mdis;
    *fc_reg(s, FC_CTRL2) = s->has_erf ? 0x00600000U : 0x00800000U;
    *fc_reg(s, FC_RXMGMASK) = 0xffffffffU;
    *fc_reg(s, FC_RX14MASK) = 0xffffffffU;
    *fc_reg(s, FC_RX15MASK) = 0xffffffffU;
    *fc_reg(s, FC_RXFGMASK) = 0xffffffffU;
    *fc_reg(s, FC_MECR) = 0x800c0080U;
    *fc_reg(s, FC_FDCTRL) = 0x80000100U;
    fc_timer_update_run(s);
    fc_sync_status(s);
}

/* ------------------------------------------------------------------ */
/* MMIO read                                                           */
/* ------------------------------------------------------------------ */

static uint32_t fc_read_word(S32K3X8FlexCANState *s, hwaddr a)
{
    uint32_t mcr = fc_get(s, FC_MCR);
    uint32_t v;
    unsigned idx, word;

    switch (a) {
    case FC_TIMER:
        fc_unlock_mb(s);
        return fc_timer_value(s);
    case FC_ESR1:
        v = fc_get(s, FC_ESR1);
        *fc_reg(s, FC_ESR1) &= ~ESR1_ERR_FLAGS;
        return v;
    case FC_CBT:
        return (fc_get(s, FC_CTRL2) & CTRL2_BTE) ? 0 : fc_get(s, a);
    case FC_EPRS:
    case FC_ENCBT:
    case FC_EDCBT:
    case FC_ETDC:
        return (fc_get(s, FC_CTRL2) & CTRL2_BTE) ? fc_get(s, a) : 0;
    case FC_FDCBT:
        return (fc_get(s, FC_CTRL2) & CTRL2_BTE) ? 0 : fc_get(s, a);
    case FC_FDCTRL:
        v = fc_get(s, a);
        return (fc_get(s, FC_CTRL2) & CTRL2_BTE) ? v & ~(B(15) | B(14) | 0x1f3f)
                                                  : v;
    case FC_RXFIR:
        return (mcr & MCR_RFEN) && s->lfifo_count ? s->lfifo[s->lfifo_head].idhit
                                                    : 0;
    case FC_ERFCR:
    case FC_ERFIER:
    case FC_ERFSR:
        return s->has_erf ? fc_get(s, a) : 0;
    default:
        break;
    }

    if (a >= FC_ERF_OUT && a < FC_ERF_OUT + 0x50) {
        word = (a - FC_ERF_OUT) / 4;
        if (!s->has_erf || !(fc_get(s, FC_ERFCR) & B(31))) {
            return 0;
        }
        if (!s->efifo_count) {
            s->erfsr_flags |= ERFSR_UFW;
            fc_efifo_update_flags(s);
            fc_update_irq(s);
            return 0;
        }
        v = fc_efifo_read(s, word);
        if ((mcr & MCR_DMA) && word == ((fc_get(s, FC_ERFCR) >> 26) & 0x1f)) {
            fc_efifo_pop(s);
            fc_update_irq(s);
        }
        return v;
    }
    if (a >= FC_ERF_OUT && a < FC_ERFFEL) {
        return 0;
    }
    if ((mcr & MCR_RFEN) && a >= FC_MB_BASE && a < FC_MB_BASE + 0x60) {
        if (a >= FC_MB_BASE + 0x10) {
            return 0;
        }
        word = (a - FC_MB_BASE) / 4;
        v = fc_lfifo_read(s, word);
        if ((mcr & MCR_DMA) && word == 3) {
            fc_lfifo_pop(s);
            fc_update_irq(s);
        }
        return v;
    }
    if (fc_off_to_mb(s, a, &idx, &word)) {
        v = fc_get(s, a);
        if (word == 0 && idx >= fc_fifo_reserved_mbs(s)) {
            unsigned code = (v >> 24) & 0xf;

            if (code == RX_FULL || code == RX_OVERRUN) {
                s->locked_mb = idx;
            }
        }
        return v;
    }
    if (a >= FC_MB_BASE && a < FC_RXIMR) {
        return 0;
    }
    return fc_get(s, a);
}

static uint64_t fc_read(void *opaque, hwaddr addr, unsigned size)
{
    S32K3X8FlexCANState *s = opaque;
    uint32_t v;

    if (addr >= S32K3X8_FLEXCAN_MMIO_SIZE) {
        return 0;
    }
    v = fc_read_word(s, addr & ~3ULL) >> ((addr & 3) * 8);
    return size == 4 ? v : v & ((1U << (size * 8)) - 1);
}

/* ------------------------------------------------------------------ */
/* MMIO write                                                          */
/* ------------------------------------------------------------------ */

static void fc_update_mcr_state(S32K3X8FlexCANState *s)
{
    uint32_t mcr = fc_get(s, FC_MCR) & ~MCR_RO_MASK;
    bool mdis = mcr & MCR_MDIS;

    if (mdis) {
        mcr |= MCR_LPMACK | MCR_NOTRDY;
    } else if ((mcr & MCR_HALT) && (mcr & MCR_FRZ)) {
        mcr |= MCR_FRZACK | MCR_NOTRDY;
    }
    *fc_reg(s, FC_MCR) = mcr;
    fc_timer_update_run(s);
}

static void fc_write_mcr(S32K3X8FlexCANState *s, uint32_t v)
{
    uint32_t old = fc_get(s, FC_MCR);
    bool cfg_ok = !fc_running(s);
    uint32_t nv = old;

    if (v & MCR_SOFTRST) {
        fc_reset_regs(s, false);
        return;
    }
    nv = (nv & ~(MCR_MDIS | MCR_FRZ | MCR_HALT | B(23) | B(26) | B(22) |
                 B(21) | B(30))) |
         (v & (MCR_MDIS | MCR_FRZ | MCR_HALT | B(23) | B(26) | B(22)));
    if (cfg_ok || (old & MCR_FRZACK)) {
        nv = (nv & ~MCR_CFG_MASK) | (v & MCR_CFG_MASK);
    } else {
        nv = (nv & ~(MCR_WRNEN | 0)) | (v & MCR_WRNEN);
    }
    /* FDEN and RFEN exclude each other (RM 73.3.9) */
    if ((nv & MCR_FDEN) && (nv & MCR_RFEN)) {
        nv &= ~MCR_RFEN;
    }
    *fc_reg(s, FC_MCR) = nv;
    fc_update_mcr_state(s);
    if (!(nv & MCR_MDIS) && (old & MCR_MDIS)) {
        fc_timer_sync(s);
    }
    fc_sync_status(s);
    fc_tx_kick(s);
}

static void fc_write_iflag(S32K3X8FlexCANState *s, unsigned l, uint32_t v)
{
    uint32_t mcr = fc_get(s, FC_MCR);
    hwaddr off = fc_iflag_off[l];

    if (l == 0 && (mcr & MCR_RFEN)) {
        if ((v & B(0)) && fc_frozen(s)) {
            s->lfifo_head = s->lfifo_count = 0;
            if (mcr & MCR_DMA) {
                *fc_reg(s, off) &= ~B(5);
            }
        }
        if (v & B(5)) {
            if ((*fc_reg(s, off) & B(5)) && !(mcr & MCR_DMA)) {
                fc_lfifo_pop(s);
            }
            v &= ~B(5);
        }
        v &= ~B(0);
    }
    *fc_reg(s, off) &= ~v;
}

static void fc_write_mb_word(S32K3X8FlexCANState *s, hwaddr a, unsigned idx,
                             unsigned word, uint32_t v)
{
    uint32_t mcr = fc_get(s, FC_MCR);

    if ((mcr & MCR_RFEN) && idx < 6) {
        return; /* Legacy FIFO output / engine area is read-only */
    }
    *fc_reg(s, a) = v;
    if (word != 0 || idx < fc_fifo_reserved_mbs(s)) {
        return; /* filter-table words are plain storage */
    }
    if (s->locked_mb == (int)idx) {
        s->locked_mb = -1;
        s->smb_valid = false;
    }
    s->serviced[idx] = false;
    switch ((v >> 24) & 0xf) {
    case TX_ABORT:
        if (mcr & MCR_AEN) {
            if (s->tx_mb == (int)idx) {
                timer_del(s->tx_timer);
                s->tx_mb = -1;
            }
            fc_set_iflag(s, idx);
        }
        break;
    case TX_DATA:
    case TX_TANSWER:
        fc_tx_kick(s);
        break;
    default:
        break;
    }
    fc_sync_status(s);
}

static void fc_write_word(S32K3X8FlexCANState *s, hwaddr a, uint32_t v,
                          uint32_t mask)
{
    uint32_t old = fc_get(s, a);
    bool cfg_ok = !fc_running(s);
    unsigned idx, word, l;

    v = (old & ~mask) | (v & mask);

    switch (a) {
    case FC_MCR:
        fc_write_mcr(s, v);
        return;
    case FC_CTRL1:
        fc_timer_sync(s);
        *fc_reg(s, a) = cfg_ok ? v : (old & ~CTRL1_RUN_MASK) |
                                     (v & CTRL1_RUN_MASK);
        if (s->bus_off && s->boff_done && !(v & CTRL1_BOFFREC)) {
            fc_leave_bus_off(s);
        }
        fc_sync_status(s);
        fc_tx_kick(s);
        return;
    case FC_TIMER:
        s->timer_frozen = v & 0xffff;
        s->timer_base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        return;
    case FC_RXMGMASK:
    case FC_RX14MASK:
    case FC_RX15MASK:
    case FC_RXFGMASK:
        if (cfg_ok) {
            *fc_reg(s, a) = v;
        }
        return;
    case FC_ECR:
        if (fc_get(s, FC_CTRL2) & CTRL2_ECRWRE) {
            s->txerr = v & 0xff;
            s->rxerr = (v >> 8) & 0xff;
            s->txerr_fast = (v >> 16) & 0xff;
            s->rxerr_fast = (v >> 24) & 0xff;
            fc_sync_status(s);
        }
        return;
    case FC_ESR1:
        *fc_reg(s, a) &= ~(v & ESR1_W1C & mask);
        fc_sync_status(s);
        return;
    case FC_IMASK1:
    case FC_IMASK2:
    case FC_IMASK3:
        *fc_reg(s, a) = v;
        fc_update_irq(s);
        return;
    case FC_IFLAG1:
    case FC_IFLAG2:
    case FC_IFLAG3:
        l = (a == FC_IFLAG1) ? 0 : (a == FC_IFLAG2) ? 1 : 2;
        fc_write_iflag(s, l, v & mask);
        fc_update_irq(s);
        return;
    case FC_CTRL2:
        if (cfg_ok) {
            fc_timer_sync(s);
            *fc_reg(s, a) = v & CTRL2_WR_MASK;
        }
        return;
    case FC_CBT:
        if (cfg_ok && !(fc_get(s, FC_CTRL2) & CTRL2_BTE)) {
            fc_timer_sync(s);
            *fc_reg(s, a) = v;
        }
        return;
    case FC_EPRS:
        if (cfg_ok && (fc_get(s, FC_CTRL2) & CTRL2_BTE)) {
            fc_timer_sync(s);
            *fc_reg(s, a) = v & 0x03ff03ff;
        }
        return;
    case FC_ENCBT:
        if (cfg_ok && (fc_get(s, FC_CTRL2) & CTRL2_BTE)) {
            fc_timer_sync(s);
            *fc_reg(s, a) = v & 0x1fc7f0ff;
        }
        return;
    case FC_EDCBT:
        if (cfg_ok && (fc_get(s, FC_CTRL2) & CTRL2_BTE)) {
            *fc_reg(s, a) = v & 0x03c0f01f;
        }
        return;
    case FC_ETDC:
        if (cfg_ok && (fc_get(s, FC_CTRL2) & CTRL2_BTE)) {
            *fc_reg(s, a) = v;
        }
        return;
    case FC_FDCTRL:
        if (cfg_ok) {
            *fc_reg(s, a) = v & 0x80db9f00U;
        }
        return;
    case FC_FDCBT:
        if (cfg_ok && !(fc_get(s, FC_CTRL2) & CTRL2_BTE)) {
            *fc_reg(s, a) = v & 0x3ff77ce7U;
        }
        return;
    case FC_ERFCR:
        if (s->has_erf && cfg_ok) {
            *fc_reg(s, a) = v & 0xfc7f3f1fU;
            if ((v & B(31)) && (fc_get(s, FC_MCR) & MCR_RFEN)) {
                *fc_reg(s, a) &= ~B(31);
            }
            fc_update_irq(s);
        }
        return;
    case FC_ERFIER:
        if (s->has_erf) {
            *fc_reg(s, a) = v & 0xf0000000U;
            fc_update_irq(s);
        }
        return;
    case FC_ERFSR:
        if (!s->has_erf) {
            return;
        }
        if ((mask & B(27)) && (v & ERFSR_CLR) && fc_frozen(s)) {
            s->efifo_head = s->efifo_count = 0;
        }
        if ((v & mask & ERFSR_DA) && (s->erfsr_flags & ERFSR_DA) &&
            !(fc_get(s, FC_MCR) & MCR_DMA)) {
            fc_efifo_pop(s);
        }
        s->erfsr_flags &= ~(v & mask & (ERFSR_UFW | ERFSR_OVF | ERFSR_WMI));
        fc_efifo_update_flags(s);
        fc_update_irq(s);
        return;
    default:
        break;
    }

    if (a >= FC_HRTS && a < FC_HRTS + 4 * S32K3X8_FLEXCAN_MAX_MB) {
        return; /* read-only in practice (written by the module) */
    }
    if (a >= FC_ERF_OUT && a < FC_ERFFEL) {
        return;
    }
    if (a >= FC_ERFFEL) {
        if (s->has_erf && cfg_ok) {
            *fc_reg(s, a) = v;
        }
        return;
    }
    if (fc_off_to_mb(s, a, &idx, &word)) {
        fc_write_mb_word(s, a, idx, word, v);
        return;
    }
    if (a >= FC_MB_BASE && a < FC_RXIMR) {
        return; /* beyond the MB RAM of this instance / partition */
    }
    if (a >= FC_RXIMR && a < FC_RXIMR + 4 * S32K3X8_FLEXCAN_MAX_MB) {
        if (cfg_ok) {
            *fc_reg(s, a) = v;
        }
        return;
    }
    if (a == FC_ESR2 || a == FC_CRCR || a == FC_RXFIR || a == FC_FDCRC) {
        return;
    }
    *fc_reg(s, a) = v;
}

static void fc_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    S32K3X8FlexCANState *s = opaque;
    unsigned sh = (addr & 3) * 8;
    uint32_t mask = size == 4 ? 0xffffffffU : ((1U << (size * 8)) - 1) << sh;

    if (addr >= S32K3X8_FLEXCAN_MMIO_SIZE) {
        return;
    }
    fc_write_word(s, addr & ~3ULL, (uint32_t)value << sh, mask);
}

static const MemoryRegionOps fc_ops = {
    .read = fc_read,
    .write = fc_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

/* ------------------------------------------------------------------ */
/* QOM                                                                 */
/* ------------------------------------------------------------------ */

static void fc_reset(DeviceState *dev)
{
    S32K3X8FlexCANState *s = S32K3X8_FLEXCAN(dev);

    fc_reset_regs(s, true);
}

static void fc_realize(DeviceState *dev, Error **errp)
{
    S32K3X8FlexCANState *s = S32K3X8_FLEXCAN(dev);

    s->has_erf = s->instance_id < 3;
    s->num_mb = s->instance_id < 3 ? 96 : 64;
    if (!s->pe_clock_hz) {
        error_setg(errp, "s32k3x8-flexcan: pe-clock-hz must not be 0");
        return;
    }
    s->tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, fc_tx_timer_cb, s);
    s->boff_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, fc_boff_timer_cb, s);
    fc_reset_regs(s, true);

    if (s->canbus) {
        s->bus_client.info = &fc_bus_client_info;
        s->bus_client.fd_mode = true;
        if (can_bus_insert_client(s->canbus, &s->bus_client) < 0) {
            error_setg(errp, "s32k3x8-flexcan%u: failed to connect canbus",
                       s->instance_id);
            return;
        }
    }
}

static void fc_unrealize(DeviceState *dev)
{
    S32K3X8FlexCANState *s = S32K3X8_FLEXCAN(dev);

    if (s->bus_client.bus) {
        can_bus_remove_client(&s->bus_client);
    }
    timer_free(s->tx_timer);
    timer_free(s->boff_timer);
}

static void fc_init(Object *obj)
{
    S32K3X8FlexCANState *s = S32K3X8_FLEXCAN(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->mmio, obj, &fc_ops, s, TYPE_S32K3X8_FLEXCAN,
                          S32K3X8_FLEXCAN_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->mmio);
    for (unsigned i = 0; i < S32K3X8_FLEXCAN_NUM_IRQ; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
    }
    qdev_init_gpio_out_named(DEVICE(obj), &s->dma_irq, "dma-request", 1);

    /* Test aids, settable at run time (e.g. qom-set from qtest). */
    object_property_add_uint32_ptr(obj, "ack-check", &s->ack_check,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "inject-tx-error", &s->inject_tx_error,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "inject-rx-error", &s->inject_rx_error,
                                   OBJ_PROP_FLAG_READWRITE);
}

static const Property fc_properties[] = {
    DEFINE_PROP_UINT32("can-instance", S32K3X8FlexCANState, instance_id, 0),
    DEFINE_PROP_UINT32("pe-clock-hz", S32K3X8FlexCANState, pe_clock_hz,
                       40000000),
    DEFINE_PROP_LINK("canbus", S32K3X8FlexCANState, canbus, TYPE_CAN_BUS,
                     CanBusState *),
};

static void fc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = fc_realize;
    dc->unrealize = fc_unrealize;
    device_class_set_legacy_reset(dc, fc_reset);
    device_class_set_props(dc, fc_properties);
}

static const TypeInfo fc_info = {
    .name = TYPE_S32K3X8_FLEXCAN,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(S32K3X8FlexCANState),
    .instance_init = fc_init,
    .class_init = fc_class_init,
};

static void fc_register_types(void)
{
    type_register_static(&fc_info);
}

type_init(fc_register_types)
