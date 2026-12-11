# S32K388 / S32K389 device evidence matrix

Snapshot: 8 December 2026. One row per device. Four evidence levels, each a stricter claim than the one before:

| Level | Meaning | How it is established |
|---|---|---|
| **I** Instantiated | Device object exists, is mapped at the workbook address and its IRQ is wired | `scripts/validate_s32k388_spec.py`, `scripts/validate_s32k389_spec.py` (bases/IRQs vs `S32K3xx_memory_map.xlsx` / `S32K3xx_interrupt_map.xlsx`) |
| **R** Register-accessible | Registers exist with reset values / access rules, not just storage or `unimplemented-device` | Source inspection; for the `s32k3-sysregs` blocks the tables are generated from the RM (`scripts/gen_s32k3_sysreg_tables.py`) |
| **T** Tested data path | An automated test exercises behaviour beyond register reset values | qtest name or script given in the row |
| **S** Silicon-checked | Compared with measurements from real S32K388/S32K389 hardware | **None.** No silicon was available; nothing below is silicon-checked. "RM-checked" means checked against the reference manual / NXP workbooks only |

Legend: ✔ yes, ◐ partial (see note), ✘ no. `388` / `389` columns give the level reached on that board as the highest of I/R/T.

## Memory, cores, boot

| Device | 388 | 389 | Evidence / notes |
|---|---|---|---|
| Cortex-M7 cores (CM7_0..3, shared `hw/arm/s32k3_cluster.c`) | I,T (4 cores) | I,T (4 cores) | `s32k3-cluster-test` (8 cases per board): core count, IVT boot-config release (CM7_n_ENABLE), MC_ME `PRTN0_COREn_PCONF[CCE]`/`ADDR` release, DCM `CPUWAIT` hold, guest code observed running on every core (reads its own MSCM CPXNUM). Cores 1–3 are held in reset until released. |
| Per-core ITCM/DTCM (32 KB / 64 KB decoupled) + backdoor aliases 0x11000000.. / 0x21000000.. | I,T | I,T | `s32k3-cluster-test` `tcm-decoupled` (sizes, per-core privacy, aliases); sizes from RM 7.6.3.7 and the memory-map workbook. The earlier 64 KB/124 KB single-core layout was wrong. |
| SRAM, code/data/UTEST flash | I,R,T | I,R,T | `*/memory/region-boundaries` (first/last bytes of all flash blocks, SRAM). Flash is ROM-backed: no program/erase. |
| Lockstep (`-machine …,lockstep=on`) | T | T | CM7_1 is the checker of CM7_0 (never runs, no TCM); CM7_0 gets 64 KB ITCM / 128 KB DTCM; `DCMROF19[29]`, MSCM `CPxCFG2` (DTCMSZ=9/ITCMSZ=8) and DCMROD3 RCCU1 alarm (QOM `lockstep-fault`) report it (`cluster/lockstep`, `lockstep-checker-held`). **Only status is modelled**: no comparator, no FCCU/reset reaction, CM7_2's permanent checker is not a CPU. |
| Boot header (IVT → VTOR) | T | T | `s32k388-boot-header-test`, `s32k389-boot-header-test` (4 cases each). |
| MSCM | R,T | R,T | RM table (72 regs) + IRSPRC. `s32k3-sysregs-test` `mscm`; CPXCFG2 is per core and mode dependent (`cluster/status-decoupled`, `lockstep`). |
| MSCM interrupt router (IRSPRC → per-core NVIC) | T | T | Both boards (389: `mscm-irq-routing*`). Reset value is 0x1 (core 0), **not** the RM's 0xF; `-machine s32k38x,irq-all-cores=on` gives 0xF. |
| MC_RGM, DCM_GPR, SXOSC, Configuration_GPR | R,T | R,◐ | 388 tested in `s32k3-sysregs-test`; 389 only `system-blocks` (MC_RGM reset flag, CONFIG_GPR 0x4039C064), DCM/SXOSC not individually tested. Values are RM resets; no clock/POR behaviour behind them. |
| RTC | R,T | R | 388: `sysregs/rtc` (counter, compare, IRQ 102). 389: instantiated with the same model, not tested. |
| MC_ME | R,T | R,T | Same RM-table model on both boards: key sequence, partition/core updates, software-reset request (`sysregs/mc-me`) and core release (`cluster/mc-me-release`, `cpuwait`). The older S32K389 stand-in (all-ones status reads) is gone. No clock/standby behaviour. |
| STCU2 (0x403A0000) | R,T | R,T | `sysregs/stcu2` on both boards: SKC key unlock, CFG.WRP, RUNSW, INVPSW, LBIST/MBIST status. **Engines are not emulated**: a run completes immediately with PASS and does not trigger the RM's functional reset. The previous synthetic stub at 0x40054000 was wrong (workbook says 0x403A0000) and has been removed. |
| FIRC / FXOSC / MC_CGM (0x402D0000–0x402DBFFF) | ◐ storage | ◐ storage | Generic read/write array, **not a model**. |
| PLL, PLL2, FMU (0x402E0000/E4000/EC000) | ✘ unimplemented-device | ✘ unimplemented-device | Accesses are logged as unimplemented. |
| Flash controllers PFC0 (+PFC1 on 389) / ERM | R,T | R,T | `*/flash/ecc-reporting`: QEMU-only injection registers → ERM status/address/count/IRQ. No ECC codewords, no read-time faults, no program/erase. |

## Peripherals

| Device | 388 | 389 | Evidence / notes |
|---|---|---|---|
| SIUL2 (GPIO, MSCR/IMCR, 32 EIRQ) | I,R,T | I,R,T | `*/siul2/gpio-data`, `*/siul2/external-irq`; 388 pad presence (`siul2/pad-presence`, pads 24/25/38/39/141 absent, 237 pads). Only GPIO/EIRQ is routed; no peripheral pin mux. |
| Board user I/O (buttons/LEDs) | T | T | `*/user-io/buttons-leds`. Provisional pad mapping, not schematic-verified. |
| LPUART0–15 (16 instances, console on LPUART3) | T | T | `*/uart/serial`, `*/interrupt/guest-uart-isr`, `s32k3-lpuart-test` (all 16 instances, internal loopback, TX IRQ, serial pins). Characters are delivered immediately: no baud timing. |
| FlexIO | I,◐ | I,◐ | UART helper for the `LpuartFlexio` sample, not a FlexIO model. ELF smoke checks the expected output on 388. |
| FlexCAN (×8 on 388, ×12 on 389) | I,R,T | I,R,T | `s32k3-flexcan-test` (16 cases × 2 boards): MB RAM, TX arbitration, bit-timing-paced TX, RX FIFO / enhanced RX FIFO (+DMA request), loopback/listen-only, CAN FD (BRS/ESI), ECR/ESR1 error counters, bus-off and recovery, MB/error IRQ lines; ELF smoke `FlexCAN_Ip_Example`. **Not modelled:** bit stuffing/CRC, TDC, ECC. CAN XL is not in the S32K3 RM. |
| GMAC ×2 (EQOS) | I,R,T | I,R,T | Qtests per board: `*/gmac/*` (RX, multi-descriptor, TX, GMAC1 IRQs, MDIO, DMA error/reset, channels/queues), `s32k3-gmac-features-test` (30: Clause 45 MDIO, PHY auto-negotiation/`phy-interface`/partner abilities, RMII vs RGMII status, loopback MMC counters, live PTP time) and `s32k3-gmac-datapath-test` (8 per board, real frames over a socket: RX/TX sanity, VLAN RX filter/strip and TX insert/replace/delete, RX and TX checksum offload CIC 0–3, VLAN-PCP → queue → DMA channel, PTP time registers, EST/CBS/FPE register state). ELFs: `Gmac_Ip_InternalLoopback`, `Eth_InternalLoopback_S32K388/389` (S32K389 now passes). **Not modelled:** PTP TX/RX timestamps in descriptors, target-time/PPS interrupt; EST gate scheduling, CBS shaping, FPE preemption (registers only); TX scheduling algorithms (SP/WRR/WFQ/DWRR); dynamic DA/L3-L4 channel selection; a TJA1120 PHY model. RM-checked, no silicon comparison. |
| LPSPI ×6 | I,R,T | I,R,T | `*/lpspi/flash-transfer` (LPSPI0 ↔ M25P80). Other instances untested. |
| LPI2C ×2 | I,R | I,R | Untested at board level. |
| SWT ×4 | I,R | I,R,T | 389: `scripts/s32k389-watchdog-test.sh reset|pause`. 388: not tested. |
| ADC ×3 | I,R,T | I,R,T | `*/adc/potentiometer-samples`. Static sample codes; no calibration/analog. |
| eMIOS ×3 | I,R | I,R | Untested at board level; clock rate assumed. |
| eDMA | I,R | I,R | Untested at board level; software-started only. |
| QSPI | I,R | I,R | Untested; no AHB window. |
| SAI ×2 | I,R | I,R | Untested. |
| CRC | I,R | I,R | Untested. |
| Board chips (TJA1120 PHY, TJA1124 LIN, CAN transceivers, FS26/FS27/PF5020 PMICs) | ✘ | ✘ | Not modelled. Generic MDIO PHY only. |

## Cross-checks

| Check | Command | Result in this snapshot |
|---|---|---|
| Base/IRQ vs workbooks, S32K388 | `python3 scripts/validate_s32k388_spec.py` | pass (110 checks) |
| Base/IRQ vs workbooks, S32K389 | `python3 scripts/validate_s32k389_spec.py` | pass |
| Firmware expected results | `python3 scripts/s32k3-elf-smoke.py [--machine s32k388\|s32k389]` | all S32K388 ELFs pass; S32K389: 2 pass, 1 KNOWN-GAP |
| qtests | `tests/qtest/s32k38*-test`, `s32k3-sysregs-test` | see status report |
