#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Clarion QY7 Diagnostic Marker Reader (LBA 0x810..0x814).

Usage:
    python3 tools/read_marker_qy7.py /dev/rdiskN
    python3 tools/read_marker_qy7.py linux-card.img
"""

import sys
import struct
import argparse
from pathlib import Path

SECTOR_SIZE = 512

def read_markers(img_path):
    with open(img_path, "rb") as f:
        # LBA 0x810: Stage marker
        f.seek(0x810 * SECTOR_SIZE)
        sec_810 = f.read(SECTOR_SIZE)

        # LBA 0x811: CPU state marker
        f.seek(0x811 * SECTOR_SIZE)
        sec_811 = f.read(SECTOR_SIZE)

        # LBA 0x812: Panel communication log
        f.seek(0x812 * SECTOR_SIZE)
        sec_812 = f.read(SECTOR_SIZE)
        f.seek(0x813 * SECTOR_SIZE)
        sec_813 = f.read(SECTOR_SIZE)
        f.seek(0x814 * SECTOR_SIZE)
        sec_814 = f.read(SECTOR_SIZE)

    print("=" * 65)
    print(f" Clarion QY7 Diagnostic Markers: {img_path}")
    print("=" * 65)

    # 1. Sector 0x810
    sig_810 = sec_810[:8].decode("ascii", errors="replace")
    if sig_810.startswith("QY7BOOT1"):
        stage = struct.unpack_from("<I", sec_810, 0x08)[0]
        status = struct.unpack_from("<I", sec_810, 0x0C)[0]
        timer = struct.unpack_from("<I", sec_810, 0x10)[0]
        print(f"[LBA 0x810] Signature: {sig_810}")
        print(f"            Stage:     {stage} (1=INIT, 2=ALL_DONE_SUCCESS)")
        print(f"            Status:    0x{status:08X}")
        print(f"            Timer:     0x{timer:08X} ({timer})")
    else:
        print(f"[LBA 0x810] Empty / Unknown marker: {sec_810[:16].hex()}")

    print("-" * 65)

    # 2. Sector 0x811
    sig_811 = sec_811[:8].decode("ascii", errors="replace")
    if sig_811.startswith("QY7CPUST"):
        sr = struct.unpack_from("<I", sec_811, 0x08)[0]
        pr = struct.unpack_from("<I", sec_811, 0x0C)[0]
        vbr = struct.unpack_from("<I", sec_811, 0x10)[0]
        sp = struct.unpack_from("<I", sec_811, 0x14)[0]
        ccr = struct.unpack_from("<I", sec_811, 0x18)[0]
        mmucr = struct.unpack_from("<I", sec_811, 0x1C)[0]
        pvr = struct.unpack_from("<I", sec_811, 0x20)[0]
        prr = struct.unpack_from("<I", sec_811, 0x24)[0]
        cvr = struct.unpack_from("<I", sec_811, 0x80)[0]
        ccr_before = struct.unpack_from("<I", sec_811, 0x84)[0]
        ccr_after = struct.unpack_from("<I", sec_811, 0x88)[0]

        tstr = struct.unpack_from("<I", sec_811, 0x28)[0]
        tcr0 = struct.unpack_from("<I", sec_811, 0x2C)[0]
        tcor0 = struct.unpack_from("<I", sec_811, 0x30)[0]
        tcnt0 = struct.unpack_from("<I", sec_811, 0x34)[0]
        frqcr_cpg = struct.unpack_from("<I", sec_811, 0x38)[0]
        frqcr_sh = struct.unpack_from("<I", sec_811, 0x3C)[0]

        print(f"[LBA 0x811] Signature: {sig_811}")
        print(f"            SR:        0x{sr:08X} (MD={'1' if sr&(1<<30) else '0'}, BL={'1' if sr&(1<<28) else '0'}, IMASK={hex((sr>>4)&0xF)})")
        print(f"            PR:        0x{pr:08X}")
        print(f"            VBR:       0x{vbr:08X}")
        print(f"            SP (R15):  0x{sp:08X}")
        print(f"            CCR:       0x{ccr:08X}")
        print(f"            MMUCR:     0x{mmucr:08X} (AT={'1' if mmucr&1 else '0'})")
        print(f"            PVR:       0x{pvr:08X}")
        print(f"            PRR:       0x{prr:08X}")
        print(f"            CVR:       0x{cvr:08X}")
        print(f"            CCR entry: 0x{ccr_before:08X}")
        print(f"            CCR after: 0x{ccr_after:08X}")
        print(f"            TMU0 TSTR: 0x{tstr:08X}, TCR0: 0x{tcr0:04X}, TCOR0: 0x{tcor0:08X}, TCNT0: 0x{tcnt0:08X}")
        print(f"            CPG FRQCR: 0x{frqcr_cpg:08X} (P4 0xFFC80000), SH FRQCR: 0x{frqcr_sh:08X} (0xFFC00000)")

        print("            Registers R0..R14 at entry:")
        regs = [struct.unpack_from("<I", sec_811, 0x40 + i*4)[0] for i in range(15)]
        for row in range(3):
            line = "              "
            for col in range(5):
                idx = row * 5 + col
                line += f"R{idx:<2}=0x{regs[idx]:08X}  "
            print(line)
    else:
        print(f"[LBA 0x811] Empty / Unknown marker: {sec_811[:16].hex()}")

    print("-" * 65)

    # 3. Sector 0x812
    sig_812 = sec_812[:8].decode("ascii", errors="replace")
    if sig_812.startswith("QY7PANEL"):
        rx_cnt = struct.unpack_from("<I", sec_812, 0x08)[0]
        tx_cnt = struct.unpack_from("<I", sec_812, 0x0C)[0]
        print(f"[LBA 0x812] Signature: {sig_812}")
        print(f"            Panel TX wire bytes: {tx_cnt}")
        if tx_cnt > 0:
            tx_bytes = sec_812[0x10:0x10 + min(tx_cnt, 220)]
            print(f"            Raw TX bytes: {tx_bytes.hex(' ')}")
        print(f"            Panel RX bytes logged: {rx_cnt}")
        if rx_cnt > 0:
            rx_bytes = sec_812[0xF0:0xF0 + min(rx_cnt, 220)]
            print(f"            Raw RX bytes: {rx_bytes.hex(' ')}")
    else:
        print(f"[LBA 0x812] Empty / Unknown marker: {sec_812[:16].hex()}")

    print("-" * 65)
    sig_813 = sec_813[:8].decode("ascii", errors="replace")
    if sig_813 == "QY7HWST1":
        du_count = struct.unpack_from("<I", sec_813, 0x08)[0]
        dmac_count = struct.unpack_from("<I", sec_813, 0x0C)[0]
        intc_count = struct.unpack_from("<I", sec_813, 0x10)[0]
        du_names = ["DSYSR", "DSSR", "DIER", "DSRCR", "DPPR",
                    "P1MR", "P1MWR", "P1DSXR", "P1DSYR", "P1DSA0R",
                    "P2MR", "P2MWR", "P2DSXR", "P2DSYR", "P2DSA0R",
                    "P3MR", "P4MR", "HDSR"]
        print(f"[LBA 0x813] Signature: {sig_813}")
        print("            DU on entry:")
        for i in range(min(du_count, len(du_names))):
            value = struct.unpack_from("<I", sec_813, 0x20 + i * 4)[0]
            print(f"              {du_names[i]}: 0x{value:08X}")
        dma_names = ["DACTSR0", "DACTSR1", "DINTSR0", "DINTSR1",
                     "DINTMR0", "DINTMR1", "DTE0", "DTE1"]
        print(f"            HPB-DMAC on entry ({dmac_count} channel range):")
        for i, name in enumerate(dma_names):
            value = struct.unpack_from("<I", sec_813, 0x68 + i * 4)[0]
            print(f"              {name}: 0x{value:08X}")
        intc_names = ["INTEVT", "INT2 mask @0xFF804040",
                      "INT2 pending @0xFF80403C"]
        print("            INTC on entry:")
        for i in range(min(intc_count, len(intc_names))):
            value = struct.unpack_from("<I", sec_813, 0x88 + i * 4)[0]
            print(f"              {intc_names[i]}: 0x{value:08X}")
    else:
        print(f"[LBA 0x813] Empty / Unknown marker: {sec_813[:16].hex()}")

    print("-" * 65)
    sig_814 = sec_814[:8].decode("ascii", errors="replace")
    if sig_814 == "QY7WDT01":
        wdtcnt_before, wdtcnt_after = struct.unpack_from("<II", sec_814, 0x08)
        wdtbcnt_before, wdtbcnt_after = struct.unpack_from("<II", sec_814, 0x10)
        tcnt_before, tcnt_after = struct.unpack_from("<II", sec_814, 0x18)
        wtcsr, tmu_clock_hz = struct.unpack_from("<II", sec_814, 0x20)
        wdtst, wtbst = struct.unpack_from("<II", sec_814, 0x28)
        print(f"[LBA 0x814] Signature: {sig_814}")
        print(f"            WDTCNT:  0x{wdtcnt_before:08X} -> 0x{wdtcnt_after:08X}")
        print(f"            WDTBCNT: 0x{wdtbcnt_before:08X} -> 0x{wdtbcnt_after:08X}")
        print(f"            TMU0 TCNT0: 0x{tcnt_before:08X} -> 0x{tcnt_after:08X}")
        print(f"            WTCSR:   0x{wtcsr:08X}; TMU clock: {tmu_clock_hz} Hz")
        print(f"            WDTST:   0x{wdtst:08X}; WTBST: 0x{wtbst:08X}")
        elapsed_tmu_ticks = (tcnt_before - tcnt_after) & 0xFFFFFFFF
        elapsed_seconds = elapsed_tmu_ticks / tmu_clock_hz if tmu_clock_hz else 0
        base_limit = wtbst if wtbst else (1 << 18)
        wdtcnt_delta = (wdtcnt_after - wdtcnt_before) & 0xFFF
        wdtbcnt_delta = (wdtbcnt_after - wdtbcnt_before) & 0x3FFFF
        pclk_cycles = wdtcnt_delta * base_limit + wdtbcnt_delta
        if elapsed_seconds > 0:
            pclk_hz = pclk_cycles / elapsed_seconds
            period_seconds = (wdtst * base_limit / pclk_hz) if pclk_hz else 0
            print(f"            Elapsed: {elapsed_seconds:.6f} s ({elapsed_tmu_ticks} TMU ticks)")
            print(f"            WDT counter rate: {pclk_hz:.0f} Hz")
            print(f"            Estimated overflow period: {period_seconds:.3f} s")
        else:
            print("            Rate/period unavailable: zero TMU clock or elapsed ticks")
    else:
        print(f"[LBA 0x814] Empty / Unknown marker: {sec_814[:16].hex()}")

    print("=" * 65)

def main():
    parser = argparse.ArgumentParser(description="Clarion QY7 Diagnostic Marker Reader")
    parser.add_argument("image", type=Path, help="Path to SD card image file or raw disk block device")
    args = parser.parse_args()

    if not args.image.exists():
        print(f"ERROR: Device or file {args.image} does not exist!", file=sys.stderr)
        sys.exit(1)

    read_markers(args.image)

if __name__ == "__main__":
    main()
