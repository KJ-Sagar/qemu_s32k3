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
| Cortex-M7 core(s) | I,T (1 core) | I,T (core 0); I only for cores 1–3 | Cores 1–3 have NVICs that receive routed IRQs (`s32k389/interrupt/mscm-irq-routing*`), but no test runs guest code on them. |
| ITCM/DTCM, SRAM, code/data/UTEST flash | I,R,T | I,R,T | `*/memory/region-boundaries` (first/last bytes of all flash blocks, SRAM, TCM). Flash is ROM-backed: no program/erase. |
| Boot header (IVT → VTOR) | T | T | `s32k388-boot-header-test`, `s32k389-boot-header-test` (4 cases each). |
| MSCM | R,T | R,T | RM table (72 regs) + IRSPRC. `s32k3-sysregs-test` `mscm`; 389: `mscm-irq-routing`, `mscm-irq-routing-cores`. CPXCFG2 reports non-lockstep TCM layout. |
| MSCM interrupt router (IRSPRC → per-core NVIC) | ✘ (single core) | T | 389 only. Reset value is 0x1 (core 0), **not** the RM's 0xF; `-machine s32k389,irq-all-cores=on` gives 0xF. |
| MC_RGM, DCM_GPR, SXOSC, Configuration_GPR | R,T | R,◐ | 388 tested in `s32k3-sysregs-test`; 389 only `system-blocks` (MC_RGM reset flag, CONFIG_GPR 0x4039C064), DCM/SXOSC not individually tested. Values are RM resets; no clock/POR behaviour behind them. |
| RTC | R,T | R | 388: `sysregs/rtc` (counter, compare, IRQ 102). 389: instantiated with the same model, not tested. |
| MC_ME | R,T | I,◐ | 388: RM table + key-sequence, partition/core updates, software-reset request (`sysregs/mc-me`). 389: still the board's older stand-in (fixed all-ones status reads). Not reset-accurate on 389. |
| STCU2 (0x403A0000) | R,T | R,T | `sysregs/stcu2` on both boards: SKC key unlock, CFG.WRP, RUNSW, INVPSW, LBIST/MBIST status. **Engines are not emulated**: a run completes immediately with PASS and does not trigger the RM's functional reset. The previous synthetic stub at 0x40054000 was wrong (workbook says 0x403A0000) and has been removed. |
| FIRC / FXOSC / MC_CGM (0x402D0000–0x402DBFFF) | ◐ storage | ◐ storage | Generic read/write array, **not a model**. |
| PLL, PLL2, FMU (0x402E0000/E4000/EC000) | ✘ unimplemented-device | ✘ unimplemented-device | Accesses are logged as unimplemented. |
| Flash controllers PFC0 (+PFC1 on 389) / ERM | R,T | R,T | `*/flash/ecc-reporting`: QEMU-only injection registers → ERM status/address/count/IRQ. No ECC codewords, no read-time faults, no program/erase. |

## Peripherals

| Device | 388 | 389 | Evidence / notes |
|---|---|---|---|
| SIUL2 (GPIO, MSCR/IMCR, 32 EIRQ) | I,R,T | I,R,T | `*/siul2/gpio-data`, `*/siul2/external-irq`; 388 pad presence (`siul2/pad-presence`, pads 24/25/38/39/141 absent, 237 pads). Only GPIO/EIRQ is routed; no peripheral pin mux. |
| Board user I/O (buttons/LEDs/pots) | ✘ | T | `s32k389/user-io/buttons-leds`. Provisional pad mapping, not schematic-verified. |
| LPUART3 (console) | T | T | `*/uart/serial`, `*/interrupt/guest-uart-isr`. No baud timing. |
| LPUART0 + FlexIO | I,R,◐ | I (FlexIO only) | 388: ELF smoke (`Uart_Example`, `LpuartFlexio`) checks the expected output. 389: LPUART0 is not instantiated; FlexIO is a UART helper, not a FlexIO model. |
| FlexCAN | I,R,◐ (×8) | I,R,◐ (×12) | Data path only checked by ELF smoke (`FlexCAN_Ip_Example`: 10 TX confirmations on 388, runs to completion on 389). **No qtest** of CAN data path; no CAN FD, error counters or bus-off. On 388 the RX-indication counter stays 0 (open question). |
| GMAC ×2 | I,R,T | I,R,T | 8 qtests per board (`*/gmac/*`: RX, multi-descriptor, TX, GMAC1 IRQs, MDIO, DMA error/reset, channels/queues) + `Gmac_Ip_InternalLoopback`/`Eth_InternalLoopback_S32K388` ELFs. **Known gap:** `Eth_InternalLoopback_S32K389` never sees its RX counter update (smoke marks it KNOWN-GAP). |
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
