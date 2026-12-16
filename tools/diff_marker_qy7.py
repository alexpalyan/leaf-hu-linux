#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Print register differences between two QY7 marker dumps."""

import argparse
import struct
import sys
from pathlib import Path

SECTOR_SIZE = 512
MARKER_LBA = 0x815
MARKER_SIZE = 3 * SECTOR_SIZE
MAGIC = b"QY7REG01"


def load_registers(path: Path) -> dict[tuple[int, str], int]:
    data = path.read_bytes()
    marker_offset = MARKER_LBA * SECTOR_SIZE
    if len(data) >= marker_offset + MARKER_SIZE:
        marker = data[marker_offset:marker_offset + MARKER_SIZE]
    elif len(data) >= 8 * SECTOR_SIZE and data[:8] == b"QY7BOOT1":
        marker = data[5 * SECTOR_SIZE:8 * SECTOR_SIZE]
    elif len(data) >= MARKER_SIZE and data[:8] == MAGIC:
        marker = data[:MARKER_SIZE]
    else:
        raise ValueError(f"{path}: no complete marker at LBA 0x815")

    if marker[:8] != MAGIC:
        raise ValueError(f"{path}: marker signature is not {MAGIC.decode()}")
    version, count, _, _, record_size, header_size = struct.unpack_from(
        "<6I", marker, 8
    )
    if version != 1 or record_size != 8 or header_size != 32:
        raise ValueError(f"{path}: unsupported marker format")
    if header_size + count * record_size > len(marker):
        raise ValueError(f"{path}: record count exceeds marker capacity")

    registers: dict[tuple[int, str], int] = {
        (0xFFC8003C, "pre-write"): struct.unpack_from("<I", marker, 16)[0]
    }
    for index in range(count):
        address, value = struct.unpack_from("<II", marker, header_size + 8 * index)
        key = (address, "")
        if key in registers:
            raise ValueError(f"{path}: duplicate register address 0x{address:08X}")
        registers[key] = value
    return registers


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cold", type=Path, help="cold-start marker dump")
    parser.add_argument("warm", type=Path, help="warm-start marker dump")
    args = parser.parse_args()
    try:
        cold = load_registers(args.cold)
        warm = load_registers(args.warm)
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    for address, phase in sorted(cold.keys() | warm.keys()):
        key = (address, phase)
        cold_value = cold.get(key)
        warm_value = warm.get(key)
        if cold_value != warm_value:
            cold_text = "missing" if cold_value is None else f"0x{cold_value:08X}"
            warm_text = "missing" if warm_value is None else f"0x{warm_value:08X}"
            suffix = f" ({phase})" if phase else ""
            print(f"0x{address:08X}{suffix}: cold={cold_text} warm={warm_text}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
