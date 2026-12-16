# Clarion QY7 Bare-metal Bootloader (qy7-loader)

Autonomous bare-metal bootloader for Clarion QY7 (SH-4A) running from the SD update slot (`0x1F000` / `0x24000`).

## Features

- **Slot Format**: Boots from slot LBA `0x1F000` (Main) or `0x24000` (Mirror) via `BOOTENHN`.
- **WDT**: Left untouched. The watchdog policy is not changed by the loader.
- **Console Output**: Debug logs sent to SCIF6 (`0xFFE46000`). The loader keeps the IPL setup: 38400 8N1.
- **Diagnostics Markers**:
  - `LBA 0x810`: Boot stage indicator (`QY7BOOT1`, stage 1=INIT, stage 2=DONE).
  - `LBA 0x811`: Entry CPU registers (`QY7CPUST`: SR, PR, VBR, SP, CCR, MMUCR, PVR, CVR, PRR, R0..R14).
  - `LBA 0x812`: Display Micom RX communication log (`QY7PANEL`).
  - `LBA 0x813`: Entry state for DU, HPB-DMAC, and INTC (`QY7HWST1`).
- **Video & DU**:
  - Snapshots DU state, disables its planes, then initializes plane 1 at `0x0E700000`.
  - Draws the boot screen through uncached P2 framebuffer address `0xAE700000`.
  - Sends Display Micom initialization sequence over SCIF3 (`0xFFE43000`) including backlight enable.
  - Draws white screen with center `qy7-boot` banner.
- **Kernel Handoff**: Relocates Linux kernel uncached to `0xA8800000`, invalidates only the I-cache from P2, and jumps to `0x88800000`.

## Building

Requires Docker:
```bash
./build.sh
```
This fetches the official `kernel.org` `gcc-13.2.0-nolibc-sh4-linux` cross-compiler matching host architecture and compiles `qy7-boot.bin`.
