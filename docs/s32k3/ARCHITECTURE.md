# S32K388 / S32K389 QEMU model: architecture

One document for how the two machines are built, where things live, and how
faithful each part is. Fidelity labels follow
[`S32K3_DEVICE_EVIDENCE_MATRIX.md`](../../S32K3_DEVICE_EVIDENCE_MATRIX.md).

> **Fidelity statement.** Everything is checked against the S32K3xx Reference
> Manual (Rev. 12) and the NXP workbooks in `NXP Manuals/excels/`. Nothing has
> been compared with real silicon.

## 1. Machines

| | `s32k388` | `s32k389` |
|---|---|---|
| Source | `hw/arm/s32k388.c/.h` | `hw/arm/s32k389.c/.h` |
| Cores | 4 x Cortex-M7 (shared cluster) | 4 x Cortex-M7 (shared cluster) |
| Code flash | 4 regions x 2 MB at `0x00400000`, `0x00600000`, `0x00800000`, `0x00A00000` | 8 regions (1/1/2/2/1/1/2/2 MB) at `0x00400000`–`0x00FFFFFF`, 12 MB, two flash controllers |
| Data flash | 128 KB at `0x10000000` | 256 KB at `0x10000000` |
| UTEST NVM | `0x1B000000` | `0x1B000000`, 8 KB |
| SRAM | standby 64 KB `0x20400000`, SRAM0 192 KB `0x20410000`, SRAM1 256 KB `0x20440000`, SRAM2 256 KB `0x20480000` | standby 64 KB `0x20400000`, SRAM0 448 KB `0x20410000`, SRAM1 512 KB `0x20480000`, SRAM2 512 KB `0x20500000`, SRAM3 384 KB `0x20580000` |
| FlexCAN | 8 | 12 (instances 8–11 are S32K389-only) |
| GMAC (EQOS) | 2 | 2 |
| Watchdogs (SWT) | 4 | 4 |

Flash is ROM-backed on both: no program or erase, no ECC codewords.

Machine options (both boards):

| Option | Effect |
|---|---|
| `-machine s32k38x,lockstep=on` | CM7_1 becomes the checker of CM7_0; CM7_0 TCMs double |
| `-machine s32k38x,irq-all-cores=on` | MSCM IRSPRC reset value becomes the RM's `0xF` (see 3) |
| `-machine s32k38x,canbusN=<id>` | Connect FlexCAN instance N to a QEMU `can-bus` object (one link per instance: 8 on S32K388, 12 on S32K389; not shown by `-M ...,help`) |

## 2. Core cluster (`hw/arm/s32k3_cluster.c`)

Both boards use one shared cluster builder.

- Four CM7 cores, CM7_0..CM7_3. CM7_0 runs from reset; CM7_1..3 are held in
  reset until released by one of: the IVT boot-config word (`CM7_n_ENABLE`
  bits, per-core start addresses), MC_ME `PRTN0_COREn_PCONF[CCE]` with
  `PRTN0_COREn_ADDR`, or DCM `CPUWAIT`.
- Per-core TCM when decoupled: 32 KB ITCM, 64 KB DTCM, at local addresses
  `0x00000000` / `0x20000000`, and system-bus aliases at `0x11000000 +
  0x400000*n` (ITCM) and `0x21000000 + 0x400000*n` (DTCM).
- Boot: the IVT tag `0x5AA55AA5` and the pointer at +0x0C select the initial
  VTOR (tested in `s32k388-boot-header-test` / `s32k389-boot-header-test`).
- Lockstep (`lockstep=on`): CM7_1 is the checker of CM7_0 and never runs.
  CM7_0 gets 64 KB ITCM / 128 KB DTCM. `DCMROF19[29]`, MSCM `CPxCFG2` and
  the DCMROD3 RCCU1 alarm report it. **Only the status is modelled**: there is
  no comparator, no FCCU or reset reaction, and the permanent CM7_2 checker
  pair is not a second CPU.

## 3. Interrupts

- Peripheral IRQ lines go through the MSCM interrupt router
  (`IRSPRCn`, `hw/misc/s32k3_sysregs.c`) into the NVIC of each enabled core.
- Deviation: IRSPRC resets to `0x1` (core 0 only), not the RM's `0xF`. QEMU
  starts all cores on one image, and `0xF` would run every ISR on every core.
  `irq-all-cores=on` restores the RM value; firmware can route per IRQ.
- IRQ numbers come from `S32K3xx_interrupt_map.xlsx` and are checked by
  `scripts/validate_s32k38{8,9}_spec.py`. Examples (S32K389): SWT0 42,
  LPUART3 144, FlexCAN0 MB 110, LPSPI0 165, ADC0 180, GMAC0 224 (channel
  TX/RX lines 225–230).

## 4. Peripheral map (base addresses, S32K389)

| Block | Base | Notes |
|---|---|---|
| SWT0 / SWT1 / SWT2 / SWT3 | `0x40270000` / `0x4046C000` / `0x40470000` / `0x40070000` | watchdog action via `-watchdog-action` |
| MSCM | `0x40260000` | RM table + interrupt router |
| eDMA | mgmt `0x4020C000`, channels `0x40210000` | software-started only |
| MC_ME | `0x402DC000` | RM-table model, key sequence, core release |
| DCM | `0x402AC000` | lockstep status in `DCMROF19` |
| SIUL2 | `0x40290000` | GPIO + 32 EIRQ; no pin mux routing |
| LPUART3 (console) | `0x40334000` | 16 LPUARTs; IRQ = 141 + n |
| LPSPI0 | `0x40358000` | 6 instances |
| LPI2C0 | `0x40350000` | 2 instances |
| FlexCAN0..7 | `0x40304000` + `0x4000*n` | FlexCAN8..11 at `0x40570000` + `0x4000*(n-8)` (S32K389) |
| ADC0 / ADC1 / ADC2 | `0x400A0000` / `0x400A4000` / `0x400A8000` | static sample codes |
| eMIOS0 / 1 / 2 | `0x40088000` / `0x4008C000` / `0x40090000` | |
| GMAC0 / GMAC1 | `0x40484000` / `0x40488000` | EQOS model |
| QuadSPI | `0x404CC000` | registers plus a read-only ARDB buffer at `0x68000000`; no memory-mapped flash (AHB) window; IRQ number is a placeholder |
| SAI0 / SAI1 | `0x4036C000` / `0x404DC000` | |
| STCU2 | `0x403A0000` | register level; BIST engines not emulated |
| Configuration_GPR (`0x4039C064`) | `0x4039C000` | `CONFIG_REG_GPR` |

S32K388 uses the same bases for blocks it shares; differences are listed in
`hw/arm/s32k388.h` and checked by `validate_s32k388_spec.py`.

## 5. Device models

| Area | Source | Summary |
|---|---|---|
| UART | `hw/char/s32k3_uart.c` | LPUART, internal loopback (`LOOPS`), TX IRQ, delivered immediately (no baud timing) |
| FlexIO | `hw/char/s32k3_flexio_uart.c` | UART helper for the LpuartFlexio sample; not a FlexIO model |
| SPI | `hw/ssi/s32k3_lpspi.c` | LPSPI; LPSPI0 tested against an M25P80 flash |
| ADC | `hw/adc/s32k3_adc.c` | static sample codes; no analog input or calibration |
| FlexCAN | `hw/net/can/s32k3_flexcan.c` | CAN FD, RX FIFO / enhanced RX FIFO, loopback / listen-only, error counters, bus-off, bit-timing-paced TX, MB and error IRQ lines |
| GMAC | `hw/net/npcm_gmac.c` | EQOS compatibility mode: descriptor DMA, 3 channels, VLAN, checksum offload, PCP-to-queue-to-channel mapping, Clause 45 MDIO, PHY auto-negotiation, RMII/RGMII status |
| Flash controllers | `hw/misc/s32k389_flash.c` | PFC + ERM with QEMU-only ECC injection registers |
| System blocks | `hw/misc/s32k3_sysregs.c` + generated tables | MSCM, MC_RGM, DCM, RTC, SXOSC, MC_ME, STCU2, Configuration_GPR from RM tables |
| GPIO | `hw/gpio/s32k3_siul2.c`, `s32k389_user_io.c` | SIUL2; QEMU panel buttons and LEDs (pad numbers provisional) |
| Others | `hw/dma`, `hw/timer`, `hw/watchdog` | eDMA, eMIOS, SWT |

Not modelled (see the evidence matrix for the full list): PTP descriptor
timestamps and PPS, EST/CBS/FPE behaviour, TX scheduling algorithms (SP, WRR,
WFQ, DWRR), dynamic DA/L3-L4 queue selection, CAN bit stuffing/CRC/TDC/ECC,
CAN XL (not in the S32K3 RM), the clock tree and PLLs, flash program/erase,
board chips (TJA1120, TJA1124, CAN transceivers, PMICs).

## 6. Verification layout

| Layer | Where | What it proves |
|---|---|---|
| Spec validators | `scripts/validate_s32k38{8,9}_spec.py` | bases and IRQs match the NXP workbooks |
| qtests, per board | `tests/qtest/s32k38{8,9}-*-test.c` | boot header, I/O, memory boundaries, flash ECC reporting, GMAC |
| qtests, shared | `tests/qtest/s32k3-*-test.c` | cluster, sysregs, LPUART, FlexCAN, GMAC features and datapath (run on both machines) |
| ELF smoke | `scripts/s32k3-elf-smoke.py` | each sample ELF in `ELF/` reaches its expected result |
| Watchdog script | `scripts/s32k389-watchdog-test.sh` | SWT0 reset and pause actions |

## 7. Extending the model

1. Add the device model under `hw/`, register it in the board file and the
   `meson.build`/`Kconfig` for its directory.
2. Take base address and IRQ from the workbooks; extend the matching
   `validate_*` script.
3. Add a qtest; register it in `tests/qtest/meson.build`.
4. Update the evidence matrix row; do not claim a level the tests do not show.
5. Regenerate system-register tables with
   `scripts/gen_s32k3_sysreg_tables.py` if the RM table changes.
