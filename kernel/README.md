# Clarion Linux Kernel Source and Build Infrastructure

Unified Linux 6.6 LTS kernel source trees, patches, and build infrastructure
for Clarion automotive head units:
- Clarion QY7 (Leaf ZE0/AZE0, Renesas SH-4A, `arch/sh`)
- Clarion QY8 / QY8652NB (Leaf ZE1, Renesas R-Car M1A ARM Cortex-A9, `arch/arm`)

## Structure

```text
kernel/
├── build.sh            # Unified multi-target build script (targets: qy7 | qy8 | all)
├── files/              # Custom board and driver files overlayed onto Linux tree
│   ├── arch/arm/       # ARM-specific hooks and diagnostic display
│   ├── arch/sh/        # SH-4A board driver (board-clarion-qy7.c) and diag hooks
│   └── include/linux/  # Common diag-bands.h header
├── patches/            # Minimal patch set applied cleanly to Linux v6.6 LTS
│   ├── 0001-common-diag-bands.patch  # init/Kconfig and init/main.c hooks
│   ├── 0002-arch-sh.patch            # arch/sh board and decompressor hooks
│   └── 0003-arch-arm.patch           # arch/arm decompressor and Makefile hooks
├── initramfs/          # Minimal dual-architecture initramfs
│   └── init.c          # Interactive root shell and board info reporting
├── configs/            # Modular Kconfig fragments applied on top of allnoconfig
│   ├── common.fragment # Base kernel subsystems (devtmpfs, SimpleFB, fbcon, SCIF)
│   ├── qy7.fragment    # SH-4A board, memory geometry, and command line
│   └── qy8.fragment    # R-Car M1A SoC, OF, GIC, and display orientation
└── dts/                # Flattened Device Tree sources for ARM platforms
    ├── clarion-qy8.dtsi      # Common QY8 SoC, memory, and peripheral definitions
    └── clarion-qy8-g218.dts  # Board DTS for G218 (Nissan Leaf ZE1)
```

## Build

```bash
./kernel/build.sh all
```
Or for a specific target:
```bash
./kernel/build.sh qy7
./kernel/build.sh qy8
```
