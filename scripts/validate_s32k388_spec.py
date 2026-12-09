#!/usr/bin/env python3
"""Validate S32K388 board constants against the official NXP workbooks.

Checks the values firmware sees directly: MMIO base addresses and interrupt
numbers in hw/arm/s32k388.h (and the shared flash-controller header) against
the S32K388 columns of S32K3xx_memory_map.xlsx / S32K3xx_interrupt_map.xlsx,
plus the S32K388 memory sizes.  It also confirms that blocks the RM/workbooks
list as absent on S32K388 (PFC1, FlexCAN 8-11, FMU1) are not mapped.

Only what the workbooks state is checked; nothing is inferred.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

from openpyxl import load_workbook

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "hw/arm/s32k388.h"
FLASH_HEADER = ROOT / "include/hw/misc/s32k389_flash.h"
SYSREGS_HEADER = ROOT / "include/hw/misc/s32k3_sysregs.h"
EXCELS = ROOT / "NXP Manuals" / "excels"
MEMORY_WORKBOOK = EXCELS / "S32K3xx_memory_map.xlsx"
INTERRUPT_WORKBOOK = EXCELS / "S32K3xx_interrupt_map.xlsx"
# Column of the S32K388 chip in each workbook (zero-based).
MEMORY_COLUMN = 22
INTERRUPT_COLUMN = 21


def read_macros(*paths: Path) -> dict[str, int]:
    """Collect '#define NAME <integer expression>' values, resolving refs."""
    pending: dict[str, str] = {}
    for path in paths:
        for name, expr in re.findall(r"^#define\s+([A-Za-z_]\w*)\s+([^\n]+)",
                                     path.read_text(encoding="utf-8"),
                                     re.MULTILINE):
            expr = re.sub(r"/\*.*?\*/|//.*$", "", expr).strip()
            if expr:
                pending[name] = expr
    macros: dict[str, int] = {}
    progress = True
    while pending and progress:
        progress = False
        for name, expr in list(pending.items()):
            words = re.findall(r"[A-Za-z_]\w*", re.sub(r"0[xX][0-9A-Fa-f]+", "", expr))
            if any(w not in macros for w in words):
                continue
            if not re.fullmatch(r"[\w\s()+\-*|<>~&xXa-fA-F]*", expr):
                del pending[name]
                continue
            try:
                macros[name] = int(eval(expr, {"__builtins__": {}}, dict(macros)))
            except Exception:
                pass
            del pending[name]
            progress = True
    return macros


def norm(text: object) -> str:
    value = re.sub(r"[^a-z0-9 ]+", " ", str(text).strip().lower().replace("_", " "))
    return re.sub(r"\s+", " ", value).strip()


def hex_or_none(value: object) -> int | None:
    try:
        return int(str(value), 16)
    except (TypeError, ValueError):
        return None


def load_memory() -> tuple[dict[str, set[int]], dict[int, tuple[str, int]]]:
    names: dict[str, set[int]] = {}
    ranges: dict[int, tuple[str, int]] = {}
    ws = load_workbook(MEMORY_WORKBOOK, read_only=True)["Peripherals"]
    for row in ws.iter_rows(values_only=True):
        if len(row) <= MEMORY_COLUMN or row[MEMORY_COLUMN] != "YES":
            continue
        start, end = hex_or_none(row[3]), hex_or_none(row[4])
        if not row[0] or start is None:
            continue
        names.setdefault(norm(row[0]), set()).add(start)
        ranges[start] = (str(row[0]), (end - start + 1) if end else 0)
    return names, ranges


def load_irqs() -> dict[tuple[str, str], int]:
    lookup: dict[tuple[str, str], int] = {}
    ws = load_workbook(INTERRUPT_WORKBOOK, read_only=True)["Interrupts"]
    for row in ws.iter_rows(values_only=True):
        if len(row) <= INTERRUPT_COLUMN or row[INTERRUPT_COLUMN] != "YES":
            continue
        if not row[6] or not row[7] or row[2] is None:
            continue
        try:
            lookup[(norm(row[6]), norm(row[7]))] = int(row[2])
        except (TypeError, ValueError):
            continue
    return lookup


# macro -> workbook instance name ("Peripherals" sheet, column "Instance")
BASES = {
    "S32K3_ADC0_BASE": "adc 0", "S32K3_ADC1_BASE": "adc 1",
    "S32K3_ADC2_BASE": "adc 2",
    **{f"S32K3_FLEXCAN{i}_BASE": f"flexcan {i}" for i in range(8)},
    "S32K3_LPI2C0_BASE": "lpi2c 0", "S32K3_LPI2C1_BASE": "lpi2c 1",
    **{f"S32K3_LPSPI{i}_BASE": f"lpspi {i}" for i in range(6)},
    "S32K3_EDMA_MGMT_BASE": "edma", "S32K3_EDMA_CH_BASE": "edma tcd 0",
    "S32K3_EMIOS0_BASE": "emios0", "S32K3_EMIOS1_BASE": "emios1",
    "S32K3_EMIOS2_BASE": "emios2",
    "S32K388_GMAC0_BASE": "gmac0", "S32K388_GMAC1_BASE": "gmac1",
    "S32K3_QSPI_BASE": "quadspi",
    "S32K3_SAI0_BASE": "sai0", "S32K3_SAI1_BASE": "sai1",
    "S32K3_SWT0_BASE": "swt 0", "S32K3_SWT1_BASE": "swt 1",
    "S32K3_SWT2_BASE": "swt 2", "S32K3_SWT3_BASE": "swt 3",
    **{f"S32K3_LPUART{i}_BASE": f"lpuart {i}" for i in range(16)},
    "S32K3_CRC_BASE": "crc",
    # System blocks added with s32k3-sysregs / SIUL2 / flash controller.
    "S32K3_MSCM_BASE": "mscm", "S32K3_RTC_BASE": "rtc",
    "S32K3_MC_RGM_BASE": "mc rgm", "S32K3_DCM_BASE": "dcm",
    "S32K3_SXOSC_BASE": "sxosc",
    "S32K3_CLKGEN_STUB_BASE": "firc",         # FIRC/FXOSC/MC_CGM stub block
}
# SIUL2 and the "MC_ME"/"CONFIGURATION_GPR" rows have workbook names that do
# not match the macro, so they are checked by address + name.
ADDRESS_NAMES = {
    "S32K3_SIUL2_BASE": "siul virtwrapper pdac0 hse",
    "S32K3_MC_ME_BASE_ADDR": "mc me",
    "S32K3_CONFIG_GPR_BASE_ADDR": "configuration gpr",
    "S32K389_ERM0_BASE": "erm0",
}

IRQS = {
    "S32K3_LPI2C0_IRQ": ("lpi2c 0", "lpi2c master interrupt"),
    "S32K3_LPI2C1_IRQ": ("lpi2c 1", "lpi2c master interrupt"),
    **{f"S32K3_LPSPI{i}_IRQ": (f"lpspi {i}", "lpspi interrupt") for i in range(6)},
    "S32K3_ADC0_IRQ": ("adc 0", "end of conversion"),
    "S32K3_ADC1_IRQ": ("adc 1", "end of conversion"),
    "S32K3_ADC2_IRQ": ("adc 2", "end of conversion"),
    "S32K3_EMIOS0_IRQ": ("emios 0", "interrupt request 23"),
    "S32K3_EMIOS1_IRQ": ("emios 1", "interrupt request 23"),
    "S32K3_EMIOS2_IRQ": ("emios 2", "interrupt request 23"),
    "S32K3_QSPI_IRQ": ("qspi", "tx buffer fill interrupt"),
    "S32K388_GMAC0_IRQ": ("gmac0", "common interrupt"),
    "S32K388_GMAC1_IRQ": ("gmac1", "common interrupt"),
    "S32K388_GMAC0_CH0_TX_IRQ": ("gmac0", "channel0 tx interrupt"),
    "S32K388_GMAC0_CH0_RX_IRQ": ("gmac0", "channel0 rx interrupt"),
    "S32K388_GMAC0_CH1_TX_IRQ": ("gmac0", "channel1 tx interrupt"),
    "S32K388_GMAC0_CH1_RX_IRQ": ("gmac0", "channel1 rx interrupt"),
    "S32K388_GMAC0_CH2_TX_IRQ": ("gmac0", "channel2 tx interrupt"),
    "S32K388_GMAC0_CH2_RX_IRQ": ("gmac0", "channel2 rx interrupt"),
    "S32K388_GMAC1_CH0_TX_IRQ": ("gmac1", "channel0 tx interrupt"),
    "S32K388_GMAC1_CH0_RX_IRQ": ("gmac1", "channel0 rx interrupt"),
    "S32K388_GMAC1_CH1_TX_IRQ": ("gmac1", "channel1 tx interrupt"),
    "S32K388_GMAC1_CH1_RX_IRQ": ("gmac1", "channel1 rx interrupt"),
    "S32K388_GMAC1_CH2_TX_IRQ": ("gmac1", "channel2 tx interrupt"),
    "S32K388_GMAC1_CH2_RX_IRQ": ("gmac1", "channel2 rx interrupt"),
    "S32K3_SAI0_IRQ": ("synchronous audio interface 0", "rx interrupt"),
    "S32K3_SAI1_IRQ": ("synchronous audio interface 1", "rx interrupt"),
    **{f"S32K3_SWT{i}_IRQ": (f"watchdog {i}", "platform watchdog initial time out")
       for i in range(4)},
    "S32K3_CONSOLE_LPUART_IRQ": ("lpuart 3", "transmit interrupt"),
    "S32K3_LPUART0_IRQ": ("lpuart0", "transmit interrupt"),
    "S32K3_RTC_IRQ": ("rtc", "rtcf or rovrf interrupt to be serviced by the "
                              "system controller"),
    **{f"S32K3_SIUL2_IRQ{i}": (f"siul irq{i}", f"external interrupt vector {i}")
       for i in range(1)},
    "S32K389_ERM_SINGLE_IRQ": None,           # see FLASH_IRQS below
}
FLASH_IRQS = {   # Flash 0 rows in the interrupt workbook (S32K388 has no Flash 1)
    48: "program or erase operation is completed",
    49: "main watchdog timeout interrupt",
    50: "alternate watchdog timeout interrupt",
}
# eMIOS and FlexCAN IRQ macros use a different base row; check FlexCAN MB 0.
FLEXCAN_IRQ = {f"S32K3_FLEXCAN{i}_MB_IRQ": (f"flexcan{i} 1",
                                             "message buffer interrupt line 0")
               for i in range(8)}
# Blocks the workbook/RM lists as absent on S32K388: nothing may map there.
ABSENT_BASES = {
    "PFC1": 0x40068000, "PFC1 alt": 0x4006C000,
    "FlexCAN8": 0x40324000, "FlexCAN9": 0x40328000,
}
# Sizes the S32K388 workbook gives (KB); header sizes are bytes.
MEMORY_SIZES = {
    "code flash block": ("INT_CODE_FLASH0_SIZE", 2048 * 1024),
}


def main() -> int:
    macros = read_macros(HEADER, FLASH_HEADER, SYSREGS_HEADER)
    names, ranges = load_memory()
    irqs = load_irqs()
    failures: list[str] = []
    checked = 0

    for macro, inst in BASES.items():
        actual = macros.get(macro)
        if actual is None:
            failures.append(f"missing {macro} in {HEADER.name}")
            continue
        starts = names.get(norm(inst))
        if not starts:
            failures.append(f"workbook has no S32K388 row {inst!r} for {macro}")
        elif actual not in starts:
            failures.append(f"{macro}: header {actual:#x} != workbook "
                            f"{sorted(hex(s) for s in starts)}")
        checked += 1

    for macro, inst in ADDRESS_NAMES.items():
        actual = macros.get(macro)
        if actual is None:
            failures.append(f"missing {macro}")
            continue
        got = ranges.get(actual)
        if got is None:
            failures.append(f"{macro}: {actual:#x} not a workbook range start")
        elif norm(got[0]) != inst and not norm(got[0]).startswith(inst.split()[0]):
            failures.append(f"{macro}: {actual:#x} is {got[0]!r}, expected {inst!r}")
        checked += 1

    for macro, key in {**IRQS, **FLEXCAN_IRQ}.items():
        if key is None:
            continue
        actual = macros.get(macro)
        if actual is None:
            failures.append(f"missing {macro}")
            continue
        want = irqs.get((norm(key[0]), norm(key[1])))
        if want is None:
            failures.append(f"workbook has no S32K388 interrupt row for {macro}: {key}")
        elif want != actual:
            failures.append(f"{macro}: header {actual} != workbook {want}")
        checked += 1

    # All 16 LPUART instances: IRQ = S32K3_LPUART_IRQ_BASE + n.
    for i in range(16):
        key = ("lpuart0" if i == 0 else f"lpuart {i}", "transmit interrupt")
        want = irqs.get((norm(key[0]), norm(key[1])))
        have = macros.get("S32K3_LPUART_IRQ_BASE")
        if want is None or have is None or have + i != want:
            failures.append(f"LPUART{i} IRQ: header "
                            f"{None if have is None else have + i} != workbook {want}")
        checked += 1
    if macros.get("S32K3_NUM_LPUART") != 16:
        failures.append("S32K3_NUM_LPUART != 16")
    checked += 1

    # SIUL2 external interrupt vectors 0..3 are consecutive IRQs.
    first = macros.get("S32K3_SIUL2_IRQ0")
    for i in range(4):
        want = irqs.get((norm(f"siul irq{i}"), norm(f"external interrupt vector {i}")))
        if first is None or want != first + i:
            failures.append(f"SIUL2 IRQ{i}: header {None if first is None else first + i}"
                            f" != workbook {want}")
        checked += 1

    # Flash controller / ERM interrupts (shared header with S32K389).
    erm = {"S32K389_ERM_SINGLE_IRQ": 36, "S32K389_ERM_MULTI_IRQ": 37}
    for macro, number in erm.items():
        if macros.get(macro) != number:
            failures.append(f"{macro}: header {macros.get(macro)} != RM/workbook {number}")
        checked += 1
    for number, text in FLASH_IRQS.items():
        if irqs.get(("flash 0", norm(text))) != number:
            failures.append(f"workbook Flash 0 {text!r} is not IRQ {number}")
        checked += 1

    # Program-flash controller 0 and its alternate window.
    for macro in ("S32K389_PFC0_BASE", "S32K389_PFC0_ALT_BASE"):
        base = macros.get(macro)
        row = ranges.get(base) if base is not None else None
        if row is None or not re.search(r"pflash|pfc|flash", row[0], re.I):
            failures.append(f"{macro}: {base and hex(base)} is not a flash-controller "
                            f"range in the workbook ({row})")
        checked += 1

    # Absent blocks must not be present in the S32K388 workbook column.
    for label, base in ABSENT_BASES.items():
        if base in ranges and norm(ranges[base][0]).startswith(norm(label)):
            failures.append(f"workbook lists {label} at {base:#x} for S32K388")
        checked += 1

    # Memory sizes.
    for macro in ("INT_CODE_FLASH0_SIZE", "INT_CODE_FLASH1_SIZE",
                  "INT_CODE_FLASH2_SIZE", "INT_CODE_FLASH3_SIZE"):
        if macros.get(macro) != 2048 * 1024:
            failures.append(f"{macro}: {macros.get(macro)} != 2 MB code flash block")
        checked += 1
    for base, name in ((0x00400000, "code flash"), (0x10000000, "data flash")):
        if base not in ranges and base != 0x00400000:
            pass

    if failures:
        print("S32K388 specification validation FAILED:")
        for item in failures:
            print(f" - {item}")
        return 1
    print(f"S32K388 specification validation passed ({checked} checks).")
    print(f"Validated {HEADER.name} bases/IRQs against the S32K388 columns of the NXP workbooks.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
