# QEMU S32K388 and S32K389 Board Status Report

**Status snapshot:** 8 December 2026
**Repository:** `KJ-Sagar/qemu_s32k3`  
**Reviewed base revision:** `f6014b3` (`main`); additional S32K389 user-control/ADC and documentation changes are uncommitted in the local worktree.
**Overall assessment:** S32K389 now has tested SIUL2 GPIO/EIRQ, board buttons/LEDs, configurable ADC potentiometer samples, LPUART3 host/guest serial, LPSPI-to-flash, PFC/ERM ECC event reporting, memory-boundary, and guest-ISR paths in addition to the prior GMAC/watchdog coverage. The board-specific TJA PHY/transceiver, LIN, and PMIC chips are still not modeled. Neither board is a complete, silicon-faithful VDK; the S32K388 board remains substantially more skeletal.

## Current implementation update

The current checkout adds SIUL2 at `0x40290000`, connects GPIO pad inputs/outputs and four external interrupt outputs to the S32K389 board, and adds board-level GPIO, user button/LED, UART, and SPI tests. ADC external channels 0 and 1 can be given configurable 12-bit samples for potentiometer validation. LPSPI instances expose named SSI buses (`lpspi0`–`lpspi5`) so software and tests can attach QEMU SSI peripherals. The model also includes PFC0/PFC1 register windows, ERM0 channels 17–20, error status/address/count and IRQ behavior, flash/SRAM boundary tests, and a TCG guest UART ISR test.

The requested low-to-moderate-fidelity software-validation scope now has targeted implementations and tests. The ECC event path is explicitly simulated through a QEMU-only PFC test extension; flash data is still ROM-backed and actual ECC codeword correction, detection on ordinary reads, and flash-read abort behavior are not modeled. See the [S32K389 implementation and validation note](HANDOFFS/S32K389_GPIO_UART_SPI.md) for exact behavior and limits.

## Executive assessment

The QEMU tree provides useful firmware bring-up and peripheral-driver development targets, especially for S32K389's Ethernet descriptor paths and watchdog behavior. Its board support should be described as **functional in selected paths, mixed-fidelity elsewhere, and not comprehensively validated**, rather than as complete hardware emulation.

S32K389 maps a broad set of devices, exposes four Cortex-M7 CPU objects, and has substantial GMAC tests. Most of its peripheral models are intentionally simplified and do not yet have dedicated automated regression tests. Peripheral interrupt wiring is to core 0 only. S32K388 models a single Cortex-M7, a console path, eight FlexCAN devices, two GMAC devices (S32K3 mode enabled), and the same LPSPI/LPI2C/SWT/ADC/eMIOS/eDMA/QSPI/SAI/CRC models as S32K389, with early-boot modules (MSCM, RTC, MC_RGM, DCM, SXOSC) served by zero stubs and everything else by a catch-all. It has no SIUL2, PFC/ERM or user-I/O model and only two qtests.

**Fixed in this revision (8 December 2026):** the merge-conflict markers in `scripts/validate_s32k389_spec.py` were resolved (the script now passes); `scripts/launch_qemu_388.sh` now resolves the repository-root `build/qemu-system-arm` (and honours `QEMU_BIN`); and both boards now honour the IVT boot-pointer (see below), which lets `ELF/s32k388/app.referenceApp.elf` boot instead of hard-faulting at reset.

## Repository status (checked 8 December 2026)

- The checkout is on `main` at `f6014b3`, a merge commit for PR #17. The user-control/ADC and documentation follow-up described in this snapshot remains uncommitted locally.
- Earlier project milestones include [PR #16](https://github.com/KJ-Sagar/qemu_s32k3/pull/16) for the S32K388 board.
- S32K389 GMAC/EQOS work in [PR #15](https://github.com/KJ-Sagar/qemu_s32k3/pull/15) added three descriptor DMA channels per controller, RX queue-to-channel mapping, packet filtering, separate channel IRQs, and simplified MDIO/PHY behavior.
- `VDK_IMPLEMENTATION_ROADMAP.md` correctly frames the target as further work: correct static wiring is a baseline, not proof of driver-equivalent behavior.

## Current board capabilities

| Area | S32K388 | S32K389 |
|---|---|---|
| Machine / CPU | `s32k388`; one Cortex-M7, configured for 320 MHz | `s32k389`; four Cortex-M7 objects, configured for 320 MHz |
| Memory and boot | ITCM/DTCM, flash, SRAM, ELF loading and semihosting | Larger 12 MB code flash, 256 KB data flash, SRAM3 and four per-core TCM views; ELF loaded from shared flash |
| Console and serial | LPUART3 console; a FlexIO-to-LPUART helper | Same |
| CAN | FlexCAN0-7 instantiated (eight) | FlexCAN0-11 instantiated (12) |
| Ethernet | Two NPCM GMAC instances with `s32k3-mode` enabled; one TX smoke qtest, no RX/MDIO/DMA-error/multi-channel tests | Two GMACs in S32K3 mode; channelized EQOS datapath and GMAC1 backend support |
| Other modeled peripherals | Six LPSPI, two LPI2C, four SWT, three ADC, three eMIOS, eDMA, QSPI, two SAI and CRC are instantiated but untested at board level; MSCM/RTC/MC_RGM/DCM/SXOSC are zero stubs, MC_ME a boot stand-in; no SIUL2 | SIUL2 GPIO/EIRQ, PFC0/PFC1 and ERM0; six LPSPI, two LPI2C, four SWT, three ADC, three eMIOS, one eDMA, one QSPI, two SAI and one CRC model |
| Board test coverage | Two focused qtests: peripheral-map smoke test and GMAC TX | Five GPIO/user-I/O/UART/SPI qtests, four flash/memory/ADC/guest-ISR qtests, eight GMAC qtests, and watchdog reset/pause tests |

### S32K388 in practice

The S32K388 machine is a single-core bootable board with the memory regions and the devices wired in [`hw/arm/s32k388.c`](hw/arm/s32k388.c) and [`hw/arm/s32k388.h`](hw/arm/s32k388.h). The directly exposed functional paths are:

- Cortex-M7 firmware execution, a serial console on LPUART3, and semihosting.
- A FlexIO helper wired to the console UART for a limited UART-loopback use case. This is not a full FlexIO peripheral model.
- Eight FlexCAN instances attached to QEMU CAN buses when configured. The shared model implements basic classic CAN message-buffer RX/TX, filtering and IRQ behavior. It has 32 message buffers with up to 8 data bytes each.
- Two GMAC devices using `TYPE_NPCM_GMAC` with `s32k3-mode` enabled, as on S32K389. One S32K388 qtest covers a GMAC TX smoke path; RX, MDIO, DMA error/reset and queue routing are exercised only on S32K389.
- LPSPI, LPI2C, four SWT, ADC, eMIOS, eDMA, QSPI, SAI and CRC models shared with S32K389 (no S32K388 functional tests).
- Minimal early-boot placeholders for MSCM, RTC, MC_RGM, DCM, SXOSC and MC_ME, plus an unimplemented peripheral aperture. These placeholders can let firmware probe addresses, but they do not supply the actual device behavior.

S32K388 has no SIUL2/pad model, so GPIO-dependent firmware (e.g. `app.referenceApp.elf`, which reads an unimplemented block at `0x4039C064`) can boot but cannot drive or observe pins. Boot-image handling: both boards read the IVT header (tag `0x5AA55AA5`, boot pointer at +0x0C) from flash and use it as the initial VTOR; images without an IVT keep the default `0x402000`.

### S32K389 in practice

The S32K389 machine has a more developed platform baseline and broad device composition in [`hw/arm/s32k389.c`](hw/arm/s32k389.c) and [`hw/arm/s32k389.h`](hw/arm/s32k389.h):

- Four Cortex-M7s are created unconditionally. Additional cores get private ITCM/DTCM aliases while sharing flash, SRAM and peripheral address space. All cores use the same loaded image and initial vector table.
- Memory includes the S32K389 flash/SRAM regions, including the additional SRAM3 bank.
- Twelve FlexCANs, SIUL2 GPIO/EIRQ, LPUART3/FlexIO helper, six LPSPI, two LPI2C, four SWT, three ADC, three eMIOS, 32-channel eDMA, two GMACs, QSPI, two SAI and CRC are instantiated.
- The generic peripherals beneath these names are not all equally complete; the selected behavior and gaps are summarized below.

The multi-core model is useful for bring-up but is not a literal lockstep representation. The header explicitly describes all four CPU objects as independently programmable, including physical cores that may operate as lockstep checkers on real hardware. Peripheral IRQs are connected to core 0's NVIC only; cores 1-3 do not receive peripheral interrupt wiring.

## Functional scope and boundaries

| Peripheral / area | Implemented behavior | Important limits |
|---|---|---|
| SIUL2 / GPIO (S32K389) | 324 GPIO indices; MSCR/IMCR configuration; byte and parallel GPIO data; masked output writes; named QEMU input/output lines; 32 EIRQ edge flags with four grouped IRQ outputs | GPIO mode and EIRQ pad mapping are modeled, but other alternate peripheral functions are not routed through pads. Glitch filters, DMA request output, analog levels, pull/drive properties, and package wiring are not modeled. |
| User controls (S32K389) | Two logical buttons feed SIUL2 pads 0–1; six LED channels observe pads 2–7; ADC external channels 0–1 accept configurable potentiometer samples | QEMU-only provisional mapping, not schematic-verified; LED behavior is digital only, and ADC properties supply sample codes rather than analog voltage. |
| LPUART3 (S32K389) | Existing console model; qtest covers host/guest TX/RX and RDRF interrupt assertion/clear | Immediate character delivery; baud timing, electrical behavior, and complete hardware FIFO/error semantics are not validated. |
| FlexCAN | Message-buffer classic CAN TX/RX, standard/extended ID matching, basic masks, interrupt flags and QEMU CAN-bus connection | No CAN FD; small subset of hardware error/bus-off and timing behavior; only one message-buffer IRQ output is connected per instance. No dedicated S32K3 CAN data-path qtests (S32K388 qtest only checks FlexCAN6/7 register reset). |
| GMAC/EQOS (S32K389) | Three DMA channels per GMAC; descriptor TX/RX including multi-descriptor packets and ring progression; static RX queue mapping; selected MAC filtering; W1C status and per-channel IRQ outputs; simplified synchronous Clause 22 MDIO/PHY at address 0 | These generic PHY banks are not chip-specific TJA1120 models. Dynamic queue selection/MTL arbitration, full VLAN/offload corner cases, Clause 45, real PHY/PCS/RGMII/link negotiation, complete PTP/TSN, and sustained high-load/reset validation remain incomplete. The external-network firmware evidence is narrower than a complete IP-stack test. |
| LIN / TJA1124 | Not implemented; only LPUART3 console exists | No four-channel LIN framing, transceiver state, wake/sleep, or bus model. |
| PMICs (FS26/FS27/PF5020) | Not implemented | No SPI/I2C device attachment, regulator/power-sequencing state, or PMIC safety/fault reporting; physical bus wiring and exact part protocols require board documentation. |
| GMAC (S32K388) | Two GMAC instances in S32K3 mode with host NIC attachment; a qtest covers a TX smoke path | No broad S32K388 EQOS regression suite (RX, MDIO, DMA error, queues). Reuse of the S32K389 tests is the obvious next step. |
| LPSPI (S32K389) | Controller/master transfers through per-instance SSI buses `lpspi0`–`lpspi5`; qtest exchanges an M25P80 JEDEC ID and verifies transfer-complete status/IRQ | Peripheral/target mode, PCS-driven multi-device routing, DMA, timing, circular FIFO behavior, and frames wider than 32 bits are not modeled. |
| Program flash / ECC (S32K389) | PFC0/PFC1 register windows and aliases; PFCR/PFAPR and lock-register behavior; ERM0 PFC channels 17–20 with W1C status, error address, correctable count and IRQs; QEMU-only injection for software fault-path testing | Flash remains ROM-backed. ECC is not generated/stored per codeword, ordinary reads do not detect/correct injected data errors, and uncorrectable reads do not terminate the bus transfer. Program/erase is not modeled. |
| LPI2C | Master FIFO/register behavior and transactions through QEMU's I2C infrastructure | Synchronous/immediate completion rather than cycle-accurate bus timing; DMA requests are not modeled; device-level coverage is absent. |
| ADC | Software-triggered normal conversion sweep; external channels 0 and 1 accept configurable samples (default `0x800`), while other channels return fixed mid-scale; status and selected interrupts | No electrical analog input; values are sample codes supplied through QOM properties. Conversion is immediate. Injected conversions, DMA, watchdog, presampling and calibration behavior are storage-only or unmodeled. |
| eMIOS | Selected autonomous timer/counter modes; virtual-clock CNT progression, match flags and a shared per-instance IRQ | Only a subset of modes is active; external pins/counter buses and detailed output waveforms are absent. The assumed 80 MHz module clock is unverified; interrupt routing is simplified to one shared line. |
| eDMA | 32 software-started channels; TCD field handling; synchronous major-loop guest-memory copies and selected completion/error/IRQ behavior | Peripheral request signaling, scatter/gather, channel linking, minor-loop offsets, modulo, bandwidth and real arbitration are not modeled. Channel IRQ map is called out in source as unverified. |
| SWT | Four timer-backed watchdogs; service/unlock sequences; timeout interrupt and QEMU watchdog action | Keyed service and window-mode enforcement are simplified; stop/debug freeze and full system reset-controller semantics are absent. |
| QSPI | IP-command path interprets LUT read/write operations against an internal 16 MB flash backing store; RX/TX FIFOs and completion status | No AHB memory-mapped flash window, DMA service, NOR erase/status timing, full LUT instruction execution, or signal timing. The model is wired on both boards. |
| SAI | Two S32K389 instances; TX FIFO drains on a virtual timer and exposes selected status/interrupt behavior | No connected audio output or meaningful external RX source; RX remains empty; exact audio framing/timing is simplified. |
| CRC | Register-driven CRC engine | No interrupt; not covered by the board's discovered qtests. |
| Boot / clock / safety glue | Minimal MSCM reads, MC_ME boot-ready stand-ins, clock-generator register storage and an STCU2 placeholder | Clock-generator behavior is not a model; MC_ME values are simplified rather than reset-accurate. STCU2 base/register behavior is explicitly unverified and its status reports a synthetic pass. |

## Verified behavior in this review

The current tree was rebuilt with:

```sh
ninja -C build qemu-system-arm tests/qtest/s32k389-io-test \
  tests/qtest/s32k389-validation-test tests/qtest/s32k389-gmac-test \
  tests/qtest/s32k388-board-test
```

The build completed successfully. The GPIO/UART/SPI qtest executable passed **all 5 tests**:

1. GPIO pad input, output, parallel data, and masked output behavior.
2. EIRQ rising/falling edges, W1C status, and NVIC IRQ delivery.
3. Button-to-GPDI and GPIO-output-to-LED logic-level behavior.
4. UART guest TX, host RX, RDRF status, and IRQ clearing.
5. LPSPI0 JEDEC-ID exchange with an attached M25P80 device, transfer-complete status, and IRQ.

The flash/memory/guest-ISR validation executable passed **all 4 tests**:

1. PFC0/PFC1 reset/configuration and alias-window behavior; simulated single-/multi-bit ECC reports reach ERM status/address/count and IRQs, and W1C clears them.
2. Firmware loading and reads at the first/last bytes of all eight program-flash blocks; reads at data/UTEST flash boundaries; writes/reads at SRAM and TCM boundaries.
3. Configurable ADC0 external-channel samples are returned in ECDR0/1 after a normal conversion.
4. Guest firmware runs under TCG, services a host-injected UART receive interrupt through NVIC IRQ 144, reads the UART DATA register, and writes an ISR marker to SRAM.

The S32K389 GMAC qtest executable also passed **all 8 tests**:

1. EQOS RX packet delivery and descriptor completion.
2. Multi-descriptor RX and ring exhaustion/re-arm behavior.
3. EQOS TX.
4. Multi-descriptor TX.
5. GMAC1 datapath and IRQ wiring.
6. Simplified MDIO/PHY behavior.
7. DMA error, reset and recovery path.
8. DMA channels and RX queue routing.

The S32K388 board qtest executable passed **both tests**: peripheral-map access and GMAC TX smoke behavior.

The watchdog test script passed both live scenarios on this build (re-run after the IVT change):

- `reset`: observed the configured watchdog timeout and QEMU returned to running state.
- `pause`: observed QEMU paused by the watchdog.

Sample firmware smoke run (6-8 s each, no lockup/fatal): all six `ELF/s32k388/*.elf` (including `app.referenceApp.elf`, which hard-faulted before the IVT fix) and all six `ELF/s32k389/*.elf`. `Uart_Example_S32K388.elf` prints its expected message; the other images were checked only for not crashing.

Both S32K388 and S32K389 appear in the built QEMU machine list. These results establish the exercised code paths only. They do **not** establish complete firmware compatibility, silicon conformance, actual flash ECC codeword behavior, S32K388 Ethernet behavior, complete SIUL2 electrical behavior, or system-wide peripheral correctness. The watchdog is tested by a separate script.

## Blockers and material limitations

### Resolved in this revision

1. `scripts/validate_s32k389_spec.py` merge-conflict markers removed; the script runs and passes (FlexCAN0-11 checked via loop; LPI2C/LPSPI/eDMA base checks kept).
2. `scripts/launch_qemu_388.sh` now uses `<repo>/build/qemu-system-arm` (overridable with `QEMU_BIN`).
3. `app.referenceApp.elf` boots on S32K388: both boards now take the initial VTOR from the IVT boot pointer instead of the fixed `0x402000`.
4. The earlier "FlexCAN6/7 missing" and "GMAC S32K3 mode off" findings for S32K388 were stale; both are already in the committed tree.

### Remaining workflow gaps

- S32K388 qtest coverage is narrow (two tests); no boot, UART, CAN, SPI, I2C, ADC, eMIOS, eDMA, QSPI, SAI or CRC tests.
- The validator checks only the S32K389 header; there is no equivalent for `s32k388.h`.
- The IVT/VTOR selection has no dedicated regression test.
- Untracked stray file `scripts/meson-buildoptions.sh.tmp` and Office lock file `~$2k389_management_summary.docx` should be removed or ignored.

### Fidelity / validation blockers

- **Multi-core semantics:** S32K389 creates four independent Cortex-M7s, while real silicon supports lockstep/split-lock configurations. Peripheral IRQ delivery only reaches core 0. Firmware relying on core-specific interrupt routing, core boot controls or hardware lockstep cannot be considered validated.
- **Peripheral coverage gaps:** Many controllers implement only selected register flows. Unsupported operations may be inert, synchronous, storage-only, or report `LOG_UNIMP`; they should not be assumed to behave like devices on silicon.
- **Pin-level and clock-tree integration:** S32K389 now has a basic GPIO/EIRQ pad model, but non-GPIO alternate functions are not routed through pads and electrical behavior, realistic power/clock gating, analog sources, external PHY/PCS/RGMII, and the full clock tree are absent. Several emulated timers use an assumed rate.
- **Non-volatile storage semantics:** Main flash regions remain ROM regions for firmware loading. PFC/ERM registers and test event reporting exist, but real ECC codeword calculation/correction, detection on ordinary flash reads, and flash program/erase sequencing are not modeled. QSPI is a separate simplified IP-command backing store.
- **Runtime evidence is uneven:** GPIO/EIRQ, UART, SPI, PFC/ERM fault reporting, memory boundaries, guest UART ISR execution, and Ethernet have focused qtests; watchdog reset/pause has a focused script. Most other board functions still lack repeatable end-to-end firmware validation.
- **Documentation/integration hygiene:** The current S32K389 implementation follow-up and user-control changes are uncommitted. Integrate only the intended changes on a clean revision and rerun the documented tests before presenting a release snapshot.

## Where each board can be developed further

Ordered by value for firmware bring-up; effort is relative (S/M/L).

### S32K388 (largest gap to S32K389)
| # | Item | Why | Effort |
|---|---|---|---|
| 1 | Add SIUL2 GPIO/EIRQ (reuse `hw/gpio/s32k3_siul2.c`) with S32K388 base/IRQs and a pad count from the S32K388 manual | Reference app and any GPIO firmware read pad registers today from the unimplemented aperture | M |
| 2 | Port S32K389 qtests: UART TX/RX/IRQ, LPSPI→M25P80, ADC, GMAC RX/MDIO/DMA-reset/queues, memory boundaries, guest-ISR | Only 2 tests exist; the models are shared, so most tests port cheaply | S-M |
| 3 | Add PFC/ERM flash-ECC reporting and a validator script for `s32k388.h` against the NXP workbooks | Parity with S32K389; catches wrong bases/IRQs early | M |
| 4 | Replace zero stubs (MSCM, MC_RGM, DCM, RTC, SXOSC) with register-accurate models; make MC_ME reset-accurate | Real SDK startup code polls these; stubs hide init-order bugs | M |
| 5 | Run the six S32K388 ELFs with expected-output checks (UART text, CAN loopback frame, ETH loopback) in CI instead of crash-only smoke | Today only the UART example is verified | S |
| 6 | Investigate the `0x4039C064` read from `referenceApp` and implement whatever block it targets | First unimplemented access the real app hits | S |

### S32K389
| # | Item | Why | Effort |
|---|---|---|---|
| 1 | Route peripheral IRQs to cores 1-3 (per-core NVIC wiring / MSCM routing) and define split-lock vs. independent-core topology | Currently core-0 only; multicore firmware cannot be validated | L |
| 2 | Flash model: writable/erasable P-flash with real ECC codewords and read-time ECC fault (bus error on uncorrectable) | ECC is only a QEMU-injected event today; flash is ROM | L |
| 3 | FlexCAN: CAN FD, bus-off/error counters, per-MB and error IRQ lines, plus CAN data-path qtests | Most-used automotive peripheral with the thinnest tests | M-L |
| 4 | Pin fabric: route LPUART/LPSPI/FlexCAN/GMAC through SIUL2 IMCR/MSCR mux, glitch filters, DMA requests | Only GPIO/EIRQ is routed; alternate functions are unconstrained | M-L |
| 5 | eDMA: peripheral request lines, minor-loop offsets, linking, scatter/gather; LPI2C/LPSPI/ADC DMA | Current eDMA is software-start, synchronous copy only | M-L |
| 6 | GMAC/EQOS: dynamic queue selection, VLAN/checksum offload, PTP/TSN, Clause 45, link-state/PHY (TJA1120) model | Strongest area but advanced features are open | L |
| 7 | Board chips: TJA1124 LIN, TJA1463/TJA144x CAN transceivers, FS26/FS27/PF5020 PMIC on SPI/I2C | Needed for full-board (VDK-style) system tests | M each |
| 8 | Clock tree and reset: real PLL/clock-gating/MC_ME/MC_RGM behaviour, STCU2 (currently a synthetic pass), verified eMIOS/SAI/eDMA IRQ and clock rates | Timers use assumed rates; many IRQ maps flagged "unverified" in source | M-L |
| 9 | Timing: UART baud, SPI clock, ADC conversion time, QSPI AHB window (memory-mapped flash) and erase/status timing | All completions are immediate today | M |
| 10 | Real analog input for ADC (voltage/time-series injection) and calibration/injected/watchdog modes | Only static sample codes | M |

### Cross-cutting
- One device evidence matrix (instantiated / register-accessible / tested data path / silicon-validated) in the repo.
- Unified validator for both headers plus qtest registration for any new S32K388 tests in `tests/qtest/meson.build`.
- Add a qtest for IVT boot-pointer selection (image with IVT at `0x400100` vs. none).
- Commit the pending S32K389 user-I/O/ADC/PFC work on a clean revision and re-run all suites.

## Concise bullet list

- **S32K389:** Four-core board model with broad peripheral inventory; GPIO/EIRQ, UART TX/RX, SPI flash exchange, PFC/ERM ECC event reporting, memory edges, a guest UART ISR, GMAC datapaths, and watchdog actions are demonstrably exercised in focused tests.
- **S32K388:** Single-core board with UART/FlexIO helper, eight classic FlexCANs, two S32K3-mode GMACs, the shared LPSPI/LPI2C/ADC/eMIOS/eDMA/QSPI/SAI/CRC models and boot stubs; two narrow qtests cover mapping (incl. FlexCAN6/7) and GMAC TX.
- **Board user controls:** Two buttons and six LED logic outputs route through a provisional SIUL2 mapping; ADC external channels 0 and 1 return configurable potentiometer sample codes.
- **Newly tested:** Nine S32K389 I/O/validation qtests pass, including the board button/LED and ADC sample paths.
- **Still unimplemented:** Chip-specific TJA1120 PHYs, TJA1463/TJA144x transceiver behavior, TJA1124/LIN channels, and FS26/FS27/PF5020 PMICs. The GMAC/CAN models are not substitutes for those physical-layer and power devices.
- **Strongest tested area:** S32K389 GMAC/EQOS: all 8 qtests passed on the reviewed build, including GMAC1 and three-channel DMA routing.
- **Also tested:** S32K389 watchdog reset and pause paths both passed.
- **Fixed today:** S32K389 map-validation script runs again; S32K388 launcher path corrected; IVT-based VTOR lets `app.referenceApp.elf` boot on S32K388.
- **Main remaining gap:** S32K388 has only two qtests and no SIUL2/PFC/ERM/user-I/O model.
- **Main technical limits:** ECC is a simulated event-reporting path, not codeword-level flash ECC; program/erase, full signal mux/electrical fidelity, non-UART guest ISRs, and core 1-3 IRQ routing remain limited or unmodeled.
- **Bottom line:** The August commitments have corresponding implementations and focused validation at low/moderate software-validation fidelity. Flash ECC is covered by a synthetic ERM event-reporting path, not codeword-level detection/correction. This is not silicon-faithful emulation; peripheral timing, pin fabric, and multi-core behavior limits remain explicit.

## Evidence and source references

- Board definitions and wiring: [`hw/arm/s32k388.c`](hw/arm/s32k388.c), [`hw/arm/s32k388.h`](hw/arm/s32k388.h), [`hw/arm/s32k389.c`](hw/arm/s32k389.c), [`hw/arm/s32k389.h`](hw/arm/s32k389.h).
- GPIO/UART/SPI behavior and validation: [`HANDOFFS/S32K389_GPIO_UART_SPI.md`](HANDOFFS/S32K389_GPIO_UART_SPI.md), [`hw/gpio/s32k3_siul2.c`](hw/gpio/s32k3_siul2.c), [`tests/qtest/s32k389-io-test.c`](tests/qtest/s32k389-io-test.c).
- PFC/ERM model and board validation: [`hw/misc/s32k389_flash.c`](hw/misc/s32k389_flash.c), [`tests/qtest/s32k389-validation-test.c`](tests/qtest/s32k389-validation-test.c).
- Device models and documented scope: [`hw/net/can/s32k3_flexcan.c`](hw/net/can/s32k3_flexcan.c), [`hw/net/npcm_gmac.c`](hw/net/npcm_gmac.c), [`hw/dma/s32k3_edma.h`](hw/dma/s32k3_edma.h), [`hw/adc/s32k3_adc.h`](hw/adc/s32k3_adc.h), [`hw/timer/s32k3_emios.h`](hw/timer/s32k3_emios.h), [`hw/ssi/s32k3_lpspi.h`](hw/ssi/s32k3_lpspi.h), [`hw/ssi/s32k3_qspi.h`](hw/ssi/s32k3_qspi.h), [`hw/audio/s32k3_sai.h`](hw/audio/s32k3_sai.h), [`hw/watchdog/s32k3_swt.h`](hw/watchdog/s32k3_swt.h).
- Test registration and Ethernet tests: [`tests/qtest/meson.build`](tests/qtest/meson.build), [`tests/qtest/s32k389-gmac-test.c`](tests/qtest/s32k389-gmac-test.c), [`scripts/s32k389-watchdog-test.sh`](scripts/s32k389-watchdog-test.sh).
- Map data and validator: [`NXP Manuals/excels/S32K3xx_memory_map.xlsx`](NXP%20Manuals/excels/S32K3xx_memory_map.xlsx), [`NXP Manuals/excels/S32K3xx_interrupt_map.xlsx`](NXP%20Manuals/excels/S32K3xx_interrupt_map.xlsx), [`scripts/validate_s32k389_spec.py`](scripts/validate_s32k389_spec.py).
- Existing project status references: [`VDK_IMPLEMENTATION_ROADMAP.md`](VDK_IMPLEMENTATION_ROADMAP.md), [`HANDOFFS/S32K389_ETHERNET_DEVELOPMENT_STATUS.md`](HANDOFFS/S32K389_ETHERNET_DEVELOPMENT_STATUS.md), [`HANDOFFS/NVIC_VALIDATION.md`](HANDOFFS/NVIC_VALIDATION.md).
- Latest upstream work: [PR #16](https://github.com/KJ-Sagar/qemu_s32k3/pull/16), merged 21 November 2026.
