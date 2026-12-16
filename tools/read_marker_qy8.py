#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Clarion QY8 Diagnostic Marker Reader (LBA 0x800, 0x804, 0x805).

Usage:
    python3 tools/read_marker_qy8.py /dev/rdiskN
    python3 tools/read_marker_qy8.py linux-card.img
"""

import argparse
import struct
import sys
from pathlib import Path


def parse_sector_800(data: bytes):
    sig = data[0:8]
    if sig not in (b"HUBOOT01", b"HUHELLO1"):
        print(f"[-] Sector 0x800: signature {sig} != HUBOOT01/HUHELLO1 (unwritten or empty)")
        return False

    version = struct.unpack_from("<I", data, 0x08)[0]
    cpsr = struct.unpack_from("<I", data, 0x0C)[0]
    sctlr = struct.unpack_from("<I", data, 0x10)[0]
    wtcsr = struct.unpack_from("<I", data, 0x14)[0]
    wtcnt = struct.unpack_from("<I", data, 0x18)[0]
    is_sdhc = struct.unpack_from("<I", data, 0x1C)[0]
    eboot_ram_head = data[0x20:0x30]
    stage = struct.unpack_from("<I", data, 0x30)[0]

    stage_desc = {
        1: "1 (hu-boot entry, initial hardware state)",
        2: "2 (display ready, marker 0x804 saved, jumping to Linux @ 0x08100000)"
    }.get(stage, f"{stage} (unknown)")

    print("=== Sector LBA 0x800 (offset 0x100000): hu-boot State ===")
    print(f"  Signature:          {sig.decode('ascii', errors='replace')}")
    print(f"  Structure Version:  {version}")
    print(f"  Stage (+0x30):      {stage_desc}")
    print(f"  CPSR:               0x{cpsr:08X} (mode 0x{cpsr & 0x1F:x}, I={bool(cpsr & 0x80)}, F={bool(cpsr & 0x40)})")
    print(f"  SCTLR:              0x{sctlr:08X} (M={bool(sctlr & 1)}, C={bool(sctlr & 4)}, I={bool(sctlr & 0x1000)})")
    print(f"  WTCSR:              0x{wtcsr:08X}")
    print(f"  WTCNT:              0x{wtcnt:08X}")
    print(f"  SDHC (eboot PA):    {bool(is_sdhc)} (val={is_sdhc})")
    print(f"  RAM 0x08000000 head: {eboot_ram_head.hex(' ')}")
    return True


def parse_sector_804(data: bytes):
    sig = data[0:8]
    if sig != b"MODEMSTP":
        print(f"[-] Sector 0x804: signature {sig} != MODEMSTP (unwritten or empty)")
        return False

    modemr = struct.unpack_from("<I", data, 0x08)[0]
    print("\n=== Sector LBA 0x804 (offset 0x100800): MODEMR and CPG/MSTP Hardware State ===")
    print(f"  Signature:           {sig.decode('ascii', errors='replace')}")
    print(f"  MODEMR (0xFFCC0020): 0x{modemr:08X}")

    reg_names = {
        0: "MSTPCR0 (MSTP0)",
        1: "MSTPCR1 (MSTP1)",
        2: "CPG/Reserved (0x38)",
        3: "MSTPCR3 (MSTP3)",
        4: "CPG/Reserved (0x40)",
        5: "MSTPCR5 (MSTP5)",
        6: "CPG/Other (0x48)",
        7: "CPG/Other (0x4C)",
        8: "CPG/Other (0x50)",
        9: "CPG/Other (0x54)",
        10: "CPG/Other (0x58)",
    }

    for i in range(11):
        val = struct.unpack_from("<I", data, 0x10 + i * 4)[0]
        addr = 0xFFC80030 + i * 4
        desc = reg_names.get(i, "CPG/Other")
        print(f"  0x{addr:X} [{desc}]: 0x{val:08X}")

    if data[0x40:0x44] == b"PANL":
        steps = ["send 0x23", "poll", "poll", "send 0x25", "poll", "send 0x71", "poll", "poll",
                 "send 40 30 31 10", "poll", "send 40 31 31 10", "poll"]
        poll_names = {0: "silence", 1: "0x24", 2: "0x40"}
        print("  SCIF1 Panel Protocol (PANL):")
        for i, name in enumerate(steps):
            v = struct.unpack_from("<b", data, 0x44 + i)[0]
            if name.startswith("send"):
                res = "OK" if v == 0 else f"TX timeout ({v})"
            else:
                res = poll_names.get(v, f"? ({v})")
            print(f"    {i:2d}. {name:18s} -> {res}")
        rx_n = struct.unpack_from("<I", data, 0x5C)[0]
        raw = data[0x60:0x60 + min(rx_n, 416)]
        print(f"  Received from panel: {rx_n} bytes")
        for off in range(0, len(raw), 32):
            print("    " + raw[off:off + 32].hex(" "))

    return True


def parse_sector_805(data: bytes):
    if data[0:8] != b"CPUSTATE":
        print("[-] Sector 0x805: CPUSTATE marker absent")
        return False
    midr, cbar, actlr, l2c, l2aux, l2after = struct.unpack_from("<6I", data, 0x08)
    print("\n=== Sector LBA 0x805: CPU and L2 (PL310) State Before Jump ===")
    print(f"  MIDR:  0x{midr:08X}")
    print(f"  CBAR:  0x{cbar:08X}")
    print(f"  ACTLR: 0x{actlr:08X} (SMP={'1' if actlr & 0x40 else '0'})")
    print(f"  L2 CTRL before: 0x{l2c:08X} (enabled={'YES' if l2c & 1 else 'no'}), AUX: 0x{l2aux:08X}")
    print(f"  L2 CTRL after:  0x{l2after:08X}")
    return True


def read_sector(dev_path: Path, lba: int) -> bytes:
    offset = lba * 512
    with open(dev_path, "rb") as f:
        f.seek(offset)
        data = f.read(512)
        if len(data) != 512:
            raise IOError(f"Failed to read 512 bytes at LBA 0x{lba:X} (offset 0x{offset:X})")
        return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path, help="Path to SD card image file or raw disk block device")
    args = parser.parse_args()

    if not args.image.exists():
        print(f"ERROR: Device or file {args.image} does not exist!", file=sys.stderr)
        sys.exit(1)

    print(f"[*] Analyzing diagnostic markers: {args.image}\n")

    try:
        data_800 = read_sector(args.image, 0x800)
        parse_sector_800(data_800)
    except Exception as e:
        print(f"Error reading LBA 0x800: {e}")

    try:
        data_804 = read_sector(args.image, 0x804)
        parse_sector_804(data_804)
    except Exception as e:
        print(f"Error reading LBA 0x804: {e}")

    try:
        parse_sector_805(read_sector(args.image, 0x805))
    except Exception as e:
        print(f"Error reading LBA 0x805: {e}")


if __name__ == "__main__":
    main()
