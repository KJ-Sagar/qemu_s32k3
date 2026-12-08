# S32K389 GPIO, UART, SPI, and flash validation

## Scope and status

> Superseded for the board-wide picture by `S32K388_S32K389_STATUS_REPORT.md` and `S32K3_DEVICE_EVIDENCE_MATRIX.md`. The S32K388 board now has the same SIUL2/flash-controller/UART/SPI/ADC/GMAC test coverage (`tests/qtest/s32k388-*`), and S32K389 peripheral IRQs are routed through the MSCM router (IRSPRC).

The S32K389 board now instantiates SIUL2 at `0x40290000`, alongside its
existing LPUART3 console, six LPSPI controllers, and dual program-flash
controllers with ERM0 reporting. Focused qtests exercise GPIO input/output,
edge interrupts through the NVIC, UART host/guest communication, an SPI
transaction with QEMU's M25P80 flash model, PFC/ERM event reporting, memory
region boundaries, a guest UART interrupt handler, and the board's buttons,
LED channels, and potentiometer sample inputs.

This is a low-to-moderate fidelity software-validation model, not an electrical
or cycle-accurate simulation. The GPIO data path and external interrupt logic
are modeled; the UART and SPI controllers remain device-level models and are
not routed through the pad mux.

## SIUL2/GPIO

The model provides 324 pad indices and the S32K389 GPIO register windows:

| Register block | Offset from SIUL2 base | Modeled behavior |
|---|---:|---|
| DISR0, DIRER0, DIRSR0, IREER0, IFEER0, IFER0 | `0x010`–`0x038` | External edge status, enable, selection, and edge polarity |
| MSCR0–MSCR323 | `0x240`–`0x74c` | GPIO input/output enable and pad mux selection |
| IMCR0–IMCR559 | `0xa40`–`0x12fc` | Input mux configuration storage; EIRQ mux values are functional |
| GPDO / GPDI | `0x1300` / `0x1500` | Byte-wide GPIO output latch and input sampling |
| PGPDO0–PGPDO19 / PGPDI0–PGPDI19 | `0x1700` / `0x1740` | Parallel output and input |
| MPGPDO0–MPGPDO19 | `0x1780` | 32-bit mask-and-data output writes |

For GPIO operation, MSCR `SSS` must select GPIO (zero); bit 19 enables the
input buffer and bit 21 enables the output buffer. Parallel registers use the
manual's reversed bit order within each 16-pad group. Byte register addresses
also follow the manual's reversed four-byte ordering; absent GPIO data
registers for indices 38, 39, and 141 are left unmapped.

The model exposes named QEMU GPIO arrays `gpio-in` and `gpio-out`, each with
324 lines. Guest input is sampled by GPDI/PGPDI when IBE is enabled; GPIO
output data is observable on `gpio-out` when OBE is enabled. Output latch
reads and masked writes are supported.

For EIRQ0–31, IMCR528–IMCR559 select one of five pad alternatives according
to the S32K389 IOMUX mapping. Rising and falling edges set DISR0 flags
independently of DIRER0; flags clear on write-one. Enabled interrupt requests
are ORed in groups of eight to IRQ outputs 0–3, connected to NVIC IRQs 53–56.
DIRSR0 selection of DMA requests does not produce a DMA request in this
model. IFER0 is retained for readback, but glitch filtering and IFMCR/IFCPR
timing are not implemented. Non-GPIO alternate peripheral functions, analog
behavior, pulls, pad drive/electrical properties, and package-level wiring are
not simulated.

## Board user controls

The board instantiates a QEMU-only user-I/O device with two logical button
inputs and six LED outputs (two RGB LEDs). Buttons 0 and 1 feed SIUL2 GPIO pad
indices 0 and 1; LED channels 0 through 5 observe GPIO output pads 2 through
7. These pad assignments are provisional QEMU panel wiring and are **not**
verified against the physical board schematic. Button levels are passed
directly through (level 1 is asserted); LED outputs are logic-level only and
do not model current, color mixing, or electrical characteristics.

ADC external channels 0 and 1 accept configurable potentiometer samples,
defaulting to mid-scale. For example:

```sh
qemu-system-arm -machine s32k389 \
  -global s32k3-adc.pot0-sample=291 \
  -global s32k3-adc.pot1-sample=2748
```

The values are 12-bit conversion codes, not analog voltages. Other ADC
channels still return the fixed mid-scale sample. The qtests validate button
to GPDI, GPIO output to LED logic level, and the two ADC conversion results.
The physical pad/channel assignments still need schematic confirmation.

## Physical-board devices not modeled as chips

The physical board's dual TJA1120 Ethernet PHYs, TJA1463/TJA144x CAN
transceivers, quad TJA1124 LIN transceiver, and FS26/FS27/PF5020 PMICs are
not yet represented by chip-specific QEMU models:

- The two S32K389 GMACs have a simplified internal Clause 22 PHY register
  bank. This does not model TJA1120 Clause 45/automotive Ethernet PHY
  behavior, link negotiation, or the physical Ethernet interface.
- FlexCAN instances can connect to QEMU CAN buses, which represent the
  logical CAN network. The board does not model TJA transceiver modes,
  standby/wake behavior, physical faults, or CAN-FD controller behavior;
  the current FlexCAN model supports classic CAN frames up to 8 bytes.
- The board currently instantiates LPUART3 as a console, not four LIN
  channels. There is no TJA1124 LIN framing, wake/sleep, or bus-level model.
- No FS26/FS27 SPI or PF5020 I2C device is attached. Power sequencing,
  regulator state, watchdog/safety status, and PMIC fault reporting are not
  simulated. Exact bus/pin wiring and device register protocols require
  verified board documentation before a chip-specific model can be claimed.

## LPUART3

- Base: `0x40334000`; IRQ: 144.
- The board's serial backend is `serial0` / `serial_hd(0)`.
- TX is validated from guest DATA writes to the host serial socket.
- RX is validated from host socket input to guest DATA reads, including
  RDRF/receiver interrupt assertion and clearing.

The current UART model delivers characters immediately. Baud-rate timing,
electrical signal behavior, and complete hardware FIFO/error semantics are
outside the model's validated scope.

## Program flash controllers and ECC reporting

- PFC0 is mapped at `0x40268000` with its alternate window at `0x4026c000`;
  PFC1 is mapped at `0x40068000` with its alternate window at `0x4006c000`.
  Each window is 16 KiB, matching the S32K389 memory map.
- The model supports PFC configuration registers PFCR0–PFCR4, access
  protection PFAPR, program/erase address register readback, and the documented
  sector/super-sector locking register reset values and storage.
- ERM0 is mapped at `0x4025c000`. Its channel 17–20 configuration/status bits,
  error addresses, correctable error counters, W1C clearing, and single-/multi-
  bit error IRQs are implemented. The IRQ outputs connect to NVIC IRQs 36 and
  37, respectively.
- As the ROM-backed flash array does not carry ECC codewords, the model
  provides an explicit QEMU-only event injection extension for driver testing.
  Write a physical error address to `PFCx + 0xff0`, then write `1` for a
  simulated single-bit correction or `2` for a simulated non-correctable
  multi-bit event to `PFCx + 0xff4`; add bit 8 to select port 1. This updates
  the corresponding ERM status/address/count and interrupt path.
- The extension reports an ECC event; it does not corrupt or correct flash
  data, perform SECDED codeword checks, abort a real flash read, or emulate
  program/erase sequencing. These are explicit fidelity limits, not silicon
  behavior.

## LPSPI

- LPSPI0–5 are instantiated at the board's configured MMIO addresses and
  connected to their respective IRQs.
- Each controller exposes an SSI bus named `lpspi0` through `lpspi5`.
- External SSI peripherals can be attached by bus name, for example:

  ```sh
  qemu-system-arm -machine s32k389 \
    -device m25p80,bus=lpspi0
  ```

- The qtest runs a 4-byte JEDEC-ID command against the attached M25P80 model
  and checks the received bytes, transfer-complete status, and IRQ 165.

Controller/master transfers use synchronous SSI calls and four-word FIFOs.
Peripheral/target mode, multi-device PCS routing, DMA requests, circular FIFO
behavior, frames wider than 32 bits, and realistic clock timing are not
implemented.

## Validation

Build and run the focused qtests:

```sh
ninja -C build qemu-system-arm tests/qtest/s32k389-io-test \
  tests/qtest/s32k389-validation-test tests/qtest/s32k389-gmac-test
QTEST_QEMU_BINARY=build/qemu-system-arm build/tests/qtest/s32k389-io-test
QTEST_QEMU_BINARY=build/qemu-system-arm build/tests/qtest/s32k389-validation-test
QTEST_QEMU_BINARY=build/qemu-system-arm build/tests/qtest/s32k389-gmac-test
```

The I/O suite has five tests: GPIO register/signal behavior, EIRQ edge and
NVIC behavior, user buttons and LED outputs, serial UART TX/RX and IRQ
behavior, and LPSPI-to-flash transfer and IRQ behavior. The validation suite
has four tests: PFC/ERM ECC event reporting, flash/memory region edge
accesses, configurable potentiometer ADC samples, and Cortex-M7 guest ISR
execution. For the ISR test, guest code enables UART IRQ 144, receives a host
serial byte, reads the UART data register in its ISR, and writes a marker to
SRAM; the qtest runs the guest under TCG. The existing S32K389 GMAC suite has
eight tests.

## August commitment check

| Commitment | Current evidence |
|---|---|
| CPU and Flash/SRAM minimum boot | CPU and memory regions are present; firmware loading and board startup are supported. Main program-flash reads are ROM-backed. |
| GPIO, UART, SPI, and NVIC | Basic board-level paths now have dedicated qtests; GPIO edge IRQ, UART IRQ, and LPSPI IRQ reach NVIC inputs. |
| Flash/ECC behavior | PFC0/PFC1 and ERM0 registers, channel 17–20 status/address/count behavior, W1C clearing, and IRQ delivery are modeled and tested using a QEMU-only ECC event injector. Actual codeword correction/detection and flash-read error termination are not modeled. |
| Sanity validation of memory, protocol, signals, and interrupts | Tests cover flash-block and SRAM/TCM boundaries, UART protocol bytes, SPI JEDEC-ID exchange, GPIO input/output and EIRQ, PFC/ERM IRQ reporting, and a guest UART ISR executing through the Cortex-M7 NVIC. |
| Five low/moderate-fidelity peripherals and technical documentation | The board has more than five device models, but fidelity is uneven; this note and the status report document modeled behavior and limits. |

The August commitments now have low-to-moderate-fidelity board implementations
and targeted validation. This is not silicon-faithful emulation: real flash
ECC codeword handling, flash program/erase, full pad routing, and system-wide
interrupt validation remain outside the model.
