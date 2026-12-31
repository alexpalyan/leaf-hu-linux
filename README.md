# Linux SD card for Clarion QY7 and QY8 head units

One card image boots Linux 6.6 to a BusyBox shell on the screen of both
QY7 (SH-4A) and QY8652NB (ARM Cortex-A9) units. QY7 boots from its update
slot; QY8 detects the card and enters update mode automatically (BMF = 0x5A).

Everything runs from RAM. Nothing is written to NOR or NAND. The only writes
go to the card itself: diagnostic marker sectors `0x800..0x805` (QY8) and
`0x810..0x814` (QY7).

Status: both platforms boot to a BusyBox shell on real hardware. QY8 also
boots in the emulator and enters update mode automatically from the card.
QY7 has been tested in the emulator with QY7221NL and QY7201NE firmware.

## Build

Requirements: Docker, bash, Python 3.

```bash
./build.sh
```

Output: `out/linux-card.img` (override with `OUT_DIR=/some/dir ./build.sh`).
The script prints the SHA-256 of the image at the end. The QY7 loader leaves
DU ESCR02 unchanged by default. Set `QY7_ESCR02_FIX=1` when building to write
zero to ESCR02 during display initialization.

For a reproducible build, set both timestamps explicitly. The default values
come from the commit that last changed `kernel/files`:

```bash
SOURCE_DATE_EPOCH=1797447934 \
KBUILD_BUILD_TIMESTAMP='Tue Dec 16 19:05:34 2026' \
./build.sh
```

`SOURCE_DATE_EPOCH` controls generated file timestamps and FAT metadata;
`KBUILD_BUILD_TIMESTAMP` controls the kernel build timestamp.

## Write to a card

```bash
diskutil list                         # find the card, e.g. /dev/disk4
diskutil unmountDisk /dev/diskN
sudo dd if=linux-card.img of=/dev/rdiskN bs=4m
diskutil eject /dev/diskN
```

On Linux: `sudo dd if=linux-card.img of=/dev/sdX bs=4M conv=fsync`.

The card has a FAT32 volume `HULINUX` (256 MiB) after the boot slots; macOS
mounts it normally. The loaders do not read it — it is there for files.

| LBA | Content |
|---|---|
| `0x0` | MBR (one FAT32 partition) |
| `0x1` | `CLARION ID` marker and matching partition map |
| `0x800..0x805` | QY8 markers |
| `0x810..0x814` | QY7 markers |
| `0x1F000`, mirror `0x24000` | QY7 slot |
| `0xA3000` | QY8 slot |
| `0xC1000` | QY8 BASS header |
| `0xC3806..0xC3807` | QY8 MPUP headers |
| `0xD9001..` | FAT32 `HULINUX` (256 MiB) |

QY8 checks the `CLARION ID` marker at LBA 1 and uses the system-card area
before the FAT volume to select its update path. The reserved area is filled
with `0xFF`; the FAT32 volume begins at LBA `0xD9001`.

## What you should see

Boot progress is drawn on the screen; the last visible stage tells where it
stopped. Interactive QY7 shell input uses the SCIF6 UART described below.

**1. Loader** (right after power-on, a few seconds):
- QY7: white screen with a dark blue box and the text `QY7-boot`.
- QY8: white screen with black text `hu-boot` and a cyan frame.

**2. Colour bands**, 40 pixel rows each, drawn from the top over the loader
screen. Each band is one stage passed; the last band shows how far the kernel
got:

| Rows QY8 | Rows QY7 | Colour | Meaning |
|---|---|---|---|
| — | 0–39 | blue | loader reached the pre-kernel handoff |
| 0–39 | 40–79 | yellow | kernel decompression started |
| 40–79 | 80–119 | green | decompression OK |
| 80–119 | 80–119 (instead of green) | red | decompression failed |
| 120–159 | 120–159 | blue | `setup_arch` |
| 160–199 | 160–199 | magenta | memory init done |
| 200–239 | 200–239 | cyan | timers init done |
| 240–279 | 240–279 | orange | before `rest_init` |
| 280–319 | 280–319 | purple | before driver initcalls |
| 320–359 | 320–359 | grey | initcalls done |
| — | 384–391 | cyan | `cpu_init`, immediately before cache setup |
| — | 392–399 | orange | `cpu_init`, immediately before EXPMASK setup |
| — | 400–419 | red | first early-kernel entry marker |
| — | 420–439 | yellow | immediately before `cpu_init` |
| — | 440–459 | green | `cpu_init` returned |
| — | 460–479 | magenta | immediately before `start_kernel` |

While drivers initialise, rows 368–383 show the number and name of the
current initcall. If the unit hangs there, that name is the culprit — please
send a photo.

**3. Kernel log** scrolls on the screen for a few seconds.

**4. Shell.** The screen is cleared and shows:

```text
   Clarion QY7 / Nissan Leaf
   Linux kernel v6.6 LTS (Bare Metal)
   CPU: SH-4A
   Display: 800x480 RGB565 via SimpleFB @ 0x0E700000
   Console: ttySC0 (SCIF6 shell input/output, 38400 8N1)

[INIT] CPU-ID: PVR=… CVR=… PRR=…      (QY7 only)
[INIT] DIPSW=…
...
/ #
```

USB devices are visible in `dmesg` and at `/sys/bus/usb/devices/*/idVendor` and `idProduct`.

### QY8 networking

QY8 supports IPv4 and asynchronous PPP over serial ports. When QY8 finds
`HULINUX`, it keeps the volume mounted at `/mnt/hulinux` until shutdown.
The shell finds the static armhf tools `pppd` and `chat` in
`/mnt/hulinux/bin`. Use `ifconfig`, `route` or `ip` to inspect interfaces
and routes. The shell also works without the volume.

### QY8 SocketCAN

With HULINUX mounted, use the full iproute2 binary by path because BusyBox
comes first in the shell search path. On an authorized test bench:

```sh
/mnt/hulinux/bin/ip link set can0 up
/mnt/hulinux/bin/ip -details -statistics link show can0
candump can0
# From another shell on the bench:
cansend can0 603#0102030405060708
/mnt/hulinux/bin/ip link set can0 down
```

The fixed stock timing is nominally 500 kbit/s (inferred). See
`/mnt/hulinux/bin/ip -d link show can0` for the clock-derived rate.
The controller accepts Classical CAN standard data frames. RX defaults to
exact IDs `0x683 0x6A8 0x6AC 0x747 0x6D1`. Override the list with the kernel
argument `qy8_can.rx_ids=0x683,0x747` (up to 32 IDs). TX uses mailbox 63
with one outstanding frame. The interface is active and may acknowledge
traffic. There is no listen-only or accept-all mode.

#### Vehicle CAN through the sub-CPU

On QY8 with HULINUX mounted, init requests `can1` up in the background at
five seconds of kernel uptime (or as soon as the mount finishes if later).
See `/mnt/hulinux/logs/can1-boot-NNNN.log` for boot time, driver messages,
link state and RX counters. `canlisten` leaves an already-up interface up.

Link startup is asynchronous. While the protocol thread waits, `dormant` is
1 and carrier is off. Check `/sys/class/net/can1/carrier` for 1 before using
the link. If startup fails, the link stays administratively up with carrier
and dormant both 0. Cycle it down/up to retry. A down cancels pending startup.

HELLO pairs start every 1000 ms, with a 40 ms gap inside a pair. The first
valid version and transport ACK end the HELLO phase. The total HELLO budget
defaults to 30000 ms. Change `hello_period_ms` and `hello_timeout_ms` under
`/sys/module/qy8_scpu/parameters/` (100..300000 ms) before the next open.
Driver logs use milliseconds since Linux boot and the last attempt sent.

On QY8, HSCIF0 and HPB DMA channels 16/17 carry the vehicle link. The
sub-CPU owns the bus timing. Bring up the bridge on an authorized bench:

```sh
/mnt/hulinux/bin/ip link set can1 up
/mnt/hulinux/bin/ip -details -statistics link show can1
candump can1
# In another shell on the emulator with car=on:
cansend can1 123#100203
/mnt/hulinux/bin/ip link set can1 down
```

The default Vehicle.exe receive list (hex) is:

```text
002 180 1F9 260 280 284 285 286 2DE 354 355 421
481 50A 50D 510 54A 54B 551 57A 580 5A9 5B0 5B3
5BC 5C2 5C5 5E3 5EA 5ED 5F1 5F9 60D 625
```

Override it with `qy8_scpu.rx_ids=0x50a,0x5f9` on the kernel command line.
The parameter accepts up to 60 distinct standard IDs. Actual sub-CPU capacity
is unknown. IDs missing from the stock trace use the common registration
template. Only single-record Classical CAN data frames are supported.
One transmission waits for a matching sub-CPU reply before local echo.
The reply acknowledges the request at the protocol layer. Bus delivery
remains unconfirmed. A timeout stops the link to avoid duplicate transmission.
Bring the interface down and up to reconnect.

#### Manual CAN checks

With HULINUX mounted, run these commands from the QY8 shell:

```sh
sh /mnt/hulinux/bin/hwdiag          # read-only register snapshot and dmesg
sh /mnt/hulinux/bin/canlisten       # 60 seconds, or Ctrl-C
sh /mnt/hulinux/bin/canlisten 20    # custom duration in seconds
```

Run `hwdiag` before and after `canlisten`.
It reads QY8 clock, serial (including SCSPTR), pin mux, GPIO0-4, CAN and
DMA registers and saves the kernel log in `/mnt/hulinux/logs/hwdiag-NNNN.log`. A failed can1 startup
also records the protocol step, RX prefix and registers before teardown.
The kernel reports clock rates from the device tree.

`canlisten` logs each link attempt independently and captures timestamped
frames on each administratively up link. It prints counts by link and ID and
appends link statistics and `dmesg` even if both opens fail. It sends no
application frames. The controller can acknowledge traffic, and opening
can1 registers IDs with the sub-CPU. The commands restore the original link
state and sync numbered logs under `/mnt/hulinux/logs/`.

The diagnostic card image omits `tcutp` and `cansend` so it has no manual
CAN transmit tool. Its `canlisten` dependencies (`candump` and `ip`) remain
in `/bin` alongside `hwdiag`.

To compare HSCIF0 flow control, start with can1 down. Run `canlisten` at
the stock setting (`0x08`, hardware RTS/CTS), then repeat without MCE:

```sh
/mnt/hulinux/bin/ip link set can1 down
sh /mnt/hulinux/bin/canlisten 20
echo 0x00 > /sys/module/qy8_scpu/parameters/scfcr
sh /mnt/hulinux/bin/canlisten 20
echo 0x08 > /sys/module/qy8_scpu/parameters/scfcr
```

Only `0x00` and `0x08` are accepted. The next can1 open applies the value.
If can1 is already up, bring it down first with
`/mnt/hulinux/bin/ip link set can1 down`. Compare the numbered logs for
the requested SCFCR, its readback and SCSPTR on failure.

Write distinct standard IDs to `/sys/module/qy8_can/parameters/rx_ids`
(up to 32) or `/sys/module/qy8_scpu/parameters/rx_ids` (up to 60).
Each write replaces the list. Changes apply on the next interface open.

`tcutp` adds `0x783` to each selected list until replaced or rebooted and
cycles selected links that are already up. It skips a full list missing
that ID. It sends one `746#023E01FFFFFFFFFF` per link in sequence and logs
one second of replies. Look for `027E01` (positive) or `037F3E` plus the
reason byte (negative). The TCU route is unknown. Repeat only manually.

### QY7 shell console

The QY7 shell uses SCIF6 exclusively for stdin, stdout, and stderr through
`/dev/ttySC0` at 38400 baud, 8N1, the same speed the IPL uses, so one terminal
setting covers the whole boot. The display shows kernel boot messages, then
the banner and `[INIT]` lines above, which also go to SCIF6; the BusyBox prompt
and command output are on SCIF6 only.

On QY7, the shell banner prints `CPU-ID` (`PVR`/`CVR`/`PRR`) and `DIPSW` on
both the display and SCIF6.

If the screen stays black (no loader screen), the slot was not loaded. If it
stops on the loader screen with no bands, the kernel never started. In both
cases read the markers.

## Reading the markers

After a failed boot put the card back into the computer (ignore any
"format disk?" prompt) and run:

```bash
sudo python3 tools/read_marker_qy7.py /dev/rdiskN   # QY7
sudo python3 tools/read_marker_qy8.py /dev/rdiskN   # QY8
```

`0x810`/`0x800`: loader stage (1 = started, 2 = jumped to the kernel).
`0x811`/`0x805`: CPU state on entry, including PVR/CVR/PRR and CCR before and
after the loader's I-cache invalidation. `0x812`/`0x804`: display panel
exchange. QY7 `0x813`: DU registers, active HPB-DMAC channels and status,
INTEVT, and INT2 mask/pending state captured before loader initialization.
QY7 `0x814`: WDT and TMU0 counter samples taken 100 ms apart, the WDT control
value, and the TMU0 clock used to estimate the counter rate and WDT overflow
period. QY7 `0x815..0x817`: pre-init snapshot of QY7 DU, CPG, ROSE, PFC, and
GPIO registers:

```bash
python3 tools/read_marker_qy7.py /dev/rdiskN
```

If Linux stops responding, replace its card with the stock card and wait for
the WDT reset; the IPL can then boot the stock system. Do not remove power
while the unit is still writing to the card.

At the BusyBox shell, use `poweroff -f` to request QY7 power-off through the
kernel's QY7 hold-power handler. Plain `poweroff` asks PID 1 to shut down and
is not handled by this minimal init.

## License

This project is licensed under the GNU General Public License v2.0 (`GPL-2.0-only`) — see [`LICENSE`](LICENSE).
