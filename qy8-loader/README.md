# Clarion QY8 Bare-Metal Bootloader (qy8-loader)

## 1. Overview

`qy8-loader` is an autonomous bare-metal stage-1 bootloader for the Clarion QY8652NB head unit (Nissan Leaf ZE1, Renesas R-Car M1A / R8A7778 SoC, ARM Cortex-A9). It is loaded by Clarion `eboot` from the SD card UPNK update slot at LBA `0xA3000`.

### Boot Sequence:
1. Stops the hardware Watchdog Timer (WDT) (`0xA5000000` -> `0xFFCC0004`).
2. Records initial CPU and register state to diagnostic marker LBA `0x800` (stage = 1).
3. Configures CPG clocks (`MSTPCR3`, `MSTPCR0`), initializes Display Unit (DU), TCON controller, and SCIF1 front-panel serial interface.
4. Clears framebuffer at `0x10119400` and displays the `hu-boot` banner.
5. Dumps hardware registers `MODEMR` (`0xFFCC0020`) and `MSTPCR0..6` (`0xFFC80030..0x58`) to diagnostic marker sector LBA `0x804`.
6. Updates LBA `0x800` marker (stage = 2).
7. Disables interrupts (`cpsid if`), ensures MMU/caches are disabled in SCTLR, loads ARM Linux boot registers (`r0 = 0`, `r1 = 0xFFFFFFFF`, `r2 = 0`), and jumps to the Linux kernel (`zImage-dtb`) at `0x08100000`.

---

## 2. UPNK Slot Memory Layout

The slot begins at LBA `0xA3000` (byte offset `0x14600000`):

| SD Byte Offset | RAM Physical Address | Size | Purpose |
|---|---|---|---|
| `0x14600000` | — | 512 B | eboot slot preamble: payload length, `NKOK` signature @ `+0x1FC` |
| `0x14600200` | `0x08000000` | 4 KiB | Payload header: `b 0x1000` (`0xEA0003FE`), id `UP18XNNI.BOOT`, `SUM4` checksum |
| `0x14601200` | `0x08001000` | ~11 KiB | Bootloader binary (`qy8-boot.bin`) |
| `0x14603E00` .. `0x147001FF` | `0x08003E00` .. `0x080FFFFF` | ~1008 KiB | Zero padding |
| `0x14700200` | `0x08100000` | ~4 MiB | Linux kernel image with appended Device Tree (`zImage-dtb`) |

---

## 3. ARM Linux Boot Protocol

Before jumping to `0x08100000`:
- **CPU Mode:** ARM 32-bit SVC mode.
- **Interrupts:** IRQ and FIQ disabled (`cpsid if`).
- **MMU & Caches:** MMU off (SCTLR bit 0 = 0), D-cache off (bit 2 = 0), I-cache off (bit 12 = 0).
- **Registers:**
  - `r0 = 0`
  - `r1 = 0xFFFFFFFF`
  - `r2 = 0` (kernel parses appended DTB)
- **Jump instruction:** `bx r3` (where `r3 = 0x08100000`).

---

## 4. Diagnostic Marker LBA 0x804

Sector LBA `0x804` (byte offset `0x100800`, 512 bytes):

| Offset | Type | Register / Description |
|---|---|---|
| `+0x00 .. +0x07` | ASCII (8 B) | Signature `"MODEMSTP"` |
| `+0x08 .. +0x0B` | uint32_t (LE) | `MODEMR` (`0xFFCC0020`) hardware config bits |
| `+0x0C .. +0x0F` | uint32_t (LE) | Reserved (`0x00000000`) |
| `+0x10 .. +0x13` | uint32_t (LE) | `MSTPCR0` (`0xFFC80030`, SCIF0-5, etc.) |
| `+0x14 .. +0x17` | uint32_t (LE) | `MSTPCR1` (`0xFFC80034`, TMU0-2, etc.) |
| `+0x18 .. +0x1B` | uint32_t (LE) | CPG reserved |
| `+0x1C .. +0x1F` | uint32_t (LE) | `MSTPCR3` (`0xFFC8003C`, DU, SDHI0-2, etc.) |
| `+0x20 .. +0x23` | uint32_t (LE) | CPG reserved |
| `+0x24 .. +0x27` | uint32_t (LE) | `MSTPCR5` (`0xFFC80044`) |
| `+0x28 .. +0x1FF` | bytes | Zero padding |
