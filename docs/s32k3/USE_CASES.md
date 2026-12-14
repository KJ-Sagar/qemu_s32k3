# S32K388 / S32K389 QEMU: use cases

Concrete jobs the models support today, with the command to run, what the
result proves, and what it does **not** prove. All commands were run against
the shipped binary; see each board's `DEMO_GUIDE.md` (in the zip packages) for
the full walk-throughs. Nothing here has been compared with silicon.

Shorthand: `Q=build/qemu-system-arm` (in the zip packages: `bin/qemu-system-arm`).

| # | Use case | Boards | Strength |
|---|---|---|---|
| 1 | Bring up firmware before hardware exists | both | functional |
| 2 | Regression-test in CI | both | functional |
| 3 | CAN / CAN FD application and driver development | both | functional, no bus timing detail |
| 4 | Ethernet driver bring-up (EQOS) | both | functional, no PTP/TSN timing |
| 5 | Multicore boot and interrupt routing | both | functional |
| 6 | Lockstep configuration software | both | status only |
| 7 | Watchdog handling | S32K389 scripted, S32K388 register-level | functional |
| 8 | Debug with GDB | both | functional |
| 9 | Customer demo / evaluation | both | see limits |

## 1. Bring up firmware before hardware exists

Run an NXP-style image and watch the console.

```bash
$Q -M s32k388 -display none -nographic -kernel ELF/s32k388/Uart_Example_S32K388.elf
# Hello, This message is sent via Uart!
```

Proves: boot header and vector table selection, clock and pin init sequences
complete, the LPUART console path works. Does not prove: clock rates, timing,
or that unmodelled blocks behave (PLL and FIRC/FXOSC are storage or
unimplemented). Look for `unimplemented` lines with `-d unimp,guest_errors`
to find what the firmware touches that is not modelled.

## 2. Regression-test in CI

```bash
python3 scripts/validate_s32k389_spec.py          # bases/IRQs vs NXP workbooks
python3 scripts/s32k3-elf-smoke.py --machine s32k389   # exit code 0 = all pass, 1 = failure
for t in build/tests/qtest/s32k3*-test build/tests/qtest/s32k389*-test; do
    QTEST_QEMU_BINARY=build/qemu-system-arm $t -k; done
```

Proves: the memory map, IRQ map, boot, peripheral register behaviour and the
sample images' results stay as they are. Add your own ELF to
`scripts/s32k3-elf-smoke.py` with an expected result (symbol value, console
text or return from `main`) to make it a regression gate.

## 3. CAN / CAN FD application and driver development

```bash
$Q -M s32k389 -display none -kernel ELF/s32k389/FlexCAN_Ip_Example_S32K389.elf \
   -object can-bus,id=canbus0 -machine canbus0=canbus0 -serial null \
   -monitor unix:/tmp/mon.sock,server,nowait
# after ~4 s: xp /1xb 0x204003a4 -> 0x0a (10 TX confirmations), 0x204003a5 -> 0x01
```

What the model offers (`s32k3-flexcan-test`, 32 cases on both boards): message
buffers with TX arbitration, RX FIFO and enhanced RX FIFO (with DMA request),
loopback and listen-only modes, CAN FD (BRS/ESI), error counters, bus-off and
recovery, MB and error interrupt lines, bit-timing-paced TX. S32K388 has 8
controllers, S32K389 has 12. With a Linux `vcan0` the guest bus can be bridged
to SocketCAN tools (`-object can-host-socketcan,...`; not run in the packaging
session, no `vcan0` there).

Does not model: bit stuffing, CRC, TDC, ECC, or arbitration against real
bus load. CAN XL is not in the S32K3 reference manual and is not modelled.
Protocol stacks (CANopen, J1939, UDS over ISO-TP) run on top of the frame
transport only if the application's driver is the FlexCAN driver exercised
above; none of those stacks was run here.

## 4. Ethernet driver bring-up (EQOS GMAC)

S32K388: see a frame leave GMAC0.

```bash
$Q -M s32k388 -display none -kernel ELF/s32k388/Eth_InternalLoopback_S32K388.elf \
   -serial null -monitor none -nic user,model=gmac0,id=net0 \
   -object filter-dump,id=f0,netdev=net0,file=/tmp/eth.pcap
# pcap: one 60-byte frame, dst ff:ff:ff:ff:ff:ff, src 66:55:44:33:22:11
```

Qtests on both boards: `s32k3-gmac-datapath-test` (real frames over a socket:
RX/TX, VLAN insert/strip, RX and TX checksum offload, PCP to queue/channel
mapping) and `s32k3-gmac-features-test` (Clause 45 MDIO, PHY
auto-negotiation, RMII vs RGMII status, loopback MMC counters, live PTP time).

Note: the two shipped S32K389 Ethernet ELFs are internal-loopback builds. They
pass the smoke check (`main()` returns, result byte set) but put nothing on the
wire.

Does not model: PTP descriptor timestamps and PPS, 802.1Qbv/Qav behaviour
(register state only), TX scheduling algorithms, dynamic queue selection by
DA/L3-L4, a TJA1120 PHY. Real SOME/IP, DoIP or TCP/IP stacks were not run.

## 5. Multicore boot and interrupt routing

```bash
$Q -M s32k389 -display none -kernel ELF/s32k389/Eth_InternalLoopback_S32K389.elf \
   -serial null -monitor unix:/tmp/mon.sock,server,nowait
# (qemu) info cpus   -> four cortex-m7 CPUs
```

`s32k3-cluster-test` (16 cases, 8 per board) covers: core count, core release
via IVT boot-config, MC_ME and DCM `CPUWAIT`, per-core TCM and aliases, MSCM
interrupt routing, and guest code running on every core. Use
`irq-all-cores=on` to get the manual's IRSPRC reset value (all cores) and
test per-core ISR handling. Limit: all cores run one memory image in QEMU
without cache or bus-contention timing.

## 6. Lockstep configuration software

Add `-machine s32k389,lockstep=on` (or `s32k388`). `DCMROF19` reads
`0x60000000` instead of `0x40000000`, CM7_1 is held as the checker, and CM7_0
gets 64 KB ITCM / 128 KB DTCM. Use it to test boot code that reads the
lockstep status and configures memory accordingly. Limit: there is **no
comparator and no FCCU or reset reaction**, so fault-injection and safe-state
tests cannot be done.

## 7. Watchdog handling

```bash
QEMU_BIN=$Q scripts/s32k389-watchdog-test.sh reset     # reset action
QEMU_BIN=$Q scripts/s32k389-watchdog-test.sh pause     # VM status: paused (watchdog)
```

`Eth_InternalLoopback_S32K389_WatchdogFault.elf` (SWT0) and
`..._WatchdogMulticoreFault.elf` (SWT1..3 as well) stop servicing the
watchdog; with `-watchdog-action pause` the VM pauses and SWT0 reads CR=1,
TO=1. The SWT registers exist on S32K388 but have no scripted test there.

## 8. Debug with GDB

```bash
$Q -M s32k389 -display none -kernel ELF/s32k389/Eth_InternalLoopback_S32K389.elf \
   -serial null -monitor none -gdb tcp::1234 -S &
gdb-multiarch -q ELF/s32k389/Eth_InternalLoopback_S32K389.elf \
   -ex "set architecture arm" -ex "target remote :1234" -ex "break main" -ex continue
```

Stops at `main` in `src/main.c`. Breakpoints, memory inspection and the QEMU
monitor (`xp`, `info registers`, `info cpus`) work as with any QEMU target.

## 9. Customer demo / evaluation

Good for showing: a working boot to console, CAN example results, an Ethernet
frame on the wire (S32K388), four cores and lockstep status, a watchdog
pause, and GDB debugging, all without a board.

Say plainly in a customer setting: the model is functional, not timing- or
silicon-accurate; flash is read-only; the lockstep comparator, PTP/TSN timing,
clock tree and board chips are not modelled; there is no comparison with real
hardware. For VDK-level behaviour see `VDK_IMPLEMENTATION_ROADMAP.md`.
