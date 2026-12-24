#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Dual SD Card Image Generator for Clarion QY7 and QY8 Head Units.

Creates an autonomous unified bootable SD card from scratch (zero base image dependency):
- MBR partition table @ LBA 0 pointing to FAT32 volume "HULINUX" (256 MiB)
- Telemetry marker sectors (QY8 @ 0x800..0x805, QY7 @ 0x810..0x814)
- QY7 update slots (Main @ LBA 0x1F000, Mirror @ LBA 0x24000): qy7-boot + Linux SH-4A kernel
- QY8 update slot (UPNK @ LBA 0xA3000): hu-boot + Linux ARMv7 kernel with DTB
- Standalone FAT32 partition at the selected QY8-compatible LBA

Strictly validates LBA ranges to guarantee zero overlap.
"""

import sys
import os
import shutil
import struct
import argparse
from pathlib import Path

SECTOR_SIZE = 512

# Standard LBA locations
LBA_MBR               = 0x000   # LBA 0 (Master Boot Record)
LBA_CLARION_ID        = 0x001   # Vendor marker and matching partition map
LBA_QY8_MARKERS_START = 0x800   # LBA 2048 (offset 0x00100000)
LBA_QY8_MARKERS_END   = 0x805   # LBA 2053 (6 sectors)

LBA_QY7_MARKERS_START = 0x810   # LBA 2064 (offset 0x00102000)
LBA_QY7_MARKERS_END   = 0x814   # LBA 2068 (5 sectors)

LBA_QY7_SLOT1_START   = 0x1F000 # LBA 126976 (offset 0x03E00000)
LBA_QY7_SLOT2_START   = 0x24000 # LBA 147456 (offset 0x04800000)
LBA_QY8_SLOT_START    = 0xA3000 # LBA 667648 (offset 0x14600000)
LBA_QY8_FAT_START     = 0xD9001 # System SD-compatible FAT start
LBA_SYSTEM_BASS       = 0xC1000
LBA_SYSTEM_MPUP_START = 0xC3806
LBA_SYSTEM_MPUP_END   = 0xC3807
BASS_DECLARED_SECTORS = 0x3F1

FAT_PARTITION_SECTORS = 256 * 2048 # 256 MiB = 524288 sectors

def calc_sum4(payload_data: bytes) -> int:
    """
    Clarion SUM4 checksum algorithm:
    1. Zero out bytes [0x30..0x35] and [0x84..0x8B] in first 512 bytes.
    2. Sum all 32-bit Little-Endian words across the entire payload.
    """
    buf = bytearray(payload_data)
    if len(buf) % 4 != 0:
        buf.extend(b"\x00" * (4 - (len(buf) % 4)))

    for i in range(0x30, 0x36):
        buf[i] = 0
    for i in range(0x84, 0x8C):
        buf[i] = 0

    total = 0
    for i in range(0, len(buf), 4):
        w = struct.unpack_from("<I", buf, i)[0]
        total = (total + w) & 0xFFFFFFFF
    return total

def build_qy7_slot(boot_bin_path: Path, kernel_bin_path: Path) -> bytes:
    """Builds QY7 slot image: 512-byte preamble + padded payload."""
    with open(boot_bin_path, "rb") as f:
        boot_code = f.read()
    with open(kernel_bin_path, "rb") as f:
        kernel_code = f.read()

    # qy7-boot padded to 64 KiB
    boot_pad = 65536 - len(boot_code)
    if boot_pad < 0:
        raise ValueError(f"qy7-boot binary exceeds 64 KiB: {len(boot_code)} bytes")
    combined = boot_code + (b"\x00" * boot_pad) + kernel_code

    # Pad payload to 512-byte boundary
    rem = len(combined) % SECTOR_SIZE
    if rem != 0:
        combined += b"\x00" * (SECTOR_SIZE - rem)

    payload = bytearray(combined)
    payload_len = len(payload)

    # Sector 0 header inside payload
    img_id = b"UE12BOOT.001\x00\x00\x00\x00"
    payload[0x20:0x20 + len(img_id)] = img_id
    payload[0x40:0x44] = b"ECEC"
    payload[0x80:0x84] = b"SUM4"
    struct.pack_into("<I", payload, 0x88, payload_len)

    sum_val = calc_sum4(payload)
    struct.pack_into("<I", payload, 0x84, sum_val)

    # Preamble (512 bytes)
    preamble = bytearray(SECTOR_SIZE)
    struct.pack_into("<I", preamble, 0x00, payload_len)
    preamble[0x1FC:0x200] = b"NKOK"

    return bytes(preamble) + bytes(payload)

def build_qy8_slot(boot_bin_path: Path, kernel_dtb_path: Path) -> bytes:
    """Builds QY8 UPNK slot image: 512-byte preamble + eboot header + hu-boot + zImage-dtb."""
    with open(boot_bin_path, "rb") as f:
        boot_code = f.read()
    with open(kernel_dtb_path, "rb") as f:
        kernel_code = f.read()

    boot_len = len(boot_code)
    kernel_len = len(kernel_code)

    kernel_offset = 0x100000  # 1 MiB offset for kernel
    payload_raw_len = kernel_offset + kernel_len
    payload_len = (payload_raw_len + SECTOR_SIZE - 1) & ~(SECTOR_SIZE - 1)

    payload = bytearray(payload_len)

    # 1. eboot header
    struct.pack_into("<I", payload, 0x00, 0xEA0003FE)  # b +0x1000
    build_id = b"UP18XNNI.BOOT\x00"
    payload[0x20 : 0x20 + len(build_id)] = build_id
    payload[0x80:0x84] = b"SUM4"
    struct.pack_into("<I", payload, 0x88, payload_len)

    # 2. hu-boot at offset 0x1000
    payload[0x1000 : 0x1000 + boot_len] = boot_code

    # 3. zImage-dtb at offset 0x100000 (1 MiB)
    payload[kernel_offset : kernel_offset + kernel_len] = kernel_code

    # 4. SUM4 checksum
    sum_val = calc_sum4(payload)
    struct.pack_into("<I", payload, 0x84, sum_val)

    # 5. Preamble (512 bytes)
    preamble = bytearray(SECTOR_SIZE)
    struct.pack_into("<I", preamble, 0x00, payload_len)
    preamble[0x1FC:0x200] = b"NKOK"

    return bytes(preamble) + bytes(payload)

def validate_lba_ranges(ranges):
    """
    Validates that LBA ranges do not overlap.
    Each item is (name, start_lba, end_lba_inclusive).
    """
    sorted_ranges = sorted(ranges, key=lambda x: x[1])
    for i in range(len(sorted_ranges) - 1):
        name1, start1, end1 = sorted_ranges[i]
        name2, start2, end2 = sorted_ranges[i + 1]
        if end1 >= start2:
            raise ValueError(
                f"FATAL: LBA overlap detected between '{name1}' [0x{start1:X}..0x{end1:X}] "
                f"and '{name2}' [0x{start2:X}..0x{end2:X}]!"
            )
    return sorted_ranges

def fill_lba_range(file_obj, start_lba: int, end_lba: int, value: int) -> None:
    """Fill an inclusive LBA range without allocating its full size in RAM."""
    if end_lba < start_lba:
        return
    file_obj.seek(start_lba * SECTOR_SIZE)
    remaining = (end_lba - start_lba + 1) * SECTOR_SIZE
    chunk = bytes([value]) * (1024 * 1024)
    while remaining:
        count = min(remaining, len(chunk))
        file_obj.write(chunk[:count])
        remaining -= count

def create_bass_header_sector() -> bytes:
    """Synthesize the checked BASS sector header without importing artwork."""
    sector = bytearray(SECTOR_SIZE)
    sector[:4] = b"BASS"
    struct.pack_into("<I", sector, 4, BASS_DECLARED_SECTORS)
    sector[-4:] = b"BASS"
    return bytes(sector)

def create_mpup_sector() -> bytes:
    """Synthesize the checked MPUP/PPUP header used at both fixed LBAs."""
    sector = bytearray(SECTOR_SIZE)
    sector[:4] = b"MPUP"
    for offset in (0x10, 0x20, 0x30):
        struct.pack_into("<I", sector, offset, 1)
    checksum = sum(
        struct.unpack_from("<I", sector, offset)[0]
        for offset in range(0, 0x40, 4)
    ) & 0xFFFFFFFF
    struct.pack_into("<I", sector, 0x40, checksum)
    assert sector[0x40:0x44] == b"PPUP"
    return bytes(sector)

def create_mbr(fat_start_lba: int, fat_sectors: int) -> bytes:
    """Creates a standard MBR with a single FAT32 LBA partition."""
    mbr = bytearray(SECTOR_SIZE)
    # Partition 1 entry at offset 0x1BE (16 bytes)
    mbr[0x1BE] = 0x00                        # Bootable flag (0x00 = non-bootable)
    mbr[0x1BF:0x1C2] = bytes([0x20, 0x21, 0x00]) # CHS start
    mbr[0x1C2] = 0x0C                        # Type: Win95 FAT32 (LBA)
    mbr[0x1C3:0x1C6] = bytes([0xFE, 0xFF, 0xFF]) # CHS end
    struct.pack_into("<I", mbr, 0x1C6, fat_start_lba) # Start LBA
    struct.pack_into("<I", mbr, 0x1CA, fat_sectors)   # Sector count
    mbr[0x1FE:0x200] = b"\x55\xAA"           # MBR signature
    return bytes(mbr)

def create_clarion_id_sector(fat_start_lba: int, fat_sectors: int) -> bytes:
    """Creates the vendor marker sector with this image's own FAT partition map."""
    sector = bytearray(create_mbr(fat_start_lba, fat_sectors))
    sector[:10] = b"CLARION ID"
    return bytes(sector)

def normalize_fat32_readme_timestamp(fat_image: Path, source_date_epoch: int) -> None:
    """Set all README.txt FAT timestamps from SOURCE_DATE_EPOCH."""
    from datetime import datetime, timezone

    dt = datetime.fromtimestamp(source_date_epoch, timezone.utc)
    dos_year = min(max(dt.year, 1980), 2107)
    dos_date = ((dos_year - 1980) << 9) | (dt.month << 5) | dt.day
    dos_time = (dt.hour << 11) | (dt.minute << 5) | (dt.second // 2)
    tenths = ((dt.second & 1) * 100) + (dt.microsecond // 10000)

    with fat_image.open("r+b") as image:
        boot = image.read(SECTOR_SIZE)
        bytes_per_sector = struct.unpack_from("<H", boot, 11)[0]
        sectors_per_cluster = boot[13]
        reserved_sectors = struct.unpack_from("<H", boot, 14)[0]
        fat_count = boot[16]
        sectors_per_fat = struct.unpack_from("<I", boot, 36)[0]
        root_cluster = struct.unpack_from("<I", boot, 44)[0]
        root_offset = (
            reserved_sectors + fat_count * sectors_per_fat
            + (root_cluster - 2) * sectors_per_cluster
        ) * bytes_per_sector
        cluster_bytes = sectors_per_cluster * bytes_per_sector
        image.seek(root_offset)
        root = bytearray(image.read(cluster_bytes))
        for offset in range(0, len(root), 32):
            entry = root[offset:offset + 32]
            if not entry or entry[0] == 0:
                break
            if entry[0] == 0xE5 or entry[11] == 0x0F:
                continue
            if entry[:11] == b"README  TXT":
                entry[13] = tenths
                struct.pack_into("<H", entry, 14, dos_time)
                struct.pack_into("<H", entry, 16, dos_date)
                struct.pack_into("<H", entry, 18, dos_date)
                struct.pack_into("<H", entry, 22, dos_time)
                struct.pack_into("<H", entry, 24, dos_date)
                root[offset:offset + 32] = entry
                image.seek(root_offset)
                image.write(root)
                first_cluster = (
                    struct.unpack_from("<H", entry, 20)[0] << 16
                ) | struct.unpack_from("<H", entry, 26)[0]
                file_size = struct.unpack_from("<I", entry, 28)[0]
                data_offset = (
                    reserved_sectors + fat_count * sectors_per_fat
                    + (first_cluster - 2) * sectors_per_cluster
                ) * bytes_per_sector
                if file_size > cluster_bytes:
                    raise ValueError("README.txt spans multiple FAT clusters")
                image.seek(data_offset + file_size)
                image.write(bytes(cluster_bytes - file_size))
                return
        raise ValueError("README.txt entry was not found in FAT32 root directory")

def main():
    parser = argparse.ArgumentParser(description="Create unified dual-boot SD card from scratch (HULINUX)")
    parser.add_argument("--out", required=True, type=Path, help="Output image file path")
    parser.add_argument("--qy7-boot", required=True, type=Path, help="qy7-boot.bin path")
    parser.add_argument("--qy7-kernel", required=True, type=Path, help="qy7 Linux zImage path")
    parser.add_argument("--qy8-boot", required=True, type=Path, help="hu-boot.bin path")
    parser.add_argument("--qy8-kernel", required=True, type=Path, help="qy8 zImage-dtb path")
    parser.add_argument("--fat-img", required=True, type=Path, help="Pre-formatted FAT32 partition image")
    parser.add_argument("--layout", choices=("v1", "v3", "v4"), default="v4",
                        help="QY8 System SD layout (default: v4; synthesized BASS and MPUP)")

    args = parser.parse_args()

    source_date_epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if source_date_epoch is not None:
        normalize_fat32_readme_timestamp(args.fat_img, int(source_date_epoch))

    print("=================================================================")
    print(" Unified Clarion Dual-Slot SD Card Generator (from scratch)")
    print("=================================================================")
    expected_fat_bytes = FAT_PARTITION_SECTORS * SECTOR_SIZE
    if args.fat_img.stat().st_size != expected_fat_bytes:
        raise ValueError(
            f"FAT image must be exactly {expected_fat_bytes} bytes, got {args.fat_img.stat().st_size}"
        )

    # 1. Build slot byte streams
    print("[1] Building QY7 slot payload...")
    qy7_slot_data = build_qy7_slot(args.qy7_boot, args.qy7_kernel)
    qy7_slot_sectors = len(qy7_slot_data) // SECTOR_SIZE
    print(f"    QY7 slot size: {len(qy7_slot_data)} bytes ({qy7_slot_sectors} sectors)")

    print("[2] Building QY8 UPNK slot payload...")
    qy8_slot_data = build_qy8_slot(args.qy8_boot, args.qy8_kernel)
    qy8_slot_sectors = len(qy8_slot_data) // SECTOR_SIZE
    print(f"    QY8 slot size: {len(qy8_slot_data)} bytes ({qy8_slot_sectors} sectors)")

    # 2. Select the System SD-compatible FAT location and reserved gap.
    qy8_end_lba = LBA_QY8_SLOT_START + qy8_slot_sectors - 1
    fat_start_lba = LBA_QY8_FAT_START
    if qy8_end_lba >= fat_start_lba:
        raise ValueError(
            f"QY8 UPNK ends at 0x{qy8_end_lba:X}, overlapping FAT at 0x{fat_start_lba:X}"
        )
    fat_sectors = FAT_PARTITION_SECTORS
    fat_end_lba = fat_start_lba + fat_sectors - 1
    system_reserve_start = qy8_end_lba + 1
    system_reserve_end = fat_start_lba - 1
    if args.layout in ("v3", "v4"):
        ranges_to_check = [("BASS", LBA_SYSTEM_BASS, LBA_SYSTEM_BASS)]
        if args.layout == "v4":
            ranges_to_check.append(("MPUP", LBA_SYSTEM_MPUP_START, LBA_SYSTEM_MPUP_END))
        for name, start_lba, end_lba in ranges_to_check:
            if start_lba < system_reserve_start or end_lba > system_reserve_end:
                raise ValueError(
                    f"{name} [0x{start_lba:X}..0x{end_lba:X}] overlaps UPNK/FAT "
                    f"or is outside the System SD reserve "
                    f"[0x{system_reserve_start:X}..0x{system_reserve_end:X}]"
                )

    total_sectors = fat_end_lba + 1
    total_bytes = total_sectors * SECTOR_SIZE

    # Round card size up to the next power of 2 for SD specification and QEMU compatibility
    card_bytes = 1
    while card_bytes < total_bytes:
        card_bytes <<= 1
    card_sectors = card_bytes // SECTOR_SIZE
    if fat_end_lba >= card_sectors:
        raise ValueError(
            f"256-MiB FAT ends at LBA 0x{fat_end_lba:X}, beyond card capacity 0x{card_sectors - 1:X}"
        )

    # 3. Define and validate all LBA ranges
    ranges = [
        ("MBR Sector",      LBA_MBR,               LBA_MBR),
        ("CLARION ID",      LBA_CLARION_ID,        LBA_CLARION_ID),
        ("QY8 Markers",     LBA_QY8_MARKERS_START, LBA_QY8_MARKERS_END),
        ("QY7 Markers",     LBA_QY7_MARKERS_START, LBA_QY7_MARKERS_END),
        ("QY7 Main Slot",   LBA_QY7_SLOT1_START,   LBA_QY7_SLOT1_START + qy7_slot_sectors - 1),
        ("QY7 Mirror Slot", LBA_QY7_SLOT2_START,   LBA_QY7_SLOT2_START + qy7_slot_sectors - 1),
        ("QY8 UPNK Slot",   LBA_QY8_SLOT_START,    qy8_end_lba),
        ("QY8 System SD reserve", system_reserve_start, system_reserve_end),
        ("FAT32 (HULINUX)", fat_start_lba,         fat_end_lba),
    ]

    print("\n[3] Validating SD card layout and LBA ranges:")
    print("---------------------------------------------------------------------------------")
    print(f"{'Region Name':<20} {'Start LBA':<12} {'End LBA':<12} {'Sectors':<10} {'Offset (Bytes)':<18}")
    print("---------------------------------------------------------------------------------")
    for name, s, e in ranges:
        cnt = e - s + 1
        print(f"{name:<20} 0x{s:<10X} 0x{e:<10X} {cnt:<10} 0x{s*SECTOR_SIZE:08X}..0x{(e+1)*SECTOR_SIZE-1:08X}")
    print("---------------------------------------------------------------------------------")

    validate_lba_ranges(ranges)
    print("✓ All LBA ranges validated successfully: ZERO OVERLAPS.")
    print(f"✓ Layout {args.layout.upper()}: FAT start 0x{fat_start_lba:X}; "
          f"256 MiB fits in {card_bytes // (1024*1024)}-MiB card.")

    # 4. Allocate clean raw image from scratch
    print(f"\n[4] Allocating zeroed image file from scratch ({card_bytes} bytes, {card_bytes // (1024*1024)} MiB)...")
    if args.out.exists():
        args.out.unlink()
    
    with open(args.out, "wb") as f:
        f.truncate(card_bytes)

    # 5. Write components into clean image
    with open(args.out, "r+b") as f:
        # Write MBR
        print("[5] Writing MBR partition table @ LBA 0...")
        mbr = create_mbr(fat_start_lba, fat_sectors)
        f.seek(0)
        f.write(mbr)

        # Write the vendor marker at LBA 1 and a partition map matching this layout.
        print("[5a] Writing CLARION ID and FAT32 partition map @ LBA 1...")
        f.seek(LBA_CLARION_ID * SECTOR_SIZE)
        f.write(create_clarion_id_sector(fat_start_lba, fat_sectors))

        # Write QY7 Main Slot
        print(f"[6] Writing QY7 Main Slot @ LBA 0x{LBA_QY7_SLOT1_START:X} (offset 0x{LBA_QY7_SLOT1_START*SECTOR_SIZE:X})...")
        f.seek(LBA_QY7_SLOT1_START * SECTOR_SIZE)
        f.write(qy7_slot_data)

        # Write QY7 Mirror Slot
        print(f"[7] Writing QY7 Mirror Slot @ LBA 0x{LBA_QY7_SLOT2_START:X} (offset 0x{LBA_QY7_SLOT2_START*SECTOR_SIZE:X})...")
        f.seek(LBA_QY7_SLOT2_START * SECTOR_SIZE)
        f.write(qy7_slot_data)

        # Write QY8 UPNK Slot
        print(f"[8] Writing QY8 UPNK Slot @ LBA 0x{LBA_QY8_SLOT_START:X} (offset 0x{LBA_QY8_SLOT_START*SECTOR_SIZE:X})...")
        f.seek(LBA_QY8_SLOT_START * SECTOR_SIZE)
        f.write(qy8_slot_data)

        # The System SD window between UPNK and FAT is an erased reserve.
        print(f"[8a] Filling post-UPNK System SD reserve with FF through LBA 0x{fat_start_lba - 1:X}...")
        fill_lba_range(f, qy8_end_lba + 1, fat_start_lba - 1, 0xFF)
        if args.layout == "v3":
            print("[8b] Writing synthesized BASS header @ LBA 0xC1000...")
            f.seek(LBA_SYSTEM_BASS * SECTOR_SIZE)
            f.write(create_bass_header_sector())
        elif args.layout == "v4":
            print("[8b] Writing synthesized BASS header @ LBA 0xC1000...")
            f.seek(LBA_SYSTEM_BASS * SECTOR_SIZE)
            f.write(create_bass_header_sector())
            print("[8c] Writing synthesized MPUP headers @ LBA 0xC3806..0xC3807...")
            mpup_sector = create_mpup_sector()
            f.seek(LBA_SYSTEM_MPUP_START * SECTOR_SIZE)
            f.write(mpup_sector * (LBA_SYSTEM_MPUP_END - LBA_SYSTEM_MPUP_START + 1))

        # Write pre-formatted FAT32 volume
        print(f"[9] Inscribing FAT32 HULINUX partition @ LBA 0x{fat_start_lba:X} (offset 0x{fat_start_lba*SECTOR_SIZE:X})...")
        f.seek(fat_start_lba * SECTOR_SIZE)
        with open(args.fat_img, "rb") as f_fat:
            shutil.copyfileobj(f_fat, f)

    print(f"\n[SUCCESS] Autonomous SD card image generated: {args.out}")
    print(f"          Total image size: {args.out.stat().st_size} bytes ({args.out.stat().st_size // (1024*1024)} MiB)")

if __name__ == "__main__":
    main()
