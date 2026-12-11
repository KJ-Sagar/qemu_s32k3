# QEMU S32K388 and S32K389 Board Status Report

**Status snapshot:** 8 December 2026 · **Repository:** `qemu_s32k3` (local `main`, nothing pending) · **Detail per device:** [`S32K3_DEVICE_EVIDENCE_MATRIX.md`](S32K3_DEVICE_EVIDENCE_MATRIX.md)

**Overall assessment:** Both boards boot every sample ELF in `ELF/` and are checked against the NXP memory/interrupt workbooks and the S32K3xx Reference Manual (Rev. 12). The S32K388 board now has the same SIUL2, flash-controller/ERM, system-register and test coverage class as S32K389; the S32K389 board now routes peripheral interrupts to all four cores and has a register-level STCU2. Neither board is silicon-faithful: **no result here was compared with real hardware**, flash is still ROM, and most peripheral timing is immediate.

## What changed in this revision

| Area | Change | Evidence |
|---|---|---|
| Workspace | Redundant docs/files removed; NXP manuals consolidated under `NXP Manuals/` | `git log` (`7aab9f1`) |
| Scripts | `validate_s32k389_spec.py` merge conflict fixed; new `validate_s32k388_spec.py` (110 checks); `launch_qemu_388.sh` path fixed | both validators pass, and fail on injected bad base/IRQ |
| Boot | IVT boot pointer (tag `0x5AA55AA5`, pointer at +0x0C) selects the initial VTOR on both boards; `app.referenceApp.elf` boots on S32K388 | `s32k388-boot-header-test`, `s32k389-boot-header-test` (4 cases each) |
| S32K388 SIUL2 | 237 pads (pads 24/25/38/39/141 and ≥237 absent), EIRQ IRQs 53–56 | `s32k388-io-test`, `s32k3-sysregs-test siul2/pad-presence` |
| S32K388 system blocks | MSCM, MC_RGM, DCM_GPR, RTC, SXOSC, MC_ME, Configuration_GPR now RM-table models (replaces zero stubs); MC_ME key sequence, reset requests, MC_RGM DES/FES W1C, RTC compare IRQ | `s32k3-sysregs-test` |
| `0x4039C064` | Identified as `CONFIG_REG_GPR` (Configuration_GPR, RM 36.5.13), reset `0xA0000003`, read/write | `sysregs/config-gpr-0x4039c064` |
| S32K388 flash | PFC0 (`0x40268000`/alt `0x4026C000`) + ERM0 (`0x4025C000`), IRQs 36/37, same QEMU-only ECC injection as S32K389 | `s32k388-validation-test` |
| S32K388 tests | Ported UART, SPI, ADC, GMAC (8 cases), memory boundaries, guest ISR, SIUL2 GPIO/EIRQ | 26 S32K388-specific cases pass |
| S32K388 LPUART0/FlexIO | LPUART0 added (`0x40328000`, IRQ 141); FlexIO paired with it, console mirrored to LPUART3 | ELF smoke `Uart_Example`, `LpuartFlexio` |
| S32K389 IRQ routing | Peripheral IRQs pass through the MSCM interrupt router (IRSPRCn, LOCK bit, reserved bits) into the NVIC of each enabled core | `s32k389/interrupt/mscm-irq-routing`, `mscm-irq-routing-cores` |
| S32K389 system blocks | MC_RGM, DCM_GPR, SXOSC, RTC, Configuration_GPR from the shared RM tables; MSCM replaced by the shared model | `s32k389/sysregs/system-blocks` |
| STCU2 (both boards) | RM-table model at **`0x403A0000`** (workbook address; the old stub at `0x40054000` was wrong and is gone): SKC key unlock, CFG.WRP, RUNSW self-clear, INVPSW, LBIST/MBIST status | `sysregs/stcu2` on both boards |
| Firmware checks | `scripts/s32k3-elf-smoke.py` asserts expected output, not just "no crash" | see below |
| Commit hygiene | Previously uncommitted S32K389 user-I/O/ADC/PFC work committed (`39f899f`) | `git status` clean |

## Verification run for this snapshot

- `ninja -C build` — clean.
- qtests (`QTEST_QEMU_BINARY=build/qemu-system-arm`), **56 cases, 0 failures**: `s32k388-board` 2, `s32k388-boot-header` 4, `s32k388-io` 4, `s32k388-validation` 4, `s32k388-gmac` 8, `s32k3-sysregs` 11 (covers both boards), `s32k389-boot-header` 4, `s32k389-io` 5, `s32k389-validation` 6, `s32k389-gmac` 8.
- `scripts/validate_s32k388_spec.py` and `scripts/validate_s32k389_spec.py` — pass.
- `scripts/s32k389-watchdog-test.sh reset` and `pause` — pass.
- `scripts/s32k3-elf-smoke.py`: all six S32K388 ELFs pass their expected results (`Uart_Example` prints `Hello, This message is sent via Uart!`; `LpuartFlexio`, `Eth_InternalLoopback`, both FlexCAN examples reach `_end_of_eunit_test` with `main` returning 0, FlexCAN `u8TxConfirmCnt == 10`; `app.referenceApp` tick hook runs). S32K389: FlexCAN, `Gmac_Ip_InternalLoopback` and `Eth_InternalLoopback_S32K389` all pass (the latter after the EQOS loopback MMC counters were modelled).
- All 12 ELFs run for 5 s without fatal errors or assertions.

## Deliberate deviations and assumptions

1. **IRSPRC reset on S32K389 is `0x1` (core 0 only), not the RM's `0xF`.** QEMU starts all four cores on one image; with `0xF` every ISR would run on every core. `-machine s32k389,irq-all-cores=on` restores the RM value. Firmware can re-route per IRQ.
2. **Layout:** both boards are four-core machines built by one shared cluster (`hw/arm/s32k3_cluster.c`). Default is decoupled (32 KB ITCM / 64 KB DTCM per core). `lockstep=on` makes CM7_1 the checker of CM7_0 (CM7_0 TCM doubled; DCMROF19[29], CPxCFG2, DCMROD3 report it). Only the *status* is modelled — no comparator, no FCCU reaction.
2a. **Core release:** CM7_1..3 are held in reset and started by the IVT boot-config word, MC_ME `PRTN0_COREn_PCONF[CCE]` (+`ADDR`) or released from DCM `CPUWAIT`. The permanent CM7_2 checker pair is not a second CPU. Results are RM-checked, no silicon comparison.
3. **MC_ME `PRTN0_CORE2_STAT` bit 31 (WFI) reads 1 on S32K388**: the HSE core is assumed booted and idle (`app.referenceApp` polls it).
4. **STCU2** completes a started run immediately with PASS and does not perform the functional reset the RM describes; the BIST engines are not emulated.
5. **Flash ECC** is a QEMU-only event injection into ERM, not codeword-level.

## Open issues (not fixed in this revision)

- S32K388 FlexCAN examples run to completion but `u8RxIndicationCnt` stays 0 (RX indication not asserted); cause not investigated.
- S32K388 PLL (`0x402E0000`), PLL2 (`0x402E4000`), FMU (`0x402EC000`) are still unimplemented-device; FIRC/FXOSC/MC_CGM at `0x402D0000` is a storage stub; PRAM2 (`0x40468000`) unmodelled.
- S32K389 MC_ME is still the board's older stand-in, not the RM-table model used on S32K388.
- S32K389 has no LPUART0 instance (S32K388 does).

## Where each board can be developed further

### S32K388 — status of the previously listed items

| # | Item | Status |
|---|---|---|
| 1 | SIUL2 GPIO/EIRQ | **Done** (tested) |
| 2 | Port S32K389 qtests | **Done** for UART, SPI, ADC, GMAC, memory boundaries, guest ISR, user I/O (buttons/LEDs now on both boards) | Watchdog script is S32K389-only |
| 3 | PFC/ERM + validator | **Done** (injected-event level, as on S32K389) |
| 4 | Real MSCM/MC_RGM/DCM/RTC/SXOSC, reset-accurate MC_ME | **Done** at register level (RM tables). No clock/POR behaviour behind them |
| 5 | Expected output from sample ELFs | **Done** (`s32k3-elf-smoke.py`) |
| 6 | `0x4039C064` | **Done** (CONFIG_REG_GPR) |
| new | PLL, PLL2, FMU, MC_CGM/FIRC/FXOSC register models; CAN RX-indication; FlexCAN qtests | Open |

### S32K389

| # | Item | Status | Remaining work |
|---|---|---|---|
| 1 | IRQ routing to cores 1–3; lockstep vs independent | **Done on both boards and tested** (`s32k3-cluster-test`): routing, core release (IVT/MC_ME/CPUWAIT), lockstep status mode | Lockstep comparator/FCCU reaction; permanent CM7_2 checker pair; Standby wake of cores |
| 2 | Flash program/erase, ECC codewords, read faults | **Not done** | Writable flash regions, PFC command sequence, ECC storage, bus error on uncorrectable read |
| 3 | FlexCAN CAN FD, bus-off, error counters, IRQ lines, data-path tests | **Not done** | Model work plus qtests; only ELF-smoke evidence today |
| 4 | Peripheral routing through SIUL2 pin mux | **Not done** | Only GPIO/EIRQ are routed |
| 5 | eDMA request lines, linking, scatter/gather | **Not done** | |
| 6 | GMAC dynamic queues, VLAN/checksum offload, PTP/TSN, TJA1120 PHY | **Partly done** (`s32k3-gmac-datapath-test`, `s32k3-gmac-features-test`): VLAN RX/TX, RX+TX checksum offload, VLAN-PCP queue/channel mapping, Clause 45 MDIO, PHY auto-negotiation, RMII/RGMII status, loopback counters, live PTP time. `Eth_InternalLoopback_S32K389` now passes | PTP descriptor timestamps and PPS/target-time IRQ; EST gate scheduling, CBS shaping, FPE behaviour (register state only); TX SP/WRR/WFQ/DWRR; dynamic DA/L3-L4 queue selection; TJA1120 PHY |
| 7 | LIN (TJA1124), CAN transceivers, FS26/FS27/PF5020 | **Not done** | Needs board schematic/part protocols |
| 8 | Clock tree/reset, STCU2, verified IRQ maps/timer rates | **STCU2 done (register level, correct address); IRQ/base map verified by validator.** Clock tree, PLL, reset behaviour, timer rates **not done** | |
| 9 | UART/SPI/ADC timing, QSPI AHB window | **Not done** | |
| 10 | ADC analog input and calibration | **Not done** | |

### Both boards

- Per-device evidence table: **done**, [`S32K3_DEVICE_EVIDENCE_MATRIX.md`](S32K3_DEVICE_EVIDENCE_MATRIX.md).
- Boot-header vector-selection test: **done** on both boards.
- Commit of pending S32K389 work: **done**.

## Pointers

- Boards: [`hw/arm/s32k388.c`](hw/arm/s32k388.c), [`hw/arm/s32k389.c`](hw/arm/s32k389.c) (+ headers).
- Shared system blocks and MSCM router: [`hw/misc/s32k3_sysregs.c`](hw/misc/s32k3_sysregs.c), tables generated by [`scripts/gen_s32k3_sysreg_tables.py`](scripts/gen_s32k3_sysreg_tables.py) from the RM.
- Tests: [`tests/qtest/`](tests/qtest) `s32k388-*`, `s32k389-*`, `s32k3-sysregs-test.c`; registered in [`tests/qtest/meson.build`](tests/qtest/meson.build).
- Scripts: [`scripts/validate_s32k388_spec.py`](scripts/validate_s32k388_spec.py), [`scripts/validate_s32k389_spec.py`](scripts/validate_s32k389_spec.py), [`scripts/s32k3-elf-smoke.py`](scripts/s32k3-elf-smoke.py), [`scripts/s32k389-watchdog-test.sh`](scripts/s32k389-watchdog-test.sh).
- Map data: `NXP Manuals/excels/S32K3xx_memory_map.xlsx`, `S32K3xx_interrupt_map.xlsx`; manual `NXP Manuals/S32K3XXRM.pdf`.
- Earlier detail: [`HANDOFFS/S32K389_GPIO_UART_SPI.md`](HANDOFFS/S32K389_GPIO_UART_SPI.md), [`VDK_IMPLEMENTATION_ROADMAP.md`](VDK_IMPLEMENTATION_ROADMAP.md).
