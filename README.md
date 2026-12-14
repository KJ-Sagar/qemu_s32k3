# QEMU S32K388 / S32K389 board models

QEMU 11.0.50 fork with two NXP automotive MCU machines, `s32k388` and
`s32k389` (4 x Cortex-M7 each), for running S32K3 firmware before hardware is
available. (The upstream QEMU readme is in [`README.rst`](README.rst).)

> **Fidelity statement.** The models are checked against the S32K3xx
> Reference Manual (Rev. 12) and the NXP workbooks in `NXP Manuals/excels/`.
> **Nothing has been compared with real silicon.** Most peripheral timing is
> immediate (no baud, ADC or SPI timing), flash is ROM-backed, and lockstep is
> status-only.

## Start here

| I want to... | Read |
|---|---|
| Understand how the machines are built | [`docs/s32k3/ARCHITECTURE.md`](docs/s32k3/ARCHITECTURE.md) |
| See what is modelled, tested and unmodelled, per device | [`S32K3_DEVICE_EVIDENCE_MATRIX.md`](S32K3_DEVICE_EVIDENCE_MATRIX.md) |
| See current status, deviations and open issues | [`S32K388_S32K389_STATUS_REPORT.md`](S32K388_S32K389_STATUS_REPORT.md) |
| Run it for a concrete job (CAN stack, Ethernet, watchdog, ...) | [`docs/s32k3/USE_CASES.md`](docs/s32k3/USE_CASES.md) |
| Find where to go next with the model | [`VDK_IMPLEMENTATION_ROADMAP.md`](VDK_IMPLEMENTATION_ROADMAP.md) |
| Read the engineering notes | [`HANDOFFS/`](HANDOFFS) (working notes; each starts with a status banner) |

Ready-to-run packages (prebuilt binary, sample ELFs, tests, demo guide) are
produced per board as `s32k388-qemu.zip` and `s32k389-qemu.zip`.

## Build

```bash
mkdir -p build && cd build
../configure --target-list=arm-softmmu
ninja qemu-system-arm
# qtests for the S32K3 boards
ninja tests/qtest/s32k388-board-test tests/qtest/s32k389-io-test   # etc.
```

`build/` is not tracked in git.

## Run

```bash
build/qemu-system-arm -M s32k388 -display none -nographic \
    -kernel ELF/s32k388/Uart_Example_S32K388.elf
# Hello, This message is sent via Uart!

scripts/launch_qemu_389.sh --ethernet user --can internal ELF/s32k389/Eth_InternalLoopback_S32K389.elf
```

`-M help | grep s32k38` lists the machines; `-M s32k389,help` lists the options
(`lockstep=on`, `irq-all-cores=on`). CAN buses are attached per controller with
`-machine canbus0=<id>`, `canbus1=<id>`, ... (not shown in the help output).

## Test

```bash
python3 scripts/validate_s32k388_spec.py     # bases/IRQs vs NXP workbooks
python3 scripts/validate_s32k389_spec.py
python3 scripts/s32k3-elf-smoke.py --machine s32k388   # run each sample ELF, check result
python3 scripts/s32k3-elf-smoke.py --machine s32k389
for t in build/tests/qtest/s32k3*-test; do QTEST_QEMU_BINARY=build/qemu-system-arm $t -k; done
```

The validators need `openpyxl`; the smoke runner needs `nm`.

## Layout

| Path | Contents |
|---|---|
| `hw/arm/s32k388.*`, `s32k389.*`, `s32k3_cluster.*` | Boards and the shared four-core cluster |
| `hw/{char,ssi,adc,dma,timer,watchdog,gpio,misc,net}/s32k3*` | Device models (FlexCAN in `hw/net/can/`, GMAC in `hw/net/npcm_gmac.c`) |
| `tests/qtest/s32k38*-test.c`, `s32k3-*-test.c` | Per-board and shared qtests |
| `ELF/s32k388`, `ELF/s32k389` | NXP sample firmware used by the smoke runner |
| `scripts/` | Validators, ELF smoke runner, launchers, watchdog test |
| `NXP Manuals/` | Workbooks used by the validators (the RM PDF is also kept here) |
| `docs/s32k3/` | Architecture and use-case documents |
| `docs/reference/` | Earlier Word summaries (management summary, QEMU vs real architecture) |

## Known limits

Not modelled: flash program/erase and ECC codewords, PTP descriptor
timestamps and PPS, EST/CBS/FPE behaviour, TX scheduling (SP/WRR/WFQ/DWRR),
dynamic DA/L3-L4 queue selection, CAN bit stuffing/CRC/TDC/ECC, CAN XL (not in
the S32K3 RM), clock tree and PLLs, lockstep comparator, board chips (TJA1120,
TJA1124, CAN transceivers, PMICs), analog ADC input. VDK-level behaviour is
not available. See the evidence matrix for the complete list.
