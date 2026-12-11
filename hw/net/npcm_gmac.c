/*
 * Nuvoton NPCM7xx/8xx GMAC Module
 *
 * Copyright 2024 Google LLC
 * Authors:
 * Hao Wu <wuhaotsh@google.com>
 * Nabih Estefan <nabihestefan@google.com>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License
 * for more details.
 *
 * Unsupported/unimplemented features:
 * - MII/MDIO behavior is a simplified PHY-register model; S32K3 EQOS Clause
 *   45 transactions and full PHY/PCS negotiation are not implemented
 * - Basic PTP second/nanosecond counters are implemented.
 */

#include "qemu/osdep.h"

#include "hw/core/registerfields.h"
#include "hw/net/mii.h"
#include "hw/net/npcm_gmac.h"
#include "migration/vmstate.h"
#include "net/checksum.h"
#include "net/eth.h"
#include "net/net.h"
#include "qemu/cutils.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "system/dma.h"
#include "trace.h"

REG32(NPCM_DMA_BUS_MODE, 0x1000)
REG32(NPCM_DMA_XMT_POLL_DEMAND, 0x1004)
REG32(NPCM_DMA_RCV_POLL_DEMAND, 0x1008)
REG32(NPCM_DMA_RX_BASE_ADDR, 0x100c)
REG32(NPCM_DMA_TX_BASE_ADDR, 0x1010)
REG32(NPCM_DMA_STATUS, 0x1014)
REG32(NPCM_DMA_CONTROL, 0x1018)
REG32(NPCM_DMA_INTR_ENA, 0x101c)
REG32(NPCM_DMA_MISSED_FRAME_CTR, 0x1020)
REG32(NPCM_DMA_HOST_TX_DESC, 0x1048)
REG32(NPCM_DMA_HOST_RX_DESC, 0x104c)
REG32(NPCM_DMA_CUR_TX_BUF_ADDR, 0x1050)
REG32(NPCM_DMA_CUR_RX_BUF_ADDR, 0x1054)
REG32(NPCM_DMA_HW_FEATURE, 0x1058)

REG32(EQOS_DMA_CH0_CONTROL, 0x1100)
REG32(EQOS_DMA_CH0_TX_CONTROL, 0x1104)
REG32(EQOS_DMA_CH0_RX_CONTROL, 0x1108)
REG32(EQOS_DMA_CH0_TXDESC_LIST_ADDRESS, 0x1114)
REG32(EQOS_DMA_CH0_RXDESC_LIST_ADDRESS, 0x111c)
REG32(EQOS_DMA_CH0_TXDESC_TAIL_POINTER, 0x1120)
REG32(EQOS_DMA_CH0_RXDESC_TAIL_POINTER, 0x1128)
REG32(EQOS_DMA_CH0_TXDESC_RING_LENGTH, 0x112c)
REG32(EQOS_DMA_CH0_RX_CONTROL2, 0x1130)
REG32(EQOS_DMA_CH0_INTERRUPT_ENABLE, 0x1134)
REG32(EQOS_DMA_CH0_CURRENT_APP_TXDESC, 0x1144)
REG32(EQOS_DMA_CH0_CURRENT_APP_RXDESC, 0x114c)
REG32(NPCM_EQOS_DMA_CH0_CURRENT_APP_TXDESC, 0x114c)
REG32(EQOS_DMA_CH0_STATUS, 0x1160)
REG32(EQOS_DMA_CH0_MISSED_FRAME_CNT, 0x1164)
REG32(EQOS_DMA_CH1_CONTROL, 0x1180)
REG32(EQOS_DMA_CH1_TX_CONTROL, 0x1184)
REG32(EQOS_DMA_CH1_RX_CONTROL, 0x1188)
REG32(EQOS_DMA_CH1_TXDESC_LIST_ADDRESS, 0x1194)
REG32(EQOS_DMA_CH1_RXDESC_LIST_ADDRESS, 0x119c)
REG32(EQOS_DMA_CH1_TXDESC_TAIL_POINTER, 0x11a0)
REG32(EQOS_DMA_CH1_RXDESC_TAIL_POINTER, 0x11a8)
REG32(EQOS_DMA_CH1_TXDESC_RING_LENGTH, 0x11ac)
REG32(EQOS_DMA_CH1_RX_CONTROL2, 0x11b0)
REG32(EQOS_DMA_CH1_INTERRUPT_ENABLE, 0x11b4)
REG32(EQOS_DMA_CH1_CURRENT_APP_TXDESC, 0x11c4)
REG32(EQOS_DMA_CH1_CURRENT_APP_RXDESC, 0x11cc)
REG32(EQOS_DMA_CH1_STATUS, 0x11e0)
REG32(EQOS_DMA_CH1_MISSED_FRAME_CNT, 0x11e4)
REG32(EQOS_DMA_CH2_CONTROL, 0x1200)
REG32(EQOS_DMA_CH2_TX_CONTROL, 0x1204)
REG32(EQOS_DMA_CH2_RX_CONTROL, 0x1208)
REG32(EQOS_DMA_CH2_TXDESC_LIST_ADDRESS, 0x1214)
REG32(EQOS_DMA_CH2_RXDESC_LIST_ADDRESS, 0x121c)
REG32(EQOS_DMA_CH2_TXDESC_TAIL_POINTER, 0x1220)
REG32(EQOS_DMA_CH2_RXDESC_TAIL_POINTER, 0x1228)
REG32(EQOS_DMA_CH2_TXDESC_RING_LENGTH, 0x122c)
REG32(EQOS_DMA_CH2_RX_CONTROL2, 0x1230)
REG32(EQOS_DMA_CH2_INTERRUPT_ENABLE, 0x1234)
REG32(EQOS_DMA_CH2_CURRENT_APP_TXDESC, 0x1244)
REG32(EQOS_DMA_CH2_CURRENT_APP_RXDESC, 0x124c)
REG32(EQOS_DMA_CH2_STATUS, 0x1260)
REG32(EQOS_DMA_CH2_MISSED_FRAME_CNT, 0x1264)

REG32(EQOS_MAC_EXT_CONFIG, 0x4)
REG32(EQOS_MAC_FPE_CTRL_STS, 0x234)
REG32(EQOS_MTL_EST_CONTROL, 0xc50)
REG32(EQOS_MTL_EST_GCL_CONTROL, 0xc80)
REG32(EQOS_MTL_EST_GCL_DATA, 0xc84)
REG32(EQOS_MTL_TXQ0_OPERATION, 0xd00)
REG32(EQOS_MTL_TXQ0_QUANTUM, 0xd18)
REG32(EQOS_MAC_INTERRUPT_STATUS, 0xac)
REG32(EQOS_MAC_INTERRUPT_ENABLE, 0xb4)
REG32(EQOS_MAC_PHYIF_STATUS, 0xf8)
REG32(EQOS_MAC_VLAN_TAG_CTRL, 0x50)
REG32(EQOS_MAC_VLAN_TAG_FILTER0, 0x54)
REG32(EQOS_MAC_VLAN_HASH_TABLE, 0x58)
REG32(EQOS_MAC_VLAN_INCL, 0x60)
REG32(EQOS_MAC_INNER_VLAN_INCL, 0x64)
REG32(EQOS_MAC_PACKET_FILTER, 0x8)
REG32(EQOS_MAC_HASH_TABLE0, 0x10)
REG32(EQOS_MAC_RXQ_CONTROL0, 0x0a0)
REG32(EQOS_MAC_RXQ_CONTROL1, 0x0a4)
REG32(EQOS_MAC_RXQ_CONTROL2, 0x0a8)
REG32(EQOS_MAC_RXQ_CONTROL3, 0x0ac)
REG32(EQOS_MAC_MDIO_ADDRESS, 0x200)
REG32(EQOS_MAC_MDIO_DATA, 0x204)
REG32(EQOS_MAC_ADDR0_HI, 0x300)
REG32(EQOS_MAC_ADDR0_LO, 0x304)
REG32(EQOS_MAC_ADDR1_HI, 0x308)
REG32(EQOS_MAC_ADDR1_LO, 0x30c)
REG32(EQOS_MAC_ADDR2_HI, 0x310)
REG32(EQOS_MAC_ADDR2_LO, 0x314)
REG32(EQOS_MTL_RXQ_DMA_MAP0, 0xc30)

REG32(NPCM_GMAC_MAC_CONFIG, 0x0)
REG32(NPCM_GMAC_FRAME_FILTER, 0x4)
REG32(NPCM_GMAC_HASH_HIGH, 0x8)
REG32(NPCM_GMAC_HASH_LOW, 0xc)
REG32(NPCM_GMAC_MII_ADDR, 0x10)
REG32(NPCM_GMAC_MII_DATA, 0x14)
REG32(NPCM_GMAC_FLOW_CTRL, 0x18)
REG32(NPCM_GMAC_VLAN_FLAG, 0x1c)
REG32(NPCM_GMAC_VERSION, 0x20)
REG32(NPCM_GMAC_WAKEUP_FILTER, 0x28)
REG32(NPCM_GMAC_PMT, 0x2c)
REG32(NPCM_GMAC_LPI_CTRL, 0x30)
REG32(NPCM_GMAC_TIMER_CTRL, 0x34)
REG32(NPCM_GMAC_INT_STATUS, 0x38)
REG32(NPCM_GMAC_INT_MASK, 0x3c)
REG32(NPCM_GMAC_MAC0_ADDR_HI, 0x40)
REG32(NPCM_GMAC_MAC0_ADDR_LO, 0x44)
REG32(NPCM_GMAC_MAC1_ADDR_HI, 0x48)
REG32(NPCM_GMAC_MAC1_ADDR_LO, 0x4c)
REG32(NPCM_GMAC_MAC2_ADDR_HI, 0x50)
REG32(NPCM_GMAC_MAC2_ADDR_LO, 0x54)
REG32(NPCM_GMAC_MAC3_ADDR_HI, 0x58)
REG32(NPCM_GMAC_MAC3_ADDR_LO, 0x5c)
REG32(NPCM_GMAC_RGMII_STATUS, 0xd8)
REG32(NPCM_GMAC_WATCHDOG, 0xdc)
REG32(NPCM_GMAC_PTP_TCR, 0x700)
REG32(NPCM_GMAC_PTP_SSIR, 0x704)
REG32(NPCM_GMAC_PTP_STSR, 0x708)
REG32(NPCM_GMAC_PTP_STNSR, 0x70c)
REG32(NPCM_GMAC_PTP_STSUR, 0x710)
REG32(NPCM_GMAC_PTP_STNSUR, 0x714)
REG32(NPCM_GMAC_PTP_TAR, 0x718)
REG32(NPCM_GMAC_PTP_TTSR, 0x71c)

/* S32K3 EQOS MMC packet counters (RM 76.17.36 and 76.17.42). */
REG32(EQOS_MMC_TX_PACKET_COUNT_GOOD, 0x768)
REG32(EQOS_MMC_RX_PACKETS_COUNT_GOOD_BAD, 0x780)

/* Register Fields */
#define EQOS_MDIO_ADDRESS_GB               BIT(0)
#define EQOS_MDIO_ADDRESS_C45E             BIT(1)
#define EQOS_MDIO_ADDRESS_GOC_SHIFT        2
#define EQOS_MDIO_ADDRESS_GOC_LENGTH       2
#define EQOS_MDIO_ADDRESS_GOC_WRITE        1
#define EQOS_MDIO_ADDRESS_GOC_POST_READ_INC 2
#define EQOS_MDIO_ADDRESS_GOC_READ         3
#define EQOS_MDIO_DATA_RA_SHIFT            16
#define EQOS_MDIO_DATA_GD_MASK             0xffff
#define EQOS_MDIO_ADDRESS_CR_LENGTH        4
#define EQOS_MDIO_ADDRESS_PA_SHIFT         21
#define EQOS_MDIO_ADDRESS_PA_LENGTH        5
#define EQOS_MDIO_ADDRESS_RDA_SHIFT        16
#define EQOS_MDIO_ADDRESS_RDA_LENGTH       5
#define EQOS_MAC_PHYIF_LNKSTS              BIT(19)
#define EQOS_MAC_PHYIF_LNKSPEED_SHIFT      17
#define EQOS_MAC_PHYIF_LNKMOD              BIT(16)
#define EQOS_MAC_INT_RGSMIIIS              BIT(0)
#define EQOS_MAC_INT_RGSMIIIE              BIT(0)

/* Partner ability bits: 10HD, 10FD, 100HD, 100FD, 1000HD, 1000FD, pause. */
#define PHY_ABIL_10HD  BIT(0)
#define PHY_ABIL_10FD  BIT(1)
#define PHY_ABIL_100HD BIT(2)
#define PHY_ABIL_100FD BIT(3)
#define PHY_ABIL_1000HD BIT(4)
#define PHY_ABIL_1000FD BIT(5)
#define PHY_ABIL_PAUSE BIT(6)

static void gmac_update_irq(NPCMGMACState *gmac);

#define NPCM_GMAC_MII_ADDR_BUSY             BIT(0)
#define NPCM_GMAC_MII_ADDR_WRITE            BIT(1)
#define NPCM_GMAC_MII_ADDR_GR(rv)           extract16((rv), 6, 5)
#define NPCM_GMAC_MII_ADDR_PA(rv)           extract16((rv), 11, 5)

#define NPCM_GMAC_INT_MASK_LPIIM            BIT(10)
#define NPCM_GMAC_INT_MASK_PMTM             BIT(3)
#define NPCM_GMAC_INT_MASK_RGIM             BIT(0)

#define NPCM_DMA_BUS_MODE_SWR               BIT(0)

#define EQOS_DMA_CH0_TX_CONTROL_ST          BIT(0)
#define EQOS_DMA_CH0_RX_CONTROL_SR          BIT(0)
#define EQOS_DMA_CHANNEL_COUNT              3
#define EQOS_DMA_CHANNEL_STRIDE             0x80
#define EQOS_DMA_CHANNEL_WORD_STRIDE        (EQOS_DMA_CHANNEL_STRIDE / 4)
#define EQOS_DMA_CH_REG(channel, reg) \
    (R_EQOS_DMA_CH0_##reg + (channel) * EQOS_DMA_CHANNEL_WORD_STRIDE)

static unsigned eqos_dma_channel_from_offset(hwaddr offset)
{
    return (offset - A_EQOS_DMA_CH0_CONTROL) / EQOS_DMA_CHANNEL_STRIDE;
}
#define EQOS_DMA_CH0_CONTROL_DSL_SHIFT      18
#define EQOS_DMA_CH0_CONTROL_DSL_MASK       0x7
/* S32K3xx uses a 64-bit GMAC DMA data bus. */
#define EQOS_DMA_BUS_WIDTH_BYTES            8
#define EQOS_TX_DESC_STRIDE                 32
#define EQOS_TDES2_IOC                      BIT(31)
#define EQOS_TDES3_OWN                      BIT(31)
#define EQOS_TDES3_FD                       BIT(29)
#define EQOS_TDES3_LD                       BIT(28)
#define EQOS_TDES3_FL_MASK                  0x7fff
#define EQOS_TDES3_CIC_SHIFT                16
#define EQOS_TDES3_CIC_MASK                 0x3
#define EQOS_TDES3_ES                       BIT(15)
#define EQOS_RDES3_OWN                      BIT(31)
#define EQOS_RDES3_IOC                      BIT(30)
#define EQOS_RDES3_BUF2V                    BIT(25)
#define EQOS_RDES3_BUF1V                    BIT(24)
#define EQOS_RDES3_FD                       BIT(29)
#define EQOS_RDES3_LD                       BIT(28)
#define EQOS_RDES3_PACKET_LEN_MASK          0x7fff
#define EQOS_RDES3_ES                       BIT(15)
#define EQOS_RDES3_RS0V                     BIT(25)
#define EQOS_RDES1_IPCE                     BIT(7)
#define EQOS_RDES1_IPCB                     BIT(6)
#define EQOS_RDES1_IPV6                     BIT(5)
#define EQOS_RDES1_IPV4                     BIT(4)
#define EQOS_RDES1_IPHE                     BIT(3)
#define EQOS_RDES2_VTIR_SHIFT               14
#define EQOS_RDES2_VTIR_MASK                0x3
#define EQOS_VLAN_EVLS_SHIFT                21
#define EQOS_VLAN_ERIVLT                    BIT(27)
#define EQOS_VLAN_EDVLP                     BIT(26)
#define EQOS_VLAN_VTHM                      BIT(25)
#define EQOS_VLAN_EVLRXS                    BIT(24)
#define EQOS_VLAN_EIVLS_SHIFT               28
#define EQOS_VLAN_EIVLRXS                   BIT(31)
#define EQOS_VLAN_VTIM                      BIT(17)
#define EQOS_VLAN_ETV                       BIT(16)
#define EQOS_VLAN_ERSVLM                    BIT(19)

#define EQOS_DMA_STATUS_TI                  BIT(0)
#define EQOS_DMA_STATUS_TPS                 BIT(1)
#define EQOS_DMA_STATUS_TBU                 BIT(2)
#define EQOS_DMA_STATUS_RI                  BIT(6)
#define EQOS_DMA_STATUS_RBU                 BIT(7)
#define EQOS_DMA_STATUS_RPS                 BIT(8)
#define EQOS_DMA_STATUS_RWT                 BIT(9)
#define EQOS_DMA_STATUS_ETI                 BIT(10)
#define EQOS_DMA_STATUS_ERI                 BIT(11)
#define EQOS_DMA_STATUS_FBE                 BIT(12)
#define EQOS_DMA_STATUS_CDE                 BIT(13)
#define EQOS_DMA_STATUS_AIS                 BIT(14)
#define EQOS_DMA_STATUS_NIS                 BIT(15)
#define EQOS_DMA_STATUS_NORMAL_MASK         (EQOS_DMA_STATUS_TI | \
                                             EQOS_DMA_STATUS_TBU | \
                                             EQOS_DMA_STATUS_RI | \
                                             EQOS_DMA_STATUS_ERI)
#define EQOS_DMA_STATUS_ABNORMAL_MASK       (EQOS_DMA_STATUS_TPS | \
                                             EQOS_DMA_STATUS_RBU | \
                                             EQOS_DMA_STATUS_RPS | \
                                             EQOS_DMA_STATUS_RWT | \
                                             EQOS_DMA_STATUS_ETI | \
                                             EQOS_DMA_STATUS_FBE | \
                                             EQOS_DMA_STATUS_CDE)
#define EQOS_DMA_STATUS_W1C_MASK            0x0000ffff
#define EQOS_DMA_INT_NIE                    BIT(15)
#define EQOS_DMA_INT_AIE                    BIT(14)

static const uint32_t npcm_gmac_cold_reset_values[NPCM_GMAC_NR_REGS] = {
    /* Reduce version to 3.2 so that the kernel can enable interrupt. */
    [R_NPCM_GMAC_VERSION]         = 0x00001032,
    [R_NPCM_GMAC_TIMER_CTRL]      = 0x03e80000,
    [R_NPCM_GMAC_MAC0_ADDR_HI]    = 0x8000ffff,
    [R_NPCM_GMAC_MAC0_ADDR_LO]    = 0xffffffff,
    [R_NPCM_GMAC_MAC1_ADDR_HI]    = 0x0000ffff,
    [R_NPCM_GMAC_MAC1_ADDR_LO]    = 0xffffffff,
    [R_NPCM_GMAC_MAC2_ADDR_HI]    = 0x0000ffff,
    [R_NPCM_GMAC_MAC2_ADDR_LO]    = 0xffffffff,
    [R_NPCM_GMAC_MAC3_ADDR_HI]    = 0x0000ffff,
    [R_NPCM_GMAC_MAC3_ADDR_LO]    = 0xffffffff,
    [R_NPCM_GMAC_PTP_TCR]         = 0x00002000,
    [R_NPCM_DMA_BUS_MODE]         = 0x00020101,
    [R_NPCM_DMA_HW_FEATURE]       = 0x100d4f37,
};

static const uint16_t phy_reg_init[] = {
    [MII_BMCR]      = MII_BMCR_AUTOEN | MII_BMCR_FD | MII_BMCR_SPEED1000,
    [MII_BMSR]      = MII_BMSR_100TX_FD | MII_BMSR_100TX_HD | MII_BMSR_10T_FD |
                      MII_BMSR_10T_HD | MII_BMSR_EXTSTAT | MII_BMSR_AUTONEG |
                      MII_BMSR_LINK_ST | MII_BMSR_EXTCAP,
    [MII_PHYID1]    = 0x0362,
    [MII_PHYID2]    = 0x5e6a,
    [MII_ANAR]      = MII_ANAR_TXFD | MII_ANAR_TX | MII_ANAR_10FD |
                      MII_ANAR_10 | MII_ANAR_CSMACD,
    [MII_ANLPAR]    = MII_ANLPAR_ACK | MII_ANLPAR_PAUSE |
                      MII_ANLPAR_TXFD | MII_ANLPAR_TX | MII_ANLPAR_10FD |
                      MII_ANLPAR_10 | MII_ANLPAR_CSMACD,
    [MII_ANER]      = 0x64 | MII_ANER_NWAY,
    [MII_ANNP]      = 0x2001,
    [MII_CTRL1000]  = MII_CTRL1000_FULL,
    [MII_STAT1000]  = MII_STAT1000_FULL,
    [MII_EXTSTAT]   = 0x3000, /* 1000BASTE_T full-duplex capable */
};

static void npcm_gmac_soft_reset(NPCMGMACState *gmac)
{
    memcpy(gmac->regs, npcm_gmac_cold_reset_values,
           NPCM_GMAC_NR_REGS * sizeof(uint32_t));
    if (gmac->s32k3_mode) {
        gmac->regs[R_EQOS_MAC_ADDR0_HI] = 0x8000ffff;
        gmac->regs[R_EQOS_MAC_ADDR0_LO] = 0xffffffff;
        gmac->regs[R_EQOS_MAC_ADDR1_HI] = 0x0000ffff;
        gmac->regs[R_EQOS_MAC_ADDR1_LO] = 0xffffffff;
        gmac->regs[R_EQOS_MAC_ADDR2_HI] = 0x0000ffff;
        gmac->regs[R_EQOS_MAC_ADDR2_LO] = 0xffffffff;
        gmac->regs[R_EQOS_MAC_MDIO_ADDRESS] = 0;
        gmac->regs[R_EQOS_MAC_MDIO_DATA] = 0;
        gmac->regs[R_EQOS_DMA_CH0_CURRENT_APP_TXDESC] = 0;
        gmac->regs[R_EQOS_DMA_CH0_CURRENT_APP_RXDESC] = 0;
    }
    gmac->ptp_time_offset_ns = 0;
    gmac->eqos_tx_packet_count_good = 0;
    gmac->eqos_rx_packets_count_good_bad = 0;
    if (gmac->s32k3_mode) {
        /* IEEE 802.3 Clause 45 common identification/status defaults. */
        for (unsigned phy = 0; phy < NPCM_GMAC_MAX_PHYS; phy++) {
            for (unsigned devad = 0; devad < 32; devad++) {
                gmac->phy_c45[phy][devad][0] = 0xffff;
                gmac->phy_c45[phy][devad][1] = 0xffff;
                gmac->phy_c45[phy][devad][2] = 0xffff;
                gmac->phy_c45[phy][devad][3] = 0xffff;
            }
            /* IEEE 802.3 / RM-checked, no silicon comparison. */
            gmac->phy_c45[phy][1][0] = 0x0000; /* PMA/PMD control 1 */
            gmac->phy_c45[phy][1][1] = 0x0004; /* PMA/PMD status 1 */
            gmac->phy_c45[phy][1][2] = 0x0000; /* PMA/PMD device ID MSW */
            gmac->phy_c45[phy][1][3] = 0x0000; /* PMA/PMD device ID LSW */
            gmac->phy_c45[phy][1][4] = 0x0000; /* speed ability */
            gmac->phy_c45[phy][1][5] = 0x0001; /* devices in package MSW */
            gmac->phy_c45[phy][1][6] = 0x0000; /* devices in package LSW */
            gmac->phy_c45[phy][1][7] = 0x0000; /* package identifier */
            gmac->phy_c45[phy][1][8] = 0x0000;
            gmac->phy_c45[phy][1][10] = 0x0000; /* PMA/PMD control 2 */
            gmac->phy_c45[phy][1][11] = 0x0000;
            gmac->phy_c45[phy][1][12] = 0x0000;
            gmac->phy_c45[phy][1][18] = 0x0000; /* BASE-T1 extended ability */
            gmac->phy_c45[phy][3][1] = 0x0004; /* PCS status 1 */
            gmac->phy_c45[phy][3][5] = 0x0001; /* PCS devices in package */
            gmac->phy_c45[phy][7][0] = 0x0000; /* AN control */
            gmac->phy_c45[phy][7][1] = 0x0004; /* AN status */
            gmac->phy_c45[phy][7][2] = 0x0000; /* AN advertisement */
            gmac->phy_c45[phy][7][3] = 0x0000; /* AN LP base page */
            gmac->phy_c45[phy][7][5] = 0x0001;
            gmac->phy_c45[phy][7][6] = 0x0000;
            gmac->phy_c45[phy][7][0x0200 & 31] = 0x0000; /* T1 AN RW */
        }
    }
    /* Clear reset bits */
    gmac->regs[R_NPCM_DMA_BUS_MODE] &= ~NPCM_DMA_BUS_MODE_SWR;
}

static uint32_t phy_local_abilities(NPCMGMACState *gmac)
{
    uint32_t a = PHY_ABIL_10HD | PHY_ABIL_10FD | PHY_ABIL_100HD |
                 PHY_ABIL_100FD | PHY_ABIL_PAUSE;
    if (g_strcmp0(gmac->phy_interface, "rgmii") == 0 ||
        g_strcmp0(gmac->phy_interface, "sgmii") == 0) {
        a |= PHY_ABIL_1000HD | PHY_ABIL_1000FD;
    }
    return a;
}

static uint16_t phy_ability_to_anar(uint32_t a)
{
    return MII_ANAR_CSMACD | (a & PHY_ABIL_10HD ? MII_ANAR_10 : 0) |
        (a & PHY_ABIL_10FD ? MII_ANAR_10FD : 0) |
        (a & PHY_ABIL_100HD ? MII_ANAR_TX : 0) |
        (a & PHY_ABIL_100FD ? MII_ANAR_TXFD : 0) |
        (a & PHY_ABIL_PAUSE ? MII_ANAR_PAUSE : 0);
}

static uint32_t phy_anar_abilities(uint16_t v)
{
    return (v & MII_ANAR_10 ? PHY_ABIL_10HD : 0) |
        (v & MII_ANAR_10FD ? PHY_ABIL_10FD : 0) |
        (v & MII_ANAR_TX ? PHY_ABIL_100HD : 0) |
        (v & MII_ANAR_TXFD ? PHY_ABIL_100FD : 0) |
        (v & MII_ANAR_PAUSE ? PHY_ABIL_PAUSE : 0);
}

static void gmac_phy_update_status(NPCMGMACState *gmac, bool link)
{
    uint32_t old = gmac->regs[R_EQOS_MAC_PHYIF_STATUS];
    uint32_t status = link ? EQOS_MAC_PHYIF_LNKSTS : 0;
    if (link) {
        status |= (gmac->phy_speed == 1000 ? 2 : gmac->phy_speed == 100 ? 1 : 0)
                  << EQOS_MAC_PHYIF_LNKSPEED_SHIFT;
        status |= gmac->phy_full_duplex ? EQOS_MAC_PHYIF_LNKMOD : 0;
    }
    gmac->regs[R_EQOS_MAC_PHYIF_STATUS] = status;
    if ((old ^ status) & EQOS_MAC_PHYIF_LNKSTS) {
        gmac->regs[R_EQOS_MAC_INTERRUPT_STATUS] |= EQOS_MAC_INT_RGSMIIIS;
    }
    gmac_update_irq(gmac);
}

static void gmac_phy_an_complete(NPCMGMACState *gmac)
{
    uint32_t local = phy_anar_abilities(gmac->phy_regs[0][MII_ANAR]);
    uint32_t allowed = phy_local_abilities(gmac);
    uint32_t common = local & allowed & gmac->phy_partner_abilities;
    static const uint32_t order[] = { PHY_ABIL_1000FD, PHY_ABIL_1000HD,
        PHY_ABIL_100FD, PHY_ABIL_100HD, PHY_ABIL_10FD, PHY_ABIL_10HD };
    uint32_t selected = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(order); i++) {
        if (common & order[i]) { selected = order[i]; break; }
    }
    gmac->phy_regs[0][MII_ANLPAR] = phy_ability_to_anar(gmac->phy_partner_abilities) |
        (selected ? MII_ANLPAR_ACK : 0);
    gmac->phy_regs[0][MII_BMSR] &= ~(MII_BMSR_LINK_ST | MII_BMSR_AN_COMP);
    if (selected) {
        gmac->phy_speed = (selected & (PHY_ABIL_1000HD | PHY_ABIL_1000FD)) ? 1000 :
                          (selected & (PHY_ABIL_100HD | PHY_ABIL_100FD)) ? 100 : 10;
        gmac->phy_full_duplex = selected & (PHY_ABIL_10FD | PHY_ABIL_100FD | PHY_ABIL_1000FD);
        gmac->phy_regs[0][MII_BMSR] |= MII_BMSR_LINK_ST | MII_BMSR_AN_COMP;
    }
    gmac_phy_update_status(gmac, selected != 0);
}

static void gmac_phy_an_timer(void *opaque)
{
    NPCMGMACState *gmac = opaque;
    gmac_phy_an_complete(gmac);
}

static void gmac_phy_start_an(NPCMGMACState *gmac)
{
    gmac->phy_regs[0][MII_BMSR] &= ~(MII_BMSR_LINK_ST | MII_BMSR_AN_COMP);
    timer_mod_ns(gmac->phy_an_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                 (uint64_t)gmac->phy_an_delay_ms * (NANOSECONDS_PER_SECOND / 1000));
    gmac_phy_update_status(gmac, false);
}

static void gmac_phy_set_link(NPCMGMACState *gmac, bool active)
{
    if (gmac->s32k3_mode && active &&
        (gmac->phy_regs[0][MII_BMCR] & MII_BMCR_AUTOEN) &&
        !(gmac->phy_regs[0][MII_BMCR] & MII_BMCR_PDOWN)) {
        gmac->phy_speed = 1000;
        gmac->phy_full_duplex = true;
        gmac->phy_regs[0][MII_BMSR] |= MII_BMSR_LINK_ST | MII_BMSR_AN_COMP;
        gmac_phy_update_status(gmac, true);
        return;
    }
    if (active && !(gmac->phy_regs[0][MII_BMCR] & MII_BMCR_PDOWN)) {
        uint16_t bmcr = gmac->phy_regs[0][MII_BMCR];
        gmac->phy_speed = (bmcr & MII_BMCR_SPEED1000) ? 1000 : (bmcr & MII_BMCR_SPEED100) ? 100 : 10;
        gmac->phy_full_duplex = bmcr & MII_BMCR_FD;
        gmac->phy_regs[0][MII_BMSR] |= MII_BMSR_LINK_ST;
        if (gmac->phy_regs[0][MII_BMCR] & MII_BMCR_AUTOEN) {
            gmac->phy_regs[0][MII_BMSR] |= MII_BMSR_AN_COMP;
        }
    } else {
        gmac->phy_regs[0][MII_BMSR] &= ~(MII_BMSR_LINK_ST | MII_BMSR_AN_COMP);
    }
    gmac_phy_update_status(gmac, active);
}

static void eqos_mdio_access(NPCMGMACState *gmac, uint32_t value)
{
    uint32_t operation = extract32(value, EQOS_MDIO_ADDRESS_GOC_SHIFT,
                                   EQOS_MDIO_ADDRESS_GOC_LENGTH);
    uint8_t phy = extract32(value, EQOS_MDIO_ADDRESS_PA_SHIFT,
                            EQOS_MDIO_ADDRESS_PA_LENGTH);
    uint8_t reg = extract32(value, EQOS_MDIO_ADDRESS_RDA_SHIFT,
                            EQOS_MDIO_ADDRESS_RDA_LENGTH);
    uint16_t data = 0xffff;
    bool c45 = value & EQOS_MDIO_ADDRESS_C45E;
    uint8_t devad = reg;
            uint16_t address = gmac->regs[R_EQOS_MAC_MDIO_DATA] >> EQOS_MDIO_DATA_RA_SHIFT;

    if (c45 && phy < NPCM_GMAC_MAX_PHYS && devad < 32) {
        if (operation == EQOS_MDIO_ADDRESS_GOC_WRITE) {
            data = gmac->regs[R_EQOS_MAC_MDIO_DATA] & EQOS_MDIO_DATA_GD_MASK;
            gmac->phy_c45[phy][devad][address & (NPCM_GMAC_MAX_PHY_C45_REGS - 1)] = data;
        } else if (operation == EQOS_MDIO_ADDRESS_GOC_READ ||
                   operation == EQOS_MDIO_ADDRESS_GOC_POST_READ_INC) {
            data = gmac->phy_c45[phy][devad][address & (NPCM_GMAC_MAX_PHY_C45_REGS - 1)];
            gmac->regs[R_EQOS_MAC_MDIO_DATA] = (uint32_t)address <<
                EQOS_MDIO_DATA_RA_SHIFT | data;
            if (operation == EQOS_MDIO_ADDRESS_GOC_POST_READ_INC) {
                address++;
                gmac->regs[R_EQOS_MAC_MDIO_DATA] = (uint32_t)address <<
                    EQOS_MDIO_DATA_RA_SHIFT | data;
            }
        }
    } else if (!c45 && phy == 0 && reg < NPCM_GMAC_MAX_PHY_REGS) {
        if (operation == EQOS_MDIO_ADDRESS_GOC_WRITE) {
            data = gmac->regs[R_EQOS_MAC_MDIO_DATA];
            if (reg == MII_BMCR && (data & MII_BMCR_RESET)) {
                memcpy(gmac->phy_regs[0], phy_reg_init, sizeof(phy_reg_init));
                gmac->phy_regs[0][MII_ANAR] = phy_ability_to_anar(phy_local_abilities(gmac));
    if (gmac->s32k3_mode && g_strcmp0(gmac->phy_interface, "rgmii") != 0 &&
        g_strcmp0(gmac->phy_interface, "sgmii") != 0) {
        gmac->phy_regs[0][MII_EXTSTAT] &= ~(MII_EXTSTAT_1000T_FD | MII_EXTSTAT_1000T_HD);
        gmac->phy_regs[0][MII_CTRL1000] = 0;
        gmac->phy_regs[0][MII_STAT1000] = 0;
    }
                gmac_phy_set_link(gmac, !qemu_get_queue(gmac->nic)->link_down);
                data = gmac->phy_regs[0][MII_BMCR];
            } else {
                bool restart = data & MII_BMCR_ANRESTART;
                data &= ~(MII_BMCR_RESET | MII_BMCR_ANRESTART);
                gmac->phy_regs[phy][reg] = data;
                if (reg == MII_BMCR && restart && (data & MII_BMCR_AUTOEN)) {
                    gmac->phy_regs[phy][MII_ANLPAR] =
                        (gmac->phy_regs[phy][MII_ANAR] & 0x0fff) | MII_ANLPAR_ACK;
                    gmac_phy_start_an(gmac);
                } else {
                    gmac_phy_set_link(gmac, !qemu_get_queue(gmac->nic)->link_down &&
                                      !(data & MII_BMCR_PDOWN));
                    if (reg == MII_BMCR && (data & MII_BMCR_AUTOEN) &&
                        !(data & MII_BMCR_PDOWN)) {
                        gmac->phy_regs[phy][MII_ANLPAR] =
                            (gmac->phy_regs[phy][MII_ANAR] & 0x0fff) | MII_ANLPAR_ACK;
                        gmac->phy_regs[phy][MII_BMSR] |= MII_BMSR_AN_COMP;
                    }
                }
            }
        } else if (operation == EQOS_MDIO_ADDRESS_GOC_READ) {
            data = gmac->phy_regs[phy][reg];
            gmac->regs[R_EQOS_MAC_MDIO_DATA] = data;
        }
    } else if (!c45 && phy != 0 && operation == EQOS_MDIO_ADDRESS_GOC_READ) {
        /* Only PHY address 0 is modeled for Clause 22. */
        gmac->regs[R_EQOS_MAC_MDIO_DATA] = 0xffff;
    }

    trace_npcm_gmac_mdio_access(DEVICE(gmac)->canonical_path,
                                operation == EQOS_MDIO_ADDRESS_GOC_WRITE,
                                phy, reg, data);
    gmac->regs[R_EQOS_MAC_MDIO_ADDRESS] = value & ~EQOS_MDIO_ADDRESS_GB;
}

static unsigned eqos_rx_queue(NPCMGMACState *gmac,
                              const uint8_t *buf, size_t len)
{
    uint32_t queue_enable = gmac->regs[R_EQOS_MAC_RXQ_CONTROL0];
    uint32_t priorities = gmac->regs[R_EQOS_MAC_RXQ_CONTROL2];

    if (len >= 18 &&
        ((buf[12] == 0x81 && buf[13] == 0x00) ||
         (buf[12] == 0x88 && buf[13] == 0xa8))) {
        unsigned priority = (buf[14] >> 5) & 0x7;

        for (unsigned queue = 0; queue < EQOS_DMA_CHANNEL_COUNT; queue++) {
            uint32_t enabled = extract32(queue_enable, queue * 2, 2);
            uint32_t priority_mask = extract32(priorities, queue * 8, 8);

            if (enabled && (priority_mask & BIT(priority))) {
                return queue;
            }
        }
    }

    unsigned queue = extract32(gmac->regs[R_EQOS_MAC_RXQ_CONTROL1], 12, 3);
    return queue < EQOS_DMA_CHANNEL_COUNT &&
           extract32(queue_enable, queue * 2, 2) ? queue : 0;
}

static unsigned eqos_rx_dma_channel(NPCMGMACState *gmac,
                                    const uint8_t *buf, size_t len)
{
    static const unsigned map_shifts[EQOS_DMA_CHANNEL_COUNT] = { 0, 8, 16 };
    static const unsigned dynamic_bits[EQOS_DMA_CHANNEL_COUNT] = { 4, 12, 20 };
    unsigned queue = eqos_rx_queue(gmac, buf, len);
    uint32_t map = gmac->regs[R_EQOS_MTL_RXQ_DMA_MAP0];
    unsigned channel;

    if (map & BIT(dynamic_bits[queue])) {
        /* Dynamic DA/L3-L4 channel selection is not modeled yet. */
        return 0;
    }

    channel = extract32(map, map_shifts[queue], 2);
    if (channel >= EQOS_DMA_CHANNEL_COUNT) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: RX queue %u maps to unavailable DMA channel %u\n",
                      DEVICE(gmac)->canonical_path, queue, channel);
        return 0;
    }
    return channel;
}

static bool gmac_can_receive(NetClientState *nc)
{
    NPCMGMACState *gmac = NPCM_GMAC(qemu_get_nic_opaque(nc));

    if (gmac->s32k3_mode) {
        if (!(gmac->regs[R_NPCM_GMAC_MAC_CONFIG] & BIT(0))) {
            return false;
        }
        for (int channel = 0; channel < EQOS_DMA_CHANNEL_COUNT; channel++) {
            if (gmac->regs[EQOS_DMA_CH_REG(channel, RX_CONTROL)] &
                EQOS_DMA_CH0_RX_CONTROL_SR) {
                return true;
            }
        }
        return false;
    }

    /* If GMAC receive is disabled. */
    if (!(gmac->regs[R_NPCM_GMAC_MAC_CONFIG] & NPCM_GMAC_MAC_CONFIG_RX_EN)) {
        return false;
    }

    /* If GMAC DMA RX is stopped. */
    if (!(gmac->regs[R_NPCM_DMA_CONTROL] & NPCM_DMA_CONTROL_START_STOP_RX)) {
        return false;
    }
    return true;
}

/*
 * Function that updates the GMAC IRQ
 * It find the logical OR of the enabled bits for NIS (if enabled)
 * It find the logical OR of the enabled bits for AIS (if enabled)
 */
static void gmac_update_irq(NPCMGMACState *gmac)
{
    /*
     * Check if the normal interrupts summary is enabled
     * if so, add the bits for the summary that are enabled
     */
    if (gmac->regs[R_NPCM_DMA_INTR_ENA] & gmac->regs[R_NPCM_DMA_STATUS] &
        (NPCM_DMA_INTR_ENAB_NIE_BITS)) {
        gmac->regs[R_NPCM_DMA_STATUS] |=  NPCM_DMA_STATUS_NIS;
    }
    /*
     * Check if the abnormal interrupts summary is enabled
     * if so, add the bits for the summary that are enabled
     */
    if (gmac->regs[R_NPCM_DMA_INTR_ENA] & gmac->regs[R_NPCM_DMA_STATUS] &
        (NPCM_DMA_INTR_ENAB_AIE_BITS)) {
        gmac->regs[R_NPCM_DMA_STATUS] |=  NPCM_DMA_STATUS_AIS;
    }

    /* Get the logical OR of both normal and abnormal interrupts. */
    int level = !!((gmac->regs[R_NPCM_DMA_STATUS] &
                    gmac->regs[R_NPCM_DMA_INTR_ENA] &
                    (NPCM_DMA_STATUS_NIS | NPCM_DMA_STATUS_AIS)));

    if (gmac->s32k3_mode) {
        uint32_t tx_normal = EQOS_DMA_STATUS_TI | EQOS_DMA_STATUS_TBU;
        uint32_t rx_normal = EQOS_DMA_STATUS_RI | EQOS_DMA_STATUS_ERI;
        uint32_t tx_abnormal = EQOS_DMA_STATUS_TPS | EQOS_DMA_STATUS_ETI;
        uint32_t rx_abnormal = EQOS_DMA_STATUS_RBU |
                               EQOS_DMA_STATUS_RPS |
                               EQOS_DMA_STATUS_RWT;

        for (int channel = 0; channel < EQOS_DMA_CHANNEL_COUNT; channel++) {
            uint32_t status_reg =
                EQOS_DMA_CH_REG(channel, STATUS);
            uint32_t enable_reg =
                EQOS_DMA_CH_REG(channel, INTERRUPT_ENABLE);
            uint32_t status = gmac->regs[status_reg];
            uint32_t enable = gmac->regs[enable_reg];
            uint32_t active = status & enable;
            int tx_level;
            int rx_level;

            status &= ~(EQOS_DMA_STATUS_NIS | EQOS_DMA_STATUS_AIS);
            if ((enable & EQOS_DMA_INT_NIE) &&
                (status & enable & EQOS_DMA_STATUS_NORMAL_MASK)) {
                status |= EQOS_DMA_STATUS_NIS;
            }
            if ((enable & EQOS_DMA_INT_AIE) &&
                (status & enable & EQOS_DMA_STATUS_ABNORMAL_MASK)) {
                status |= EQOS_DMA_STATUS_AIS;
            }
            gmac->regs[status_reg] = status;
            level |= !!(status & enable & (EQOS_DMA_STATUS_NIS |
                                           EQOS_DMA_STATUS_AIS));
            tx_level = ((enable & EQOS_DMA_INT_NIE) &&
                        (active & tx_normal)) ||
                       ((enable & EQOS_DMA_INT_AIE) &&
                        (active & tx_abnormal));
            rx_level = ((enable & EQOS_DMA_INT_NIE) &&
                        (active & rx_normal)) ||
                       ((enable & EQOS_DMA_INT_AIE) &&
                        (active & rx_abnormal));
            qemu_set_irq(gmac->tx_irq[channel], tx_level);
            qemu_set_irq(gmac->rx_irq[channel], rx_level);
        }
    }

    /* Set the IRQ */
    trace_npcm_gmac_update_irq(DEVICE(gmac)->canonical_path,
                               gmac->regs[R_NPCM_DMA_STATUS],
                               gmac->regs[R_NPCM_DMA_INTR_ENA],
                               level);
    qemu_set_irq(gmac->irq, level);
    if (!gmac->s32k3_mode) {
        for (int channel = 0; channel < NPCM_GMAC_DMA_CHANNELS; channel++) {
            qemu_set_irq(gmac->tx_irq[channel], 0);
            qemu_set_irq(gmac->rx_irq[channel], 0);
        }
    }
}

static int gmac_read_rx_desc(dma_addr_t addr, struct NPCMGMACRxDesc *desc)
{
    if (dma_memory_read(&address_space_memory, addr, desc,
                        sizeof(*desc), MEMTXATTRS_UNSPECIFIED)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: Failed to read descriptor @ 0x%"
                      HWADDR_PRIx "\n", __func__, addr);
        return -1;
    }
    desc->rdes0 = le32_to_cpu(desc->rdes0);
    desc->rdes1 = le32_to_cpu(desc->rdes1);
    desc->rdes2 = le32_to_cpu(desc->rdes2);
    desc->rdes3 = le32_to_cpu(desc->rdes3);
    return 0;
}

static int gmac_write_rx_desc(dma_addr_t addr, struct NPCMGMACRxDesc *desc)
{
    struct NPCMGMACRxDesc le_desc;
    le_desc.rdes0 = cpu_to_le32(desc->rdes0);
    le_desc.rdes1 = cpu_to_le32(desc->rdes1);
    le_desc.rdes2 = cpu_to_le32(desc->rdes2);
    le_desc.rdes3 = cpu_to_le32(desc->rdes3);
    if (dma_memory_write(&address_space_memory, addr, &le_desc,
                        sizeof(le_desc), MEMTXATTRS_UNSPECIFIED)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: Failed to write descriptor @ 0x%"
                      HWADDR_PRIx "\n", __func__, addr);
        return -1;
    }
    return 0;
}

static int gmac_read_tx_desc(dma_addr_t addr, struct NPCMGMACTxDesc *desc)
{
    if (dma_memory_read(&address_space_memory, addr, desc,
                        sizeof(*desc), MEMTXATTRS_UNSPECIFIED)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: Failed to read descriptor @ 0x%"
                      HWADDR_PRIx "\n", __func__, addr);
        return -1;
    }
    desc->tdes0 = le32_to_cpu(desc->tdes0);
    desc->tdes1 = le32_to_cpu(desc->tdes1);
    desc->tdes2 = le32_to_cpu(desc->tdes2);
    desc->tdes3 = le32_to_cpu(desc->tdes3);
    return 0;
}

static int gmac_write_tx_desc(dma_addr_t addr, struct NPCMGMACTxDesc *desc)
{
    struct NPCMGMACTxDesc le_desc;
    le_desc.tdes0 = cpu_to_le32(desc->tdes0);
    le_desc.tdes1 = cpu_to_le32(desc->tdes1);
    le_desc.tdes2 = cpu_to_le32(desc->tdes2);
    le_desc.tdes3 = cpu_to_le32(desc->tdes3);
    if (dma_memory_write(&address_space_memory, addr, &le_desc,
                        sizeof(le_desc), MEMTXATTRS_UNSPECIFIED)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: Failed to write descriptor @ 0x%"
                      HWADDR_PRIx "\n", __func__, addr);
        return -1;
    }
    return 0;
}

static int gmac_rx_transfer_frame_to_buffer(uint32_t rx_buf_len,
                                            uint32_t *left_frame,
                                            uint32_t rx_buf_addr,
                                            bool *eof_transferred,
                                            const uint8_t **frame_ptr,
                                            uint16_t *transferred)
{
    uint32_t to_transfer;
    /*
     * Check that buffer is bigger than the frame being transfered
     * If bigger then transfer only whats left of frame
     * Else, fill frame with all the content possible
     */
    if (rx_buf_len >= *left_frame) {
        to_transfer = *left_frame;
        *eof_transferred = true;
    } else {
        to_transfer = rx_buf_len;
    }

    /* write frame part to memory */
    if (dma_memory_write(&address_space_memory, (uint64_t) rx_buf_addr,
                         *frame_ptr, to_transfer, MEMTXATTRS_UNSPECIFIED)) {
        return -1;
    }

    /* update frame pointer and size of whats left of frame */
    *frame_ptr += to_transfer;
    *left_frame -= to_transfer;
    *transferred += to_transfer;

    return 0;
}

static uint32_t gmac_crc32_hash(const uint8_t *addr)
{
    uint32_t crc = 0xffffffffu;

    for (int i = 0; i < ETH_ALEN; i++) {
        crc ^= addr[i];
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xedb88320u;
            } else {
                crc >>= 1;
            }
        }
    }

    return ~crc;
}

static bool gmac_hash_bit_match(NPCMGMACState *gmac, const uint8_t *addr)
{
    uint32_t hash = gmac_crc32_hash(addr);
    uint32_t bit;
    uint32_t reg;

    if (gmac->s32k3_mode) {
        bit = (revbit32(hash) >> 24) & 0xff;
        reg = gmac->regs[R_EQOS_MAC_HASH_TABLE0 + (bit >> 5)];
    } else {
        bit = hash & 0x3f;
        reg = bit < 32 ? gmac->regs[R_NPCM_GMAC_HASH_LOW]
                       : gmac->regs[R_NPCM_GMAC_HASH_HIGH];
    }

    return (reg >> (bit & 31)) & 1;
}

static bool gmac_eqos_addr_in_slots(NPCMGMACState *gmac, const uint8_t *addr,
                                    unsigned first_slot)
{
    for (unsigned slot = first_slot; slot < 3; slot++) {
        uint32_t hi_reg = R_EQOS_MAC_ADDR0_HI + slot * 2;
        uint32_t hi = gmac->regs[hi_reg];
        uint32_t lo = gmac->regs[hi_reg + 1];
        uint8_t mac[ETH_ALEN] = {
            lo, lo >> 8, lo >> 16, lo >> 24, hi, hi >> 8,
        };

        if ((hi & BIT(31)) && memcmp(addr, mac, ETH_ALEN) == 0) {
            return true;
        }
    }

    return false;
}

static bool gmac_addr_in_slots(NPCMGMACState *gmac, const uint8_t *addr)
{
    if (gmac->s32k3_mode) {
        return gmac_eqos_addr_in_slots(gmac, addr, 0);
    }

    for (int slot = 0; slot < 4; slot++) {
        uint32_t hi, lo;
        uint8_t mac[ETH_ALEN];

        switch (slot) {
        case 0:
            hi = gmac->regs[R_NPCM_GMAC_MAC0_ADDR_HI];
            lo = gmac->regs[R_NPCM_GMAC_MAC0_ADDR_LO];
            break;
        case 1:
            hi = gmac->regs[R_NPCM_GMAC_MAC1_ADDR_HI];
            lo = gmac->regs[R_NPCM_GMAC_MAC1_ADDR_LO];
            break;
        case 2:
            hi = gmac->regs[R_NPCM_GMAC_MAC2_ADDR_HI];
            lo = gmac->regs[R_NPCM_GMAC_MAC2_ADDR_LO];
            break;
        default:
            hi = gmac->regs[R_NPCM_GMAC_MAC3_ADDR_HI];
            lo = gmac->regs[R_NPCM_GMAC_MAC3_ADDR_LO];
            break;
        }

        if (hi == 0xffff && lo == 0xffffffff) {
            continue;
        }

        mac[0] = hi >> 8;
        mac[1] = hi & 0xff;
        mac[2] = lo >> 24;
        mac[3] = lo >> 16;
        mac[4] = lo >> 8;
        mac[5] = lo;

        if (memcmp(addr, mac, ETH_ALEN) == 0) {
            return true;
        }
    }

    return false;
}

static uint16_t gmac_eqos_checksum_no_pseudo(const uint8_t *data, size_t len)
{
    uint32_t sum = 0;
    while (len > 1) {
        sum += ((uint16_t)data[0] << 8) | data[1];
        data += 2;
        len -= 2;
    }
    if (len) sum += (uint16_t)data[0] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return ~sum;
}

static void gmac_eqos_tx_no_pseudo_checksum(GByteArray *packet)
{
    uint8_t *data = packet->data;
    size_t l2 = (data[12] == 0x81 && data[13] == 0) ||
                (data[12] == 0x88 && data[13] == 0) ? 18 : 14;
    size_t ihl = (data[l2] & 0xf) * 4;
    size_t transport = l2 + ihl;
    uint16_t ip_len = ((uint16_t)data[l2 + 2] << 8) | data[l2 + 3];
    size_t length = ip_len - ihl;
    if (transport + length > packet->len || length < 8) return;
    data[transport + 2] = data[transport + 3] = 0;
    uint16_t checksum = gmac_eqos_checksum_no_pseudo(data + transport, length);
    data[transport + 2] = checksum >> 8;
    data[transport + 3] = checksum;
}

static void gmac_eqos_tx_vlan(NPCMGMACState *gmac, GByteArray *packet,
                               uint32_t tdes2)
{
    uint32_t incl = gmac->regs[R_EQOS_MAC_VLAN_INCL];
    uint32_t mode = extract32(tdes2, EQOS_RDES2_VTIR_SHIFT, 2);
    uint16_t tag;
    uint8_t type[2];
    size_t pos = ETH_ALEN * 2;

    if (!mode || packet->len < pos) {
        return;
    }
    if (incl & BIT(20)) {
        tag = tdes2 >> 16;
    } else {
        tag = incl & 0xffff;
    }
    type[0] = (incl & BIT(19)) ? 0x88 : 0x81;
    type[1] = (incl & BIT(19)) ? 0xa8 : 0x00;
    if (mode == 1) {
        if (packet->len >= pos + 4 &&
            (((packet->data[pos] << 8) | packet->data[pos + 1]) == 0x8100 ||
             ((packet->data[pos] << 8) | packet->data[pos + 1]) == 0x88a8)) {
            g_byte_array_remove_range(packet, pos, 4);
        }
    } else if (mode == 2) {
        g_byte_array_set_size(packet, packet->len + 4);
        memmove(packet->data + pos + 4, packet->data + pos,
                packet->len - pos - 4);
        memcpy(packet->data + pos, type, 2);
        packet->data[pos + 2] = tag >> 8;
        packet->data[pos + 3] = tag;
    } else if (mode == 3 && packet->len >= pos + 4 &&
               (((packet->data[pos] << 8) | packet->data[pos + 1]) == 0x8100 ||
                ((packet->data[pos] << 8) | packet->data[pos + 1]) == 0x88a8)) {
        memcpy(packet->data + pos, type, 2);
        packet->data[pos + 2] = tag >> 8;
        packet->data[pos + 3] = tag;
    }
}

static uint32_t gmac_vlan_hash(const uint8_t *tag)
{
    uint32_t crc = 0xffffffffu;
    for (unsigned i = 0; i < 2; i++) {
        crc ^= tag[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
        }
    }
    return ~crc;
}

static uint32_t gmac_eqos_rx_checksum(NPCMGMACState *gmac,
                                        const uint8_t *frame, size_t len,
                                        bool *bad)
{
    uint32_t status = 0;
    size_t ipoff = ETH_HLEN;

    *bad = false;
    if (!(gmac->regs[R_NPCM_GMAC_MAC_CONFIG] & BIT(27)) || len < ipoff + 20) {
        return status;
    }
    if ((frame[12] << 8 | frame[13]) != ETH_P_IP) {
        if ((frame[12] << 8 | frame[13]) == ETH_P_IPV6 && len >= ipoff + 40) {
            status |= EQOS_RDES1_IPV6;
        }
        return status;
    }
    status |= EQOS_RDES1_IPV4;
    unsigned ihl = (frame[ipoff] & 0xf) * 4;
    if ((frame[ipoff] >> 4) != 4 || ihl < 20 || len < ipoff + ihl) {
        return status | EQOS_RDES1_IPHE;
    }
    if (net_checksum_finish(net_checksum_add(ihl, (uint8_t *)frame + ipoff))) {
        status |= EQOS_RDES1_IPHE;
        *bad = true;
    }
    unsigned proto = frame[ipoff + 9];
    size_t l4 = ipoff + ihl;
    if ((proto == IPPROTO_TCP || proto == IPPROTO_UDP || proto == IPPROTO_ICMP) &&
        len >= l4 + 8) {
        size_t plen = ((frame[ipoff + 2] << 8) | frame[ipoff + 3]) - ihl;
        if (plen <= len - l4 && proto != IPPROTO_ICMP) {
            uint32_t sum = net_checksum_add(4, (uint8_t *)frame + ipoff + 12);
            sum += net_checksum_add(plen, (uint8_t *)frame + l4);
            if (net_checksum_finish(sum)) {
                status |= EQOS_RDES1_IPCE;
                *bad = true;
            }
        }
        status |= (proto == IPPROTO_TCP) ? 1 : (proto == IPPROTO_UDP) ? 2 : 3;
    }
    return status;
}

static bool gmac_vlan_allowed(NPCMGMACState *gmac, const uint8_t *frame,
                              size_t len)
{
    uint32_t ctrl = gmac->regs[R_EQOS_MAC_VLAN_TAG_CTRL];
    uint16_t tag;
    bool tagged;
    bool matched = true;

    if (!gmac->s32k3_mode || len < ETH_HLEN + 4) {
        return true;
    }
    tagged = ((frame[12] << 8) | frame[13]) == 0x8100 ||
             ((frame[12] << 8) | frame[13]) == 0x88a8;
    if (!tagged || !(ctrl & (EQOS_VLAN_ERIVLT | EQOS_VLAN_VTHM)) ) {
        return true;
    }
    tag = (frame[14] << 8) | frame[15];
    if (ctrl & EQOS_VLAN_VTHM) {
        uint32_t hash = gmac_vlan_hash(frame + 14) >> 28;
        matched = !!(gmac->regs[R_EQOS_MAC_VLAN_HASH_TABLE] & BIT(hash));
    } else {
        matched = (tag & 0xfff) == (gmac->regs[R_EQOS_MAC_VLAN_TAG_FILTER0] & 0xfff);
    }
    return ctrl & EQOS_VLAN_VTIM ? !matched : matched;
}

static bool gmac_rx_frame_allowed(NPCMGMACState *gmac, const uint8_t *frame,
                                 size_t len)
{
    uint32_t frame_filter;
    const uint8_t *dest;
    bool is_broadcast;
    bool is_multicast;

    if (len < ETH_ALEN) {
        return false;
    }

    if (!gmac_vlan_allowed(gmac, frame, len)) {
        return false;
    }

    frame_filter = gmac->s32k3_mode ?
        gmac->regs[R_EQOS_MAC_PACKET_FILTER] :
        gmac->regs[R_NPCM_GMAC_FRAME_FILTER];
    dest = frame;
    is_broadcast = memcmp(dest, (const uint8_t[ETH_ALEN]){ 0xff, 0xff, 0xff,
                                                           0xff, 0xff, 0xff },
                          ETH_ALEN) == 0;
    is_multicast = dest[0] & 1;

    if (gmac->s32k3_mode && is_broadcast &&
        (frame_filter & NPCM_GMAC_FRAME_FILTER_DBF_MASK)) {
        return false;
    }

    if (frame_filter & NPCM_GMAC_FRAME_FILTER_PR_MASK) {
        return true;
    }

    if (is_broadcast) {
        return gmac->s32k3_mode ?
            !(frame_filter & NPCM_GMAC_FRAME_FILTER_DBF_MASK) :
            !!(frame_filter & NPCM_GMAC_FRAME_FILTER_DBF_MASK);
    }

    if (gmac->s32k3_mode) {
        bool matched;

        if (frame_filter & NPCM_GMAC_FRAME_FILTER_REC_ALL_MASK) {
            return true;
        }

        if (is_multicast) {
            if (frame_filter & NPCM_GMAC_FRAME_FILTER_PM_MASK) {
                return true;
            }
            if (frame_filter & NPCM_GMAC_FRAME_FILTER_HMC_MASK) {
                matched = gmac_hash_bit_match(gmac, dest);
                if (frame_filter & NPCM_GMAC_FRAME_FILTER_HPF_MASK) {
                    matched |= gmac_eqos_addr_in_slots(gmac, dest, 1);
                }
            } else {
                matched = gmac_eqos_addr_in_slots(gmac, dest, 1);
            }
        } else {
            if (frame_filter & NPCM_GMAC_FRAME_FILTER_HUC_MASK) {
                matched = gmac_hash_bit_match(gmac, dest);
                if (frame_filter & NPCM_GMAC_FRAME_FILTER_HPF_MASK) {
                    matched |= gmac_eqos_addr_in_slots(gmac, dest, 0);
                }
            } else {
                matched = gmac_eqos_addr_in_slots(gmac, dest, 0);
            }
        }

        if (frame_filter & NPCM_GMAC_FRAME_FILTER_DAIF_MASK) {
            return !matched;
        }
        return matched;
    }

    if (gmac_addr_in_slots(gmac, dest)) {
        return true;
    }

    if (is_multicast) {
        if (frame_filter & NPCM_GMAC_FRAME_FILTER_PM_MASK) {
            return true;
        }
        if (frame_filter & NPCM_GMAC_FRAME_FILTER_HMC_MASK) {
            return gmac_hash_bit_match(gmac, dest);
        }
        return false;
    }

    if (frame_filter & NPCM_GMAC_FRAME_FILTER_HUC_MASK) {
        return gmac_hash_bit_match(gmac, dest);
    }

    return false;
}

static uint64_t gmac_ptp_time_ns(NPCMGMACState *gmac)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
           gmac->ptp_time_offset_ns;
}

static void gmac_set_ptp_time_regs(NPCMGMACState *gmac)
{
    uint64_t ns = gmac_ptp_time_ns(gmac);
    uint64_t sec = ns / 1000000000ULL;
    uint32_t subsec = ns % 1000000000ULL;

    gmac->regs[R_NPCM_GMAC_PTP_STSR] = sec;
    gmac->regs[R_NPCM_GMAC_PTP_STNSR] = subsec;
    gmac->regs[R_NPCM_GMAC_PTP_STSUR] = sec;
    gmac->regs[R_NPCM_GMAC_PTP_STNSUR] = subsec;
    gmac->regs[R_NPCM_GMAC_PTP_TTSR] = sec;
}

static void gmac_set_ptp_time(NPCMGMACState *gmac, uint32_t sec,
                              uint32_t nsec)
{
    uint64_t requested = (uint64_t)sec * 1000000000ULL + nsec;
    uint64_t current = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    gmac->ptp_time_offset_ns = (int64_t)requested - (int64_t)current;
    gmac_set_ptp_time_regs(gmac);
}

static void gmac_dma_set_state(NPCMGMACState *gmac, int shift, uint32_t state)
{
    gmac->regs[R_NPCM_DMA_STATUS] = deposit32(gmac->regs[R_NPCM_DMA_STATUS],
        shift, 3, state);
}

static void gmac_send_packet(NPCMGMACState *gmac, const uint8_t *buf,
                             size_t len)
{
    uint32_t loopback = gmac->s32k3_mode ? BIT(12) :
                        NPCM_GMAC_MAC_CONFIG_LOOPBACK;

    if (gmac->regs[R_NPCM_GMAC_MAC_CONFIG] & loopback) {
        qemu_receive_packet(qemu_get_queue(gmac->nic), buf, len);
    } else {
        qemu_send_packet(qemu_get_queue(gmac->nic), buf, len);
    }
}

static ssize_t gmac_receive(NetClientState *nc, const uint8_t *buf, size_t len)
{
    /*
     * Comments have steps that relate to the
     * receiving process steps in pg 386
     */
    NPCMGMACState *gmac = NPCM_GMAC(qemu_get_nic_opaque(nc));
    uint32_t left_frame = len;
    const uint8_t *frame_ptr = buf;
    uint32_t desc_addr;
    uint32_t rx_buf_len, rx_buf_addr;
    struct NPCMGMACRxDesc rx_desc;
    uint16_t transferred = 0;
    unsigned rx_channel = 0;
    bool eof_transferred = false;

    trace_npcm_gmac_packet_receive(DEVICE(gmac)->canonical_path, len);
    if (!gmac_can_receive(nc)) {
        qemu_log_mask(LOG_GUEST_ERROR, "GMAC Currently is not able for Rx");
        return -1;
    }
    if (gmac->s32k3_mode) {
        rx_channel = eqos_rx_dma_channel(gmac, buf, len);
        if (!(gmac->regs[EQOS_DMA_CH_REG(rx_channel, RX_CONTROL)] &
              EQOS_DMA_CH0_RX_CONTROL_SR)) {
            return len;
        }
        goto eqos_receive;
    }
    if (!gmac->regs[R_NPCM_DMA_HOST_RX_DESC]) {
        gmac->regs[R_NPCM_DMA_HOST_RX_DESC] =
            NPCM_DMA_HOST_RX_DESC_MASK(gmac->regs[R_NPCM_DMA_RX_BASE_ADDR]);
    }
    desc_addr = NPCM_DMA_HOST_RX_DESC_MASK(gmac->regs[R_NPCM_DMA_HOST_RX_DESC]);

    /* step 1 */
    gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
        NPCM_DMA_STATUS_RX_RUNNING_FETCHING_STATE);
    trace_npcm_gmac_packet_desc_read(DEVICE(gmac)->canonical_path, desc_addr);
    if (gmac_read_rx_desc(desc_addr, &rx_desc)) {
        qemu_log_mask(LOG_GUEST_ERROR, "RX Descriptor @ 0x%x cant be read\n",
                      desc_addr);
        gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
            NPCM_DMA_STATUS_RX_SUSPENDED_STATE);
        return -1;
    }

    /* step 2 */
    if (!(rx_desc.rdes0 & RX_DESC_RDES0_OWN)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "RX Descriptor @ 0x%x is owned by software\n",
                      desc_addr);
        gmac->regs[R_NPCM_DMA_STATUS] |= NPCM_DMA_STATUS_RU;
        gmac->regs[R_NPCM_DMA_STATUS] |= NPCM_DMA_STATUS_RI;
        gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
            NPCM_DMA_STATUS_RX_SUSPENDED_STATE);
        gmac_update_irq(gmac);
        return len;
    }
    /* step 3 */
    if (!gmac_rx_frame_allowed(gmac, buf, len)) {
        /* Filtering happens before descriptor ownership is consumed. */
        gmac->regs[R_NPCM_DMA_MISSED_FRAME_CTR]++;
        return len;
    }

    trace_npcm_gmac_debug_desc_data(DEVICE(gmac)->canonical_path, &rx_desc,
                                    rx_desc.rdes0, rx_desc.rdes1, rx_desc.rdes2,
                                    rx_desc.rdes3);
    /* Clear rdes0 for the incoming descriptor and set FS in first descriptor.*/
    rx_desc.rdes0 = RX_DESC_RDES0_FIRST_DESC_MASK;

    gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
        NPCM_DMA_STATUS_RX_RUNNING_TRANSFERRING_STATE);

    /* Pad the frame with FCS as the kernel driver will strip it away. */
    left_frame += ETH_FCS_LEN;

    /* repeat while we still have frame to transfer to memory */
    while (!eof_transferred) {
        /* Return descriptor no matter what happens */
        rx_desc.rdes0 &= ~RX_DESC_RDES0_OWN;
        /* Set the frame to be an IPv4/IPv6 frame. */
        rx_desc.rdes0 |= RX_DESC_RDES0_FRM_TYPE_MASK;

        /* step 4 */
        rx_buf_len = RX_DESC_RDES1_BFFR1_SZ_MASK(rx_desc.rdes1);
        rx_buf_addr = rx_desc.rdes2;
        gmac->regs[R_NPCM_DMA_CUR_RX_BUF_ADDR] = rx_buf_addr;
        gmac_rx_transfer_frame_to_buffer(rx_buf_len, &left_frame, rx_buf_addr,
                                         &eof_transferred, &frame_ptr,
                                         &transferred);

        trace_npcm_gmac_packet_receiving_buffer(DEVICE(gmac)->canonical_path,
                                                rx_buf_len, rx_buf_addr);
        /* if we still have frame left and the second buffer is not chained */
         if (!(rx_desc.rdes1 & RX_DESC_RDES1_SEC_ADDR_CHND_MASK) && \
              !eof_transferred) {
            /* repeat process from above on buffer 2 */
            rx_buf_len = RX_DESC_RDES1_BFFR2_SZ_MASK(rx_desc.rdes1);
            rx_buf_addr = rx_desc.rdes3;
            gmac->regs[R_NPCM_DMA_CUR_RX_BUF_ADDR] = rx_buf_addr;
            gmac_rx_transfer_frame_to_buffer(rx_buf_len, &left_frame,
                                             rx_buf_addr, &eof_transferred,
                                             &frame_ptr, &transferred);
            trace_npcm_gmac_packet_receiving_buffer( \
                                                DEVICE(gmac)->canonical_path,
                                                rx_buf_len, rx_buf_addr);
        }
        /* update address for descriptor */
        gmac->regs[R_NPCM_DMA_HOST_RX_DESC] = rx_buf_addr;
        /* Return descriptor */
        rx_desc.rdes0 &= ~RX_DESC_RDES0_OWN;
        /* Update frame length transferred */
        rx_desc.rdes0 |= ((uint32_t)transferred)
            << RX_DESC_RDES0_FRAME_LEN_SHIFT;
        trace_npcm_gmac_debug_desc_data(DEVICE(gmac)->canonical_path, &rx_desc,
                                        rx_desc.rdes0, rx_desc.rdes1,
                                        rx_desc.rdes2, rx_desc.rdes3);

        /* step 5 */
        gmac_write_rx_desc(desc_addr, &rx_desc);
        trace_npcm_gmac_debug_desc_data(DEVICE(gmac)->canonical_path,
                                        &rx_desc, rx_desc.rdes0,
                                        rx_desc.rdes1, rx_desc.rdes2,
                                        rx_desc.rdes3);
        /* read new descriptor into rx_desc if needed*/
        if (!eof_transferred) {
            /* Get next descriptor address (chained or sequential) */
            if (rx_desc.rdes1 & RX_DESC_RDES1_RC_END_RING_MASK) {
                desc_addr = gmac->regs[R_NPCM_DMA_RX_BASE_ADDR];
            } else if (rx_desc.rdes1 & RX_DESC_RDES1_SEC_ADDR_CHND_MASK) {
                desc_addr = rx_desc.rdes3;
            } else {
                desc_addr += sizeof(rx_desc);
            }
            trace_npcm_gmac_packet_desc_read(DEVICE(gmac)->canonical_path,
                                             desc_addr);
            if (gmac_read_rx_desc(desc_addr, &rx_desc)) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "RX Descriptor @ 0x%x cant be read\n",
                              desc_addr);
                gmac->regs[R_NPCM_DMA_STATUS] |= NPCM_DMA_STATUS_RU;
                gmac_update_irq(gmac);
                return len;
            }

            /* step 6 */
            if (!(rx_desc.rdes0 & RX_DESC_RDES0_OWN)) {
                if (!(gmac->regs[R_NPCM_DMA_CONTROL] & \
                     NPCM_DMA_CONTROL_FLUSH_MASK)) {
                    rx_desc.rdes0 |= RX_DESC_RDES0_DESC_ERR_MASK;
                }
                eof_transferred = true;
            }
            /* Clear rdes0 for the incoming descriptor */
            rx_desc.rdes0 = 0;
        }
    }
    gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
        NPCM_DMA_STATUS_RX_RUNNING_CLOSING_STATE);

    rx_desc.rdes0 |= RX_DESC_RDES0_LAST_DESC_MASK;
    if (!(rx_desc.rdes1 & RX_DESC_RDES1_DIS_INTR_COMP_MASK)) {
        gmac->regs[R_NPCM_DMA_STATUS] |= NPCM_DMA_STATUS_RI;
        gmac_update_irq(gmac);
    }
    trace_npcm_gmac_debug_desc_data(DEVICE(gmac)->canonical_path, &rx_desc,
                                    rx_desc.rdes0, rx_desc.rdes1, rx_desc.rdes2,
                                    rx_desc.rdes3);

    /* step 8 */
    gmac->regs[R_NPCM_DMA_CONTROL] |= NPCM_DMA_CONTROL_FLUSH_MASK;

    /* step 9 */
    trace_npcm_gmac_packet_received(DEVICE(gmac)->canonical_path, left_frame);
    gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
        NPCM_DMA_STATUS_RX_RUNNING_WAITING_STATE);
    gmac_write_rx_desc(desc_addr, &rx_desc);

    /* Get next descriptor address (chained or sequential) */
    if (rx_desc.rdes1 & RX_DESC_RDES1_RC_END_RING_MASK) {
        desc_addr = gmac->regs[R_NPCM_DMA_RX_BASE_ADDR];
    } else if (rx_desc.rdes1 & RX_DESC_RDES1_SEC_ADDR_CHND_MASK) {
        desc_addr = rx_desc.rdes3;
    } else {
        desc_addr += sizeof(rx_desc);
    }
    gmac->regs[R_NPCM_DMA_HOST_RX_DESC] = desc_addr;
    return len;

eqos_receive:
    {
        uint32_t list =
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, RXDESC_LIST_ADDRESS)];
        uint32_t tail =
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, RXDESC_TAIL_POINTER)];
        uint32_t current =
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, CURRENT_APP_RXDESC)];
        uint32_t ring_count =
            (gmac->regs[EQOS_DMA_CH_REG(rx_channel, RX_CONTROL2)] &
             0x3ff) + 1;
        uint32_t dsl =
            (gmac->regs[EQOS_DMA_CH_REG(rx_channel, CONTROL)] >>
             EQOS_DMA_CH0_CONTROL_DSL_SHIFT) &
            EQOS_DMA_CH0_CONTROL_DSL_MASK;
        uint32_t stride = sizeof(struct NPCMGMACRxDesc) +
                          dsl * EQOS_DMA_BUS_WIDTH_BYTES;
        uint64_t ring_end = (uint64_t)list + (uint64_t)ring_count * stride;
        uint32_t rx_control =
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, RX_CONTROL)];
        uint32_t rx_control2 =
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, RX_CONTROL2)];
        uint32_t rx_buffer_size =
            extract32(rx_control, 4, 11) * EQOS_DMA_BUS_WIDTH_BYTES;
        uint32_t buffer1_size =
            extract32(rx_control2, 17, 7);
        uint32_t buffer2_size = rx_buffer_size;
        g_autofree uint8_t *rx_frame = g_malloc(len + ETH_FCS_LEN);
        uint32_t fcs;
        size_t input_len = len;
        g_autofree uint8_t *input_frame = NULL;
        const uint8_t *input = buf;
        uint32_t vlan_ctrl = gmac->regs[R_EQOS_MAC_VLAN_TAG_CTRL];
        uint16_t rx_outer_vlan = 0;
        bool rx_vlan = input_len >= ETH_HLEN + 4 &&
            (((buf[12] << 8) | buf[13]) == 0x8100 ||
             ((buf[12] << 8) | buf[13]) == 0x88a8);
        size_t frame_length;
        size_t remaining;
        size_t frame_offset = 0;
        bool first_descriptor = true;
        bool interrupt_on_completion = false;
        bool unavailable = false;

        if (!buffer1_size) {
            buffer1_size = rx_buffer_size;
        }
        if (!current) {
            current = list;
        }

        if (!list || !tail || !ring_count || ring_end > UINT32_MAX ||
            !stride || current < list || current > ring_end ||
            (current != ring_end && (current - list) % stride) ||
            tail < list || tail > ring_end || (tail - list) % stride) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "%s: invalid EQOS RX descriptor ring\n",
                          DEVICE(gmac)->canonical_path);
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, STATUS)] |=
                EQOS_DMA_STATUS_FBE;
            gmac_update_irq(gmac);
            return len;
        }

        if (!gmac_rx_frame_allowed(gmac, buf, len)) {
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, MISSED_FRAME_CNT)]++;
            return len;
        }

        if (rx_vlan) {
            rx_outer_vlan = (buf[14] << 8) | buf[15];
        }
        if ((vlan_ctrl >> EQOS_VLAN_EVLS_SHIFT & 3) == 3 && rx_vlan) {
            input_frame = g_malloc(input_len - 4);
            memcpy(input_frame, buf, 12);
            memcpy(input_frame + 12, buf + 16, input_len - 16);
            input = input_frame;
            input_len -= 4;
        }
        frame_length = input_len + ETH_FCS_LEN;
        fcs = cpu_to_le32(~net_crc32_le(input, input_len));
        remaining = frame_length;
        memcpy(rx_frame, input, input_len);
        memcpy(rx_frame + input_len, &fcs, ETH_FCS_LEN);
        if (gmac->s32k3_mode) {
            gmac->eqos_rx_packets_count_good_bad++;
        }

        while (remaining) {
            struct NPCMGMACRxDesc desc;
            desc_addr = current;
            uint32_t original_rdes3;
            uint32_t desc_capacity = 0;
            size_t copied = 0;
            bool buffer1_valid;
            bool buffer2_valid;
            uint64_t buffer1_addr;

            if (current == ring_end && tail != ring_end) {
                current = list;
                desc_addr = current;
            }
            if (current == tail) {
                unavailable = true;
                break;
            }
            if (gmac_read_rx_desc(desc_addr, &desc)) {
                gmac->regs[EQOS_DMA_CH_REG(rx_channel, STATUS)] |=
                    EQOS_DMA_STATUS_FBE;
                gmac_update_irq(gmac);
                return len;
            }
            if (!(desc.rdes3 & EQOS_RDES3_OWN)) {
                unavailable = true;
                break;
            }

            original_rdes3 = desc.rdes3;
            buffer1_valid = original_rdes3 & EQOS_RDES3_BUF1V;
            buffer2_valid = original_rdes3 & EQOS_RDES3_BUF2V;
            buffer1_addr = ((uint64_t)desc.rdes1 << 32) | desc.rdes0;
            interrupt_on_completion |= original_rdes3 & EQOS_RDES3_IOC;

            if (buffer1_valid && buffer1_size && buffer1_addr) {
                copied = MIN(remaining, buffer1_size);
                if (dma_memory_write(&address_space_memory, buffer1_addr,
                                     rx_frame + frame_offset, copied,
                                     MEMTXATTRS_UNSPECIFIED)) {
                    qemu_log_mask(LOG_GUEST_ERROR,
                                  "%s: failed EQOS RX buffer write @ 0x%"
                                  PRIx64 "\n",
                                  DEVICE(gmac)->canonical_path, buffer1_addr);
                    gmac->regs[EQOS_DMA_CH_REG(rx_channel, STATUS)] |=
                        EQOS_DMA_STATUS_FBE;
                    gmac_update_irq(gmac);
                    return len;
                }
                desc_capacity += buffer1_size;
            }

            if (buffer2_valid && buffer2_size && desc.rdes2 &&
                copied < remaining) {
                size_t buffer2_copy = MIN(remaining - copied,
                                          buffer2_size);

                if (desc.rdes2 &&
                    dma_memory_write(&address_space_memory, desc.rdes2,
                                     rx_frame + frame_offset + copied,
                                     buffer2_copy,
                                     MEMTXATTRS_UNSPECIFIED)) {
                    qemu_log_mask(LOG_GUEST_ERROR,
                                  "%s: failed EQOS RX buffer write @ 0x%x\n",
                                  DEVICE(gmac)->canonical_path, desc.rdes2);
                    gmac->regs[EQOS_DMA_CH_REG(rx_channel, STATUS)] |=
                        EQOS_DMA_STATUS_FBE;
                    gmac_update_irq(gmac);
                    return len;
                }
                copied += buffer2_copy;
                desc_capacity += buffer2_size;
            }

            if (!desc_capacity) {
                desc.rdes0 = 0;
                desc.rdes1 = 0;
                desc.rdes2 = 0;
                desc.rdes3 = first_descriptor ? EQOS_RDES3_FD : 0;
                if (gmac_write_rx_desc(desc_addr, &desc)) {
                    gmac->regs[EQOS_DMA_CH_REG(rx_channel, STATUS)] |=
                        EQOS_DMA_STATUS_FBE;
                    gmac_update_irq(gmac);
                    return len;
                }
                first_descriptor = false;
                current = desc_addr + stride;
                continue;
            }

            frame_offset += copied;
            remaining -= copied;
            desc.rdes0 = 0;
            desc.rdes1 = 0;
            desc.rdes2 = 0;
            desc.rdes3 = first_descriptor ? EQOS_RDES3_FD : 0;
            if (!remaining) {
                bool checksum_bad;
                uint32_t checksum_status = gmac_eqos_rx_checksum(gmac, input,
                                                                   input_len,
                                                                   &checksum_bad);
                desc.rdes1 = checksum_status;
                if (checksum_bad && !(gmac->regs[R_NPCM_GMAC_MAC_CONFIG] & BIT(6))) {
                    desc.rdes3 |= EQOS_RDES3_ES;
                }
                desc.rdes3 |= EQOS_RDES3_LD |
                              (frame_length &
                               EQOS_RDES3_PACKET_LEN_MASK);
                if (rx_vlan && (vlan_ctrl & EQOS_VLAN_EVLRXS)) {
                    desc.rdes0 = rx_outer_vlan;
                    desc.rdes3 |= EQOS_RDES3_RS0V;
                }
            }
            if (gmac_write_rx_desc(desc_addr, &desc)) {
                gmac->regs[R_EQOS_DMA_CH0_STATUS] |= EQOS_DMA_STATUS_FBE;
                gmac_update_irq(gmac);
                return len;
            }

            first_descriptor = false;
            current = desc_addr + stride;
        }

        if (unavailable) {
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, STATUS)] |=
                EQOS_DMA_STATUS_RBU;
        }
        gmac->regs[EQOS_DMA_CH_REG(rx_channel, CURRENT_APP_RXDESC)] =
            current;
        if (!remaining && interrupt_on_completion) {
            gmac->regs[EQOS_DMA_CH_REG(rx_channel, STATUS)] |=
            EQOS_DMA_STATUS_RI;
        }
        gmac_update_irq(gmac);
        return len;
    }
}

static int gmac_tx_get_csum(uint32_t tdes1)
{
    uint32_t mask = TX_DESC_TDES1_CHKSM_INS_CTRL_MASK(tdes1);
    int csum = 0;

    if (likely(mask > 0)) {
        csum |= CSUM_IP;
    }
    if (likely(mask > 1)) {
        csum |= CSUM_TCP | CSUM_UDP;
    }

    return csum;
}

static void gmac_try_send_next_packet(NPCMGMACState *gmac)
{
    /*
     * Comments about steps refer to steps for
     * transmitting in page 384 of datasheet
     */
    uint16_t tx_buffer_size = 2048;
    g_autofree uint8_t *tx_send_buffer = g_malloc(tx_buffer_size);
    uint32_t desc_addr;
    struct NPCMGMACTxDesc tx_desc;
    uint32_t tx_buf_addr, tx_buf_len;
    uint32_t prev_buf_size = 0;
    int csum = 0;

    /* steps 1&2 */
    if (!gmac->regs[R_NPCM_DMA_HOST_TX_DESC]) {
        gmac->regs[R_NPCM_DMA_HOST_TX_DESC] =
            NPCM_DMA_HOST_TX_DESC_MASK(gmac->regs[R_NPCM_DMA_TX_BASE_ADDR]);
    }
    desc_addr = gmac->regs[R_NPCM_DMA_HOST_TX_DESC];

    while (true) {
        gmac_dma_set_state(gmac, NPCM_DMA_STATUS_TX_PROCESS_STATE_SHIFT,
            NPCM_DMA_STATUS_TX_RUNNING_FETCHING_STATE);
        if (gmac_read_tx_desc(desc_addr, &tx_desc)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "TX Descriptor @ 0x%x can't be read\n",
                          desc_addr);
            return;
        }
        /* step 3 */

        trace_npcm_gmac_packet_desc_read(DEVICE(gmac)->canonical_path,
            desc_addr);
        trace_npcm_gmac_debug_desc_data(DEVICE(gmac)->canonical_path, &tx_desc,
            tx_desc.tdes0, tx_desc.tdes1, tx_desc.tdes2, tx_desc.tdes3);

        /* 1 = DMA Owned, 0 = Software Owned */
        if (!(tx_desc.tdes0 & TX_DESC_TDES0_OWN)) {
            trace_npcm_gmac_tx_desc_owner(DEVICE(gmac)->canonical_path,
                                          desc_addr);
            gmac->regs[R_NPCM_DMA_STATUS] |= NPCM_DMA_STATUS_TU;
            gmac_dma_set_state(gmac, NPCM_DMA_STATUS_TX_PROCESS_STATE_SHIFT,
                NPCM_DMA_STATUS_TX_SUSPENDED_STATE);
            gmac_update_irq(gmac);
            return;
        }

        gmac_dma_set_state(gmac, NPCM_DMA_STATUS_TX_PROCESS_STATE_SHIFT,
            NPCM_DMA_STATUS_TX_RUNNING_READ_STATE);
        /* Give the descriptor back regardless of what happens. */
        tx_desc.tdes0 &= ~TX_DESC_TDES0_OWN;

        if (tx_desc.tdes1 & TX_DESC_TDES1_FIRST_SEG_MASK) {
            csum = gmac_tx_get_csum(tx_desc.tdes1);
        }

        /* step 4 */
        tx_buf_addr = tx_desc.tdes2;
        gmac->regs[R_NPCM_DMA_CUR_TX_BUF_ADDR] = tx_buf_addr;
        tx_buf_len = TX_DESC_TDES1_BFFR1_SZ_MASK(tx_desc.tdes1);

        if ((prev_buf_size + tx_buf_len) > tx_buffer_size) {
            tx_buffer_size = prev_buf_size + tx_buf_len;
            tx_send_buffer = g_realloc(tx_send_buffer, tx_buffer_size);
        }

        /* step 5 */
        if (dma_memory_read(&address_space_memory, tx_buf_addr,
                            tx_send_buffer + prev_buf_size,
                            tx_buf_len, MEMTXATTRS_UNSPECIFIED)) {
            qemu_log_mask(LOG_GUEST_ERROR, "%s: Failed to read packet @ 0x%x\n",
                        __func__, tx_buf_addr);
            return;
        }
        prev_buf_size += tx_buf_len;

        /* If not chained we'll have a second buffer. */
        if (!(tx_desc.tdes1 & TX_DESC_TDES1_SEC_ADDR_CHND_MASK)) {
            tx_buf_addr = tx_desc.tdes3;
            gmac->regs[R_NPCM_DMA_CUR_TX_BUF_ADDR] = tx_buf_addr;
            tx_buf_len = TX_DESC_TDES1_BFFR2_SZ_MASK(tx_desc.tdes1);

            if ((prev_buf_size + tx_buf_len) > tx_buffer_size) {
                tx_buffer_size = prev_buf_size + tx_buf_len;
                tx_send_buffer = g_realloc(tx_send_buffer, tx_buffer_size);
            }

            if (dma_memory_read(&address_space_memory, tx_buf_addr,
                                tx_send_buffer + prev_buf_size,
                                tx_buf_len, MEMTXATTRS_UNSPECIFIED)) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "%s: Failed to read packet @ 0x%x\n",
                              __func__, tx_buf_addr);
                return;
            }
            prev_buf_size += tx_buf_len;
        }
        if (tx_desc.tdes1 & TX_DESC_TDES1_LAST_SEG_MASK) {
            /*
             * This will truncate the packet at 64K.
             * TODO: find out if this is the correct behaviour.
             */
            uint16_t length = prev_buf_size;
            net_checksum_calculate(tx_send_buffer, length, csum);
            if (gmac->regs[R_NPCM_GMAC_MAC_CONFIG] &
                (NPCM_GMAC_MAC_CONFIG_LOOPBACK | BIT(12))) {
                gmac->eqos_tx_packet_count_good++;
                gmac_send_packet(gmac, tx_send_buffer, length);
                trace_npcm_gmac_packet_received(DEVICE(gmac)->canonical_path,
                                                length);
            } else {
                gmac_send_packet(gmac, tx_send_buffer, length);
            }
            trace_npcm_gmac_packet_sent(DEVICE(gmac)->canonical_path, length);
            prev_buf_size = 0;
        }

        /* step 6 */
        gmac_dma_set_state(gmac, NPCM_DMA_STATUS_TX_PROCESS_STATE_SHIFT,
            NPCM_DMA_STATUS_TX_RUNNING_CLOSING_STATE);
        gmac_write_tx_desc(desc_addr, &tx_desc);
        if (tx_desc.tdes1 & TX_DESC_TDES1_TX_END_RING_MASK) {
            desc_addr = gmac->regs[R_NPCM_DMA_TX_BASE_ADDR];
        } else if (tx_desc.tdes1 & TX_DESC_TDES1_SEC_ADDR_CHND_MASK) {
            desc_addr = tx_desc.tdes3;
        } else {
            desc_addr += sizeof(tx_desc);
        }
        gmac->regs[R_NPCM_DMA_HOST_TX_DESC] = desc_addr;

        /* step 7 */
        if (tx_desc.tdes1 & TX_DESC_TDES1_INTERR_COMP_MASK) {
            gmac->regs[R_NPCM_DMA_STATUS] |= NPCM_DMA_STATUS_TI;
            gmac_update_irq(gmac);
        }
    }
}

static void eqos_try_send_packets(NPCMGMACState *gmac, unsigned channel)
{
    uint32_t list_addr =
        gmac->regs[EQOS_DMA_CH_REG(channel, TXDESC_LIST_ADDRESS)];
    uint32_t tail_addr =
        gmac->regs[EQOS_DMA_CH_REG(channel, TXDESC_TAIL_POINTER)];
    uint32_t desc_addr =
        gmac->regs[gmac->s32k3_mode ?
                   EQOS_DMA_CH_REG(channel, CURRENT_APP_TXDESC) :
                   R_NPCM_EQOS_DMA_CH0_CURRENT_APP_TXDESC];
    uint32_t ring_len =
        (gmac->regs[EQOS_DMA_CH_REG(channel, TXDESC_RING_LENGTH)] &
         0xffff) + 1;
    uint32_t dsl =
        (gmac->regs[EQOS_DMA_CH_REG(channel, CONTROL)] >>
         EQOS_DMA_CH0_CONTROL_DSL_SHIFT) &
        EQOS_DMA_CH0_CONTROL_DSL_MASK;
    uint32_t stride = gmac->s32k3_mode ?
        sizeof(struct NPCMGMACTxDesc) + dsl * EQOS_DMA_BUS_WIDTH_BYTES :
        EQOS_TX_DESC_STRIDE;
    uint64_t ring_end;

    if (gmac->s32k3_mode &&
        !(gmac->regs[R_NPCM_GMAC_MAC_CONFIG] & BIT(1))) {
        return;
    }

    if (!(gmac->regs[EQOS_DMA_CH_REG(channel, TX_CONTROL)] &
          EQOS_DMA_CH0_TX_CONTROL_ST)) {
        return;
    }

    if (!list_addr || !tail_addr || !ring_len) {
        return;
    }

    if (!desc_addr) {
        desc_addr = list_addr;
    }

    ring_end = (uint64_t)list_addr + (uint64_t)ring_len * stride;
    if (gmac->s32k3_mode &&
        (ring_end > UINT32_MAX || tail_addr < list_addr ||
         tail_addr > ring_end || (tail_addr - list_addr) % stride ||
         desc_addr < list_addr || desc_addr > ring_end ||
         (desc_addr != ring_end && (desc_addr - list_addr) % stride))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: invalid EQOS TX descriptor ring\n",
                      DEVICE(gmac)->canonical_path);
        gmac->regs[EQOS_DMA_CH_REG(channel, STATUS)] |= EQOS_DMA_STATUS_FBE;
        gmac_update_irq(gmac);
        return;
    }

    g_autoptr(GByteArray) tx_packet = g_byte_array_new();
    int tx_csum = 0;
    int tx_cic = 0;
    while (desc_addr != tail_addr) {
        if (desc_addr == ring_end && tail_addr != ring_end) {
            desc_addr = list_addr;
        }

        struct NPCMGMACTxDesc desc;
        uint32_t buffer1_length;
        uint64_t buffer1_addr;
        bool tx_length_error = false;

        if (gmac_read_tx_desc(desc_addr, &desc)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "%s: EQOS TX descriptor @ 0x%x can't be read\n",
                          DEVICE(gmac)->canonical_path, desc_addr);
            if (gmac->s32k3_mode) {
                gmac->regs[EQOS_DMA_CH_REG(channel, STATUS)] |=
                    EQOS_DMA_STATUS_FBE;
                gmac_update_irq(gmac);
            }
            return;
        }

        trace_npcm_gmac_packet_desc_read(DEVICE(gmac)->canonical_path,
                                         desc_addr);
        trace_npcm_gmac_debug_desc_data(DEVICE(gmac)->canonical_path, &desc,
                                        desc.tdes0, desc.tdes1,
                                        desc.tdes2, desc.tdes3);

        if (!(desc.tdes3 & EQOS_TDES3_OWN)) {
            break;
        }

        if (desc.tdes3 & EQOS_TDES3_FD) {
            if (tx_packet->len) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "%s: EQOS TX packet ended without LD\n",
                              DEVICE(gmac)->canonical_path);
            }
            g_byte_array_set_size(tx_packet, 0);
            tx_csum = 0;
            if (gmac->s32k3_mode) {
                uint32_t checksum_control =
                    extract32(desc.tdes3, EQOS_TDES3_CIC_SHIFT,
                              EQOS_TDES3_CIC_MASK);

                tx_cic = checksum_control;
                if (checksum_control) {
                    tx_csum |= CSUM_IP;
                }
                if (checksum_control > 1) {
                    tx_csum |= CSUM_TCP | CSUM_UDP;
                }
            }
        }
        buffer1_length = extract32(desc.tdes2, 0, 14);
        buffer1_addr = gmac->s32k3_mode ?
            ((uint64_t)desc.tdes1 << 32) | desc.tdes0 : desc.tdes0;
        if (buffer1_length) {
            g_autofree uint8_t *buffer = g_malloc(buffer1_length);

            if (dma_memory_read(&address_space_memory, buffer1_addr,
                                buffer, buffer1_length,
                                MEMTXATTRS_UNSPECIFIED)) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "%s: Failed to read EQOS buffer @ 0x%"
                              PRIx64 "\n", __func__, buffer1_addr);
                if (gmac->s32k3_mode) {
                    gmac->regs[EQOS_DMA_CH_REG(channel, STATUS)] |=
                        EQOS_DMA_STATUS_FBE;
                    gmac_update_irq(gmac);
                }
                return;
            }
            g_byte_array_append(tx_packet, buffer, buffer1_length);
        }

        if (desc.tdes3 & EQOS_TDES3_LD) {
            uint32_t frame_length = desc.tdes3 & EQOS_TDES3_FL_MASK;

            if (frame_length != tx_packet->len) {
                tx_length_error = true;
                qemu_log_mask(LOG_GUEST_ERROR,
                              "%s: EQOS TX frame length (%u) does not match "
                              "buffer length (%u)\n",
                              DEVICE(gmac)->canonical_path,
                              frame_length, tx_packet->len);
            } else if (frame_length) {
                net_checksum_calculate(tx_packet->data, frame_length,
                                       tx_csum);
                if (gmac->s32k3_mode && tx_cic == 2) {
                    gmac_eqos_tx_no_pseudo_checksum(tx_packet);
                }
                if (gmac->s32k3_mode) {
                    gmac_eqos_tx_vlan(gmac, tx_packet, desc.tdes2);
                    frame_length = tx_packet->len;
                }
                if (gmac->s32k3_mode &&
                    (gmac->regs[R_NPCM_GMAC_MAC_CONFIG] & BIT(12))) {
                    gmac->eqos_tx_packet_count_good++;
                }
                gmac_send_packet(gmac, tx_packet->data, frame_length);
                trace_npcm_gmac_packet_sent(DEVICE(gmac)->canonical_path,
                                            frame_length);
            }
            g_byte_array_set_size(tx_packet, 0);
        }

        if (tx_length_error) {
            desc.tdes3 |= EQOS_TDES3_ES;
        }
        desc.tdes3 &= ~EQOS_TDES3_OWN;
        if (gmac_write_tx_desc(desc_addr, &desc)) {
            if (gmac->s32k3_mode) {
                gmac->regs[EQOS_DMA_CH_REG(channel, STATUS)] |=
                    EQOS_DMA_STATUS_FBE;
                gmac_update_irq(gmac);
            }
            return;
        }
        if ((desc.tdes2 & EQOS_TDES2_IOC) &&
            (desc.tdes3 & EQOS_TDES3_LD)) {
            if (gmac->s32k3_mode) {
                gmac->regs[EQOS_DMA_CH_REG(channel, STATUS)] |=
                    EQOS_DMA_STATUS_TI;
            } else {
                gmac->regs[R_NPCM_DMA_STATUS] |= NPCM_DMA_STATUS_TI;
            }
            gmac_update_irq(gmac);
        }

        desc_addr += stride;
        if (!gmac->s32k3_mode && desc_addr >= ring_end) {
            desc_addr = list_addr;
        }
        gmac->regs[gmac->s32k3_mode ?
                   EQOS_DMA_CH_REG(channel, CURRENT_APP_TXDESC) :
                   R_NPCM_EQOS_DMA_CH0_CURRENT_APP_TXDESC] = desc_addr;
    }
}

static void gmac_cleanup(NetClientState *nc)
{
    /* Nothing to do yet. */
}

static void gmac_set_link(NetClientState *nc)
{
    NPCMGMACState *gmac = qemu_get_nic_opaque(nc);

    trace_npcm_gmac_set_link(!nc->link_down);
    gmac_phy_set_link(gmac, !nc->link_down);
}

static void npcm_gmac_mdio_access(NPCMGMACState *gmac, uint16_t v)
{
    bool busy = v & NPCM_GMAC_MII_ADDR_BUSY;
    uint8_t is_write;
    uint8_t pa, gr;
    uint16_t data;

    if (busy) {
        is_write = v & NPCM_GMAC_MII_ADDR_WRITE;
        pa = NPCM_GMAC_MII_ADDR_PA(v);
        gr = NPCM_GMAC_MII_ADDR_GR(v);
        /* Both pa and gr are 5 bits, so they are less than 32. */
        g_assert(pa < NPCM_GMAC_MAX_PHYS);
        g_assert(gr < NPCM_GMAC_MAX_PHY_REGS);


        if (v & NPCM_GMAC_MII_ADDR_WRITE) {
            data = gmac->regs[R_NPCM_GMAC_MII_DATA];
            /* Clear reset bit for BMCR register */
            switch (gr) {
            case MII_BMCR:
                data &= ~MII_BMCR_RESET;
                /* Autonegotiation is a W1C bit*/
                if (data & MII_BMCR_ANRESTART) {
                    /* Tells autonegotiation to not restart again */
                    data &= ~MII_BMCR_ANRESTART;
                }
                if ((data & MII_BMCR_AUTOEN) &&
                    !(gmac->phy_regs[pa][MII_BMSR] & MII_BMSR_AN_COMP)) {
                    /* sets autonegotiation as complete */
                    gmac->phy_regs[pa][MII_BMSR] |= MII_BMSR_AN_COMP;
                    /* Resolve AN automatically->need to set this */
                    gmac->phy_regs[0][MII_ANLPAR] = 0x0000;
                }
            }
            gmac->phy_regs[pa][gr] = data;
        } else {
            data = gmac->phy_regs[pa][gr];
            gmac->regs[R_NPCM_GMAC_MII_DATA] = data;
        }
        trace_npcm_gmac_mdio_access(DEVICE(gmac)->canonical_path, is_write, pa,
                                        gr, data);
    }
    gmac->regs[R_NPCM_GMAC_MII_ADDR] = v & ~NPCM_GMAC_MII_ADDR_BUSY;
}

static uint64_t npcm_gmac_read(void *opaque, hwaddr offset, unsigned size)
{
    NPCMGMACState *gmac = opaque;
    uint32_t v = 0;

    if (offset >= NPCM_GMAC_REG_SIZE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: invalid register offset: 0x%04" HWADDR_PRIx"\n",
                      DEVICE(gmac)->canonical_path, offset);
        return v;
    }

    switch (offset) {
    /* Write only registers */
    case A_NPCM_DMA_XMT_POLL_DEMAND:
    case A_NPCM_DMA_RCV_POLL_DEMAND:
        /*
         * Some bare-metal drivers harmlessly read poll-demand registers while
         * dumping or preserving DMA state. Treat them as zero instead of
         * raising noisy guest errors.
         */
        break;

    case A_NPCM_GMAC_PTP_STSR:
    case A_NPCM_GMAC_PTP_STNSR:
    case A_NPCM_GMAC_PTP_STSUR:
    case A_NPCM_GMAC_PTP_STNSUR:
    case A_NPCM_GMAC_PTP_TTSR:
        gmac_set_ptp_time_regs(gmac);
        v = gmac->regs[offset / sizeof(uint32_t)];
        break;

    case A_EQOS_MAC_PHYIF_STATUS:
        v = gmac->regs[R_EQOS_MAC_PHYIF_STATUS];
        gmac->regs[R_EQOS_MAC_INTERRUPT_STATUS] &= ~EQOS_MAC_INT_RGSMIIIS;
        break;
    case A_EQOS_MAC_FPE_CTRL_STS:
    case A_EQOS_MTL_EST_CONTROL:
    case A_EQOS_MTL_EST_GCL_CONTROL:
    case A_EQOS_MTL_EST_GCL_DATA:
    case A_EQOS_MTL_TXQ0_OPERATION:
    case A_EQOS_MTL_TXQ0_QUANTUM:
        v = gmac->regs[offset / sizeof(uint32_t)];
        break;
    case A_EQOS_MMC_TX_PACKET_COUNT_GOOD:
        v = gmac->s32k3_mode ? gmac->eqos_tx_packet_count_good : 0;
        break;
    case A_EQOS_MMC_RX_PACKETS_COUNT_GOOD_BAD:
        v = gmac->s32k3_mode ? gmac->eqos_rx_packets_count_good_bad : 0;
        break;

    default:
        v = gmac->regs[offset / sizeof(uint32_t)];
    }

    trace_npcm_gmac_reg_read(DEVICE(gmac)->canonical_path, offset, v);
    return v;
}

static void npcm_gmac_write(void *opaque, hwaddr offset,
                              uint64_t v, unsigned size)
{
    NPCMGMACState *gmac = opaque;

    trace_npcm_gmac_reg_write(DEVICE(gmac)->canonical_path, offset, v);

    if (offset >= NPCM_GMAC_REG_SIZE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: invalid register offset: 0x%04" HWADDR_PRIx"\n",
                      DEVICE(gmac)->canonical_path, offset);
        return;
    }

    switch (offset) {
    /* Read only registers */
    case A_NPCM_GMAC_VERSION:
    case A_NPCM_GMAC_INT_STATUS:
    case A_NPCM_GMAC_RGMII_STATUS:
    case A_NPCM_DMA_MISSED_FRAME_CTR:
    case A_NPCM_DMA_HOST_TX_DESC:
    case A_NPCM_DMA_HOST_RX_DESC:
    case A_NPCM_DMA_CUR_TX_BUF_ADDR:
    case A_NPCM_DMA_CUR_RX_BUF_ADDR:
    case A_EQOS_DMA_CH0_CURRENT_APP_RXDESC:
    case A_EQOS_DMA_CH1_CURRENT_APP_RXDESC:
    case A_EQOS_DMA_CH2_CURRENT_APP_RXDESC:
    case A_NPCM_DMA_HW_FEATURE:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: Write of read-only reg: offset: 0x%04" HWADDR_PRIx
                      ", value: 0x%04" PRIx64 "\n",
                      DEVICE(gmac)->canonical_path, offset, v);
        break;

    case A_EQOS_MAC_INTERRUPT_STATUS:
        gmac->regs[offset / sizeof(uint32_t)] &= ~(v & EQOS_MAC_INT_RGSMIIIS);
        break;
    case A_EQOS_MAC_PHYIF_STATUS:
        if (v & EQOS_MAC_PHYIF_LNKSTS) {
            gmac->regs[R_EQOS_MAC_INTERRUPT_STATUS] &= ~EQOS_MAC_INT_RGSMIIIS;
        }
        break;
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode && (v & BIT(0))) {
            qemu_flush_queued_packets(qemu_get_queue(gmac->nic));
        }
        if (gmac->s32k3_mode && (v & BIT(1))) {
            for (unsigned channel = 0;
                 channel < EQOS_DMA_CHANNEL_COUNT; channel++) {
                eqos_try_send_packets(gmac, channel);
            }
        }
        break;

    case A_NPCM_GMAC_MII_ADDR:
        if (gmac->s32k3_mode) {
            gmac->regs[offset / sizeof(uint32_t)] = v;
        } else {
            npcm_gmac_mdio_access(gmac, v);
        }
        break;

    case A_EQOS_MAC_MDIO_ADDRESS:
        if (gmac->s32k3_mode && (v & EQOS_MDIO_ADDRESS_GB)) {
            eqos_mdio_access(gmac, v);
        } else {
            gmac->regs[offset / sizeof(uint32_t)] = v;
        }
        break;

    case A_EQOS_DMA_CH0_CURRENT_APP_TXDESC:
    case A_EQOS_DMA_CH1_CURRENT_APP_TXDESC:
    case A_EQOS_DMA_CH2_CURRENT_APP_TXDESC:
        if (gmac->s32k3_mode) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "%s: Write of read-only reg: offset: 0x%04"
                          HWADDR_PRIx ", value: 0x%04" PRIx64 "\n",
                          DEVICE(gmac)->canonical_path, offset, v);
        } else {
            gmac->regs[offset / sizeof(uint32_t)] = v;
        }
        break;

    case A_EQOS_DMA_CH0_MISSED_FRAME_CNT:
    case A_EQOS_DMA_CH1_MISSED_FRAME_CNT:
    case A_EQOS_DMA_CH2_MISSED_FRAME_CNT:
        if (gmac->s32k3_mode) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "%s: Write of read-only reg: offset: 0x%04"
                          HWADDR_PRIx ", value: 0x%04" PRIx64 "\n",
                          DEVICE(gmac)->canonical_path, offset, v);
        } else {
            gmac->regs[offset / sizeof(uint32_t)] = v;
        }
        break;

    case A_NPCM_GMAC_MAC0_ADDR_HI:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        gmac->conf.macaddr.a[0] = v >> 8;
        gmac->conf.macaddr.a[1] = v >> 0;
        break;

    case A_NPCM_GMAC_MAC0_ADDR_LO:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        gmac->conf.macaddr.a[2] = v >> 24;
        gmac->conf.macaddr.a[3] = v >> 16;
        gmac->conf.macaddr.a[4] = v >> 8;
        gmac->conf.macaddr.a[5] = v >> 0;
        break;

    case A_NPCM_GMAC_MAC1_ADDR_HI:
    case A_NPCM_GMAC_MAC1_ADDR_LO:
    case A_NPCM_GMAC_MAC2_ADDR_HI:
    case A_NPCM_GMAC_MAC2_ADDR_LO:
    case A_NPCM_GMAC_MAC3_ADDR_HI:
    case A_NPCM_GMAC_MAC3_ADDR_LO:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        break;

    case A_EQOS_MAC_ADDR0_HI:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode) {
            gmac->conf.macaddr.a[4] = v;
            gmac->conf.macaddr.a[5] = v >> 8;
        }
        break;

    case A_EQOS_MAC_ADDR0_LO:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode) {
            gmac->conf.macaddr.a[0] = v;
            gmac->conf.macaddr.a[1] = v >> 8;
            gmac->conf.macaddr.a[2] = v >> 16;
            gmac->conf.macaddr.a[3] = v >> 24;
        }
        break;

    case A_NPCM_GMAC_PTP_STSR:
        if (gmac->s32k3_mode) {
            gmac_set_ptp_time(gmac, v, gmac->regs[R_NPCM_GMAC_PTP_STNSR]);
        } else {
            gmac_set_ptp_time(gmac, v,
                              gmac->regs[R_NPCM_GMAC_PTP_STNSR]);
        }
        break;

    case A_NPCM_GMAC_PTP_STNSR:
        if (gmac->s32k3_mode) {
            gmac_set_ptp_time(gmac, gmac->regs[R_NPCM_GMAC_PTP_STSR], v);
        } else {
            gmac_set_ptp_time(gmac, gmac->regs[R_NPCM_GMAC_PTP_STSR], v);
        }
        break;

    case A_NPCM_GMAC_PTP_STSUR:
        if (gmac->s32k3_mode) {
            gmac_set_ptp_time(gmac, v, gmac->regs[R_NPCM_GMAC_PTP_STNSUR]);
        } else {
            gmac_set_ptp_time(gmac, v,
                              gmac->regs[R_NPCM_GMAC_PTP_STNSUR]);
        }
        break;

    case A_NPCM_GMAC_PTP_STNSUR:
        if (gmac->s32k3_mode) {
            gmac_set_ptp_time(gmac, gmac->regs[R_NPCM_GMAC_PTP_STSUR], v);
        } else {
            gmac_set_ptp_time(gmac, gmac->regs[R_NPCM_GMAC_PTP_STSUR], v);
        }
        break;

    case A_NPCM_DMA_BUS_MODE:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (v & NPCM_DMA_BUS_MODE_SWR) {
            npcm_gmac_soft_reset(gmac);
        }
        break;

    case A_NPCM_DMA_RCV_POLL_DEMAND:
        /* We dont actually care about the value */
        gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
            NPCM_DMA_STATUS_RX_RUNNING_WAITING_STATE);
        break;

    case A_NPCM_DMA_XMT_POLL_DEMAND:
        /* We dont actually care about the value */
        gmac_try_send_next_packet(gmac);
        break;

    case A_EQOS_DMA_CH0_TX_CONTROL:
    case A_EQOS_DMA_CH1_TX_CONTROL:
    case A_EQOS_DMA_CH2_TX_CONTROL:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        eqos_try_send_packets(gmac, gmac->s32k3_mode ?
                              eqos_dma_channel_from_offset(offset) : 0);
        break;

    case A_EQOS_DMA_CH0_TXDESC_TAIL_POINTER:
    case A_EQOS_DMA_CH1_TXDESC_TAIL_POINTER:
    case A_EQOS_DMA_CH2_TXDESC_TAIL_POINTER:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode) {
            unsigned channel = eqos_dma_channel_from_offset(offset);
            uint32_t list = gmac->regs[
                EQOS_DMA_CH_REG(channel, TXDESC_LIST_ADDRESS)];
            uint32_t count =
                (gmac->regs[EQOS_DMA_CH_REG(channel,
                                            TXDESC_RING_LENGTH)] &
                 0xffff) + 1;
            uint32_t dsl =
                (gmac->regs[EQOS_DMA_CH_REG(channel, CONTROL)] >>
                 EQOS_DMA_CH0_CONTROL_DSL_SHIFT) &
                EQOS_DMA_CH0_CONTROL_DSL_MASK;
            uint32_t stride = sizeof(struct NPCMGMACTxDesc) +
                              dsl * EQOS_DMA_BUS_WIDTH_BYTES;
            uint64_t ring_end = (uint64_t)list + (uint64_t)count * stride;

            if (ring_end <= UINT32_MAX &&
                gmac->regs[EQOS_DMA_CH_REG(channel,
                                           CURRENT_APP_TXDESC)] == ring_end &&
                v != ring_end) {
                gmac->regs[EQOS_DMA_CH_REG(channel,
                                           CURRENT_APP_TXDESC)] = list;
            }
            eqos_try_send_packets(gmac, channel);
        } else {
            eqos_try_send_packets(gmac, 0);
        }
        break;

    case A_EQOS_DMA_CH0_CONTROL:
    case A_EQOS_DMA_CH1_CONTROL:
    case A_EQOS_DMA_CH2_CONTROL:
    case A_EQOS_DMA_CH0_TXDESC_RING_LENGTH:
    case A_EQOS_DMA_CH1_TXDESC_RING_LENGTH:
    case A_EQOS_DMA_CH2_TXDESC_RING_LENGTH:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        break;

    case A_EQOS_DMA_CH0_INTERRUPT_ENABLE:
    case A_EQOS_DMA_CH1_INTERRUPT_ENABLE:
    case A_EQOS_DMA_CH2_INTERRUPT_ENABLE:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode) {
            gmac_update_irq(gmac);
        }
        break;

    case A_EQOS_DMA_CH0_TXDESC_LIST_ADDRESS:
    case A_EQOS_DMA_CH1_TXDESC_LIST_ADDRESS:
    case A_EQOS_DMA_CH2_TXDESC_LIST_ADDRESS:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode) {
            unsigned channel = eqos_dma_channel_from_offset(offset);
            if (!(gmac->regs[EQOS_DMA_CH_REG(channel, TX_CONTROL)] &
                  EQOS_DMA_CH0_TX_CONTROL_ST)) {
                gmac->regs[EQOS_DMA_CH_REG(channel,
                                           CURRENT_APP_TXDESC)] = v;
            }
        }
        break;

    case A_EQOS_DMA_CH0_RX_CONTROL:
    case A_EQOS_DMA_CH1_RX_CONTROL:
    case A_EQOS_DMA_CH2_RX_CONTROL:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode) {
            unsigned channel = eqos_dma_channel_from_offset(offset);
            if ((v & EQOS_DMA_CH0_RX_CONTROL_SR) &&
                !gmac->regs[EQOS_DMA_CH_REG(channel,
                                            CURRENT_APP_RXDESC)]) {
                gmac->regs[EQOS_DMA_CH_REG(channel, CURRENT_APP_RXDESC)] =
                    gmac->regs[EQOS_DMA_CH_REG(channel,
                                               RXDESC_LIST_ADDRESS)];
            }
            qemu_flush_queued_packets(qemu_get_queue(gmac->nic));
        }
        break;

    case A_EQOS_DMA_CH0_RXDESC_LIST_ADDRESS:
    case A_EQOS_DMA_CH1_RXDESC_LIST_ADDRESS:
    case A_EQOS_DMA_CH2_RXDESC_LIST_ADDRESS:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode) {
            unsigned channel = eqos_dma_channel_from_offset(offset);
            if (!(gmac->regs[EQOS_DMA_CH_REG(channel, RX_CONTROL)] &
                  EQOS_DMA_CH0_RX_CONTROL_SR)) {
                gmac->regs[EQOS_DMA_CH_REG(channel,
                                           CURRENT_APP_RXDESC)] = v;
            }
        }
        break;

    case A_EQOS_DMA_CH0_RXDESC_TAIL_POINTER:
    case A_EQOS_DMA_CH1_RXDESC_TAIL_POINTER:
    case A_EQOS_DMA_CH2_RXDESC_TAIL_POINTER:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (gmac->s32k3_mode) {
            unsigned channel = eqos_dma_channel_from_offset(offset);
            uint32_t list = gmac->regs[
                EQOS_DMA_CH_REG(channel, RXDESC_LIST_ADDRESS)];
            uint32_t count =
                (gmac->regs[EQOS_DMA_CH_REG(channel, RX_CONTROL2)] &
                 0x3ff) + 1;
            uint32_t dsl =
                (gmac->regs[EQOS_DMA_CH_REG(channel, CONTROL)] >>
                 EQOS_DMA_CH0_CONTROL_DSL_SHIFT) &
                EQOS_DMA_CH0_CONTROL_DSL_MASK;
            uint32_t stride = sizeof(struct NPCMGMACRxDesc) +
                              dsl * EQOS_DMA_BUS_WIDTH_BYTES;
            uint64_t ring_end = (uint64_t)list + (uint64_t)count * stride;

            if (ring_end <= UINT32_MAX &&
                gmac->regs[EQOS_DMA_CH_REG(channel,
                                           CURRENT_APP_RXDESC)] == ring_end &&
                v != ring_end) {
                gmac->regs[EQOS_DMA_CH_REG(channel,
                                           CURRENT_APP_RXDESC)] = list;
            }
            qemu_flush_queued_packets(qemu_get_queue(gmac->nic));
        }
        break;

    case A_EQOS_DMA_CH0_RX_CONTROL2:
    case A_EQOS_DMA_CH1_RX_CONTROL2:
    case A_EQOS_DMA_CH2_RX_CONTROL2:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        break;

    case A_EQOS_DMA_CH0_STATUS:
    case A_EQOS_DMA_CH1_STATUS:
    case A_EQOS_DMA_CH2_STATUS:
        if (gmac->s32k3_mode) {
            gmac->regs[offset / sizeof(uint32_t)] &=
                ~(v & EQOS_DMA_STATUS_W1C_MASK);
            gmac_update_irq(gmac);
        } else {
            gmac->regs[offset / sizeof(uint32_t)] = v;
        }
        break;

    case A_NPCM_DMA_CONTROL:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        if (v & NPCM_DMA_CONTROL_START_STOP_TX) {
            gmac_try_send_next_packet(gmac);
        } else {
            gmac_dma_set_state(gmac, NPCM_DMA_STATUS_TX_PROCESS_STATE_SHIFT,
                NPCM_DMA_STATUS_TX_STOPPED_STATE);
        }
        if (v & NPCM_DMA_CONTROL_START_STOP_RX) {
            gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
                NPCM_DMA_STATUS_RX_RUNNING_WAITING_STATE);
            qemu_flush_queued_packets(qemu_get_queue(gmac->nic));
        } else {
            gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
                NPCM_DMA_STATUS_RX_STOPPED_STATE);
        }
        break;

    case A_NPCM_DMA_STATUS:
        /* Check that RO bits are not written to */
        if (NPCM_DMA_STATUS_RO_MASK(v)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "%s: Write of read-only bits of reg: offset: 0x%04"
                           HWADDR_PRIx ", value: 0x%04" PRIx64 "\n",
                           DEVICE(gmac)->canonical_path, offset, v);
        }
        /* for W1C bits, implement W1C */
        gmac->regs[offset / sizeof(uint32_t)] &= ~NPCM_DMA_STATUS_W1C_MASK(v);
        if (v & NPCM_DMA_STATUS_RU) {
            /* Clearing RU bit indicates descriptor is owned by DMA again. */
            gmac_dma_set_state(gmac, NPCM_DMA_STATUS_RX_PROCESS_STATE_SHIFT,
                NPCM_DMA_STATUS_RX_RUNNING_WAITING_STATE);
            qemu_flush_queued_packets(qemu_get_queue(gmac->nic));
        }
        break;

    default:
        gmac->regs[offset / sizeof(uint32_t)] = v;
        break;
    }

    gmac_update_irq(gmac);
}

static void npcm_gmac_reset(DeviceState *dev)
{
    NPCMGMACState *gmac = NPCM_GMAC(dev);

    npcm_gmac_soft_reset(gmac);
    memcpy(gmac->phy_regs[0], phy_reg_init, sizeof(phy_reg_init));
    if (gmac->s32k3_mode && g_strcmp0(gmac->phy_interface, "rmii") == 0) {
        gmac->phy_regs[0][MII_EXTSTAT] = 0;
        gmac->phy_regs[0][MII_CTRL1000] = 0;
        gmac->phy_regs[0][MII_STAT1000] = 0;
    }
    gmac_update_irq(gmac);

    trace_npcm_gmac_reset(DEVICE(gmac)->canonical_path,
                          gmac->phy_regs[0][MII_BMSR]);
}

static NetClientInfo net_npcm_gmac_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .can_receive = gmac_can_receive,
    .receive = gmac_receive,
    .cleanup = gmac_cleanup,
    .link_status_changed = gmac_set_link,
};

static const struct MemoryRegionOps npcm_gmac_ops = {
    .read = npcm_gmac_read,
    .write = npcm_gmac_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
        .unaligned = false,
    },
};

static void npcm_gmac_realize(DeviceState *dev, Error **errp)
{
    NPCMGMACState *gmac = NPCM_GMAC(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    memory_region_init_io(&gmac->iomem, OBJECT(gmac), &npcm_gmac_ops, gmac,
                          TYPE_NPCM_GMAC, NPCM_GMAC_REG_SIZE);
    sysbus_init_mmio(sbd, &gmac->iomem);
    sysbus_init_irq(sbd, &gmac->irq);
    for (int channel = 0; channel < NPCM_GMAC_DMA_CHANNELS; channel++) {
        sysbus_init_irq(sbd, &gmac->tx_irq[channel]);
    }
    for (int channel = 0; channel < NPCM_GMAC_DMA_CHANNELS; channel++) {
        sysbus_init_irq(sbd, &gmac->rx_irq[channel]);
    }

    if (!gmac->phy_interface) {
        gmac->phy_interface = g_strdup("rgmii");
    }
    if (gmac->s32k3_mode) {
        gmac->phy_an_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, gmac_phy_an_timer, gmac);
    }

    gmac->nic = qemu_new_nic(&net_npcm_gmac_info, &gmac->conf, TYPE_NPCM_GMAC,
                             dev->id, &dev->mem_reentrancy_guard, gmac);
    qemu_format_nic_info_str(qemu_get_queue(gmac->nic), gmac->conf.macaddr.a);
    gmac->regs[R_NPCM_GMAC_MAC0_ADDR_HI] = (gmac->conf.macaddr.a[0] << 8) + \
                                            gmac->conf.macaddr.a[1];
    gmac->regs[R_NPCM_GMAC_MAC0_ADDR_LO] = (gmac->conf.macaddr.a[2] << 24) + \
                                           (gmac->conf.macaddr.a[3] << 16) + \
                                           (gmac->conf.macaddr.a[4] << 8) + \
                                            gmac->conf.macaddr.a[5];
    if (gmac->s32k3_mode) {
        gmac->regs[R_EQOS_MAC_ADDR0_HI] = BIT(31) |
            ((uint32_t)gmac->conf.macaddr.a[4] << 0) |
            ((uint32_t)gmac->conf.macaddr.a[5] << 8);
        gmac->regs[R_EQOS_MAC_ADDR0_LO] =
            ((uint32_t)gmac->conf.macaddr.a[0] << 0) |
            ((uint32_t)gmac->conf.macaddr.a[1] << 8) |
            ((uint32_t)gmac->conf.macaddr.a[2] << 16) |
            ((uint32_t)gmac->conf.macaddr.a[3] << 24);
    }
}

static void npcm_gmac_unrealize(DeviceState *dev)
{
    NPCMGMACState *gmac = NPCM_GMAC(dev);

    qemu_del_nic(gmac->nic);
    if (gmac->phy_an_timer) {
        timer_del(gmac->phy_an_timer);
        timer_free(gmac->phy_an_timer);
    }
}

static const VMStateDescription vmstate_npcm_gmac = {
    .name = TYPE_NPCM_GMAC,
    .version_id = 0,
    .minimum_version_id = 0,
    .fields = (VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, NPCMGMACState, NPCM_GMAC_NR_REGS),
        VMSTATE_INT64(ptp_time_offset_ns, NPCMGMACState),
        VMSTATE_END_OF_LIST(),
    },
};

static const Property npcm_gmac_properties[] = {
    DEFINE_NIC_PROPERTIES(NPCMGMACState, conf),
    DEFINE_PROP_BOOL("s32k3-mode", NPCMGMACState, s32k3_mode, false),
    DEFINE_PROP_STRING("phy-interface", NPCMGMACState, phy_interface),
    DEFINE_PROP_UINT32("phy-partner-abilities", NPCMGMACState, phy_partner_abilities,
                       PHY_ABIL_10HD | PHY_ABIL_10FD | PHY_ABIL_100HD |
                       PHY_ABIL_100FD | PHY_ABIL_1000HD | PHY_ABIL_1000FD | PHY_ABIL_PAUSE),
    DEFINE_PROP_UINT32("phy-an-delay-ms", NPCMGMACState, phy_an_delay_ms, 1),
};

static void npcm_gmac_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
    dc->desc = "NPCM GMAC Controller";
    dc->realize = npcm_gmac_realize;
    dc->unrealize = npcm_gmac_unrealize;
    device_class_set_legacy_reset(dc, npcm_gmac_reset);
    dc->vmsd = &vmstate_npcm_gmac;
    device_class_set_props(dc, npcm_gmac_properties);
}

static const TypeInfo npcm_gmac_types[] = {
    {
        .name = TYPE_NPCM_GMAC,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(NPCMGMACState),
        .class_init = npcm_gmac_class_init,
    },
};
DEFINE_TYPES(npcm_gmac_types)
