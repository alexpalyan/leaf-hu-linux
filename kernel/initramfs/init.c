// SPDX-License-Identifier: GPL-2.0-only
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/reboot.h>
#include <signal.h>
#include <errno.h>
#include <stdint.h>
#include <stdarg.h>
#if defined(__arm__)
#include <dirent.h>
#include <time.h>
#include <sys/syscall.h>
#endif
#if defined(__sh__)
static volatile sig_atomic_t power_action;
static int screen_fd = -1;
static void dual_printf(const char *fmt, ...);

/* Trace through printk: it does not depend on the UART interrupt. */
static void init_mark(const char *text)
{
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);

    if (fd >= 0) {
        write(fd, text, strlen(text));
        close(fd);
    }
}

static void init_signal_handler(int signo)
{
    if (signo == SIGUSR1 || signo == SIGUSR2) {
        power_action = signo;
    } else if (signo == SIGTERM) {
        power_action = SIGTERM;
    }
}

static void handle_power_action(void)
{
    sig_atomic_t action = power_action;

    if (!action) {
        return;
    }
    power_action = 0;

    if (action == SIGTERM) {
        dual_printf("[INIT] reboot is not supported; use poweroff\n");
        return;
    }

    dual_printf("[INIT] poweroff requested (signal %d)\n", (int)action);
    sync();
    reboot(RB_POWER_OFF);
    dual_printf("[INIT] reboot(RB_POWER_OFF) failed: %d\n", errno);
}

/* Print init diagnostics to the SCIF6 console and to the screen. */
static void dual_printf(const char *fmt, ...)
{
    va_list args, screen_args;
    va_start(args, fmt);
    va_copy(screen_args, args);
    if (screen_fd >= 0) {
        vdprintf(screen_fd, fmt, screen_args);
    }
    va_end(screen_args);
    vprintf(fmt, args);
    va_end(args);
    fflush(stdout);
}

/* Retrieve CPU-ID line (PVR, CVR, PRR) from kernel log buffer via klogctl */
static void print_cpu_id(void)
{
    char buf[16384];
    int n = klogctl(3, buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        char *p = strstr(buf, "PVR=");
        if (p) {
            char line[128];
            int i = 0;
            while (p[i] && p[i] != '\n' && p[i] != '\r' && i < (int)sizeof(line) - 1) {
                line[i] = p[i];
                i++;
            }
            line[i] = '\0';
            dual_printf("[INIT] CPU-ID: %s\n", line);
            return;
        }
    }
    dual_printf("[INIT] CPU-ID: unknown\n");
}

/* Read DIPSW via /dev/mem: 16-bit word at PA 0x19400002, bits 12..14 */
static int read_qy7_dipsw(uint16_t *raw, uint8_t *val)
{
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) {
        return -1;
    }
    void *p = mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, fd, 0x19400000);
    close(fd);
    if (p == MAP_FAILED) {
        return -1;
    }
    *raw = *(volatile uint16_t *)((uint8_t *)p + 0x02);
    *val = (*raw & 0x7000) >> 12;
    munmap(p, 0x1000);
    return 0;
}

#elif defined(__arm__)

#define QY8_NOR_BASE          0x00000000u
#define QY8_NOR_SECTOR_OFF    0x00100000u
#define QY8_NOR_SECTOR_SIZE   0x00020000u
#define QY8_NOR_VEUP_BYTES    0x00000102u
#define QY8_NOR_WRITE_BYTES   0x00000400u
#define QY8_NOR_BMF_OFF       0x00000010u
#define QY8_NOR_UNLOCK0       0x00000aaau
#define QY8_NOR_UNLOCK1       0x00000554u
#define QY8_NOR_ID_MANUF      0x0089u
#define QY8_NOR_ID_DEVICE     0x227eu
#define QY8_WDT_BASE          0xffcc0000u
#define QY8_NOR_ERASE_TIMEOUT_SEC 10
#define QY8_NOR_PROGRAM_TIMEOUT_SEC 1

enum qy8_nor_clear_result {
    QY8_NOR_CLEAR_OK,
    QY8_NOR_CLEAR_NOT_WRITTEN,
    QY8_NOR_CLEAR_ERASE_FAILED,
    QY8_NOR_CLEAR_SECTOR_ERASED,
    QY8_NOR_CLEAR_VERIFY_FAILED,
};

static volatile sig_atomic_t power_action;
static void dual_printf(const char *fmt, ...);

static void qy8_nor_unlock(volatile uint16_t *flash)
{
    flash[QY8_NOR_UNLOCK0 / 2] = 0x00aa;
    flash[QY8_NOR_UNLOCK1 / 2] = 0x0055;
}

static void qy8_nor_write_buffer_abort_reset(volatile uint16_t *flash)
{
    qy8_nor_unlock(flash);
    flash[QY8_NOR_UNLOCK0 / 2] = 0x00f0;
}

static int qy8_nor_timeout_expired(const struct timespec *start,
                                   time_t timeout_sec)
{
    struct timespec now;
    time_t elapsed;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return 1;

    elapsed = now.tv_sec - start->tv_sec;
    if (elapsed > timeout_sec)
        return 1;
    if (elapsed < timeout_sec)
        return 0;
    return now.tv_nsec >= start->tv_nsec;
}

static enum qy8_nor_clear_result qy8_clear_bmf(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    struct timespec timeout_start;
    if (fd < 0) {
        dual_printf("[shutdown] /dev/mem open failed: %d\n", errno);
        return QY8_NOR_CLEAR_NOT_WRITTEN;
    }

    const size_t flash_map_size = QY8_NOR_SECTOR_OFF + QY8_NOR_SECTOR_SIZE;
    volatile uint16_t *flash = mmap(NULL, flash_map_size,
                                  PROT_READ | PROT_WRITE, MAP_SHARED,
                                  fd, QY8_NOR_BASE);
    close(fd);
    if (flash == MAP_FAILED) {
        dual_printf("[shutdown] NOR mmap failed: %d\n", errno);
        return QY8_NOR_CLEAR_NOT_WRITTEN;
    }
    volatile uint16_t *nor = flash + QY8_NOR_SECTOR_OFF / 2;

    /*
     * The QY8 LeafSDTools Exit Update Mode trace uses AMD autoselect with
     * AA@0x0AAA, 55@0x0554, 90@0x0AAA, then F0 to return to array mode.
     */
    flash[0] = 0x00f0;
    qy8_nor_unlock(flash);
    flash[QY8_NOR_UNLOCK0 / 2] = 0x0090;
    uint16_t manuf = flash[0];
    uint16_t device = flash[1];
    flash[0] = 0x00f0;
    if (manuf != QY8_NOR_ID_MANUF || device != QY8_NOR_ID_DEVICE) {
        dual_printf("[shutdown] CFI ID mismatch: %04x:%04x\n", manuf, device);
        munmap((void *)flash, flash_map_size);
        return QY8_NOR_CLEAR_NOT_WRITTEN;
    }

    uint16_t bmf = nor[QY8_NOR_BMF_OFF / 2];
    if (bmf != 0x005a) {
        dual_printf("[shutdown] BMF guard failed: %04x (expected 005a)\n", bmf);
        munmap((void *)flash, flash_map_size);
        return QY8_NOR_CLEAR_NOT_WRITTEN;
    }

    uint32_t checksum = 0;
    for (unsigned int i = 0; i < 0x100; i++)
        checksum += (i & 1) ? (nor[i / 2] >> 8) : (nor[i / 2] & 0xff);
    checksum &= 0xffff;
    uint16_t stored_checksum = nor[0x100 / 2];
    if (stored_checksum != checksum) {
        dual_printf("[shutdown] VEUP checksum guard failed: %04x != %04x\n",
                    stored_checksum, (unsigned int)checksum);
        munmap((void *)flash, flash_map_size);
        return QY8_NOR_CLEAR_NOT_WRITTEN;
    }

    /* The traced Exit Update path only carries VEUP plus its 16-bit sum. */
    for (unsigned int i = QY8_NOR_VEUP_BYTES / 2;
         i < QY8_NOR_SECTOR_SIZE / 2; i++) {
        if (nor[i] != 0xffff) {
            dual_printf("[shutdown] NOR guard failed at %08x: %04x\n",
                        QY8_NOR_SECTOR_OFF + i * 2, nor[i]);
            munmap((void *)flash, flash_map_size);
            return QY8_NOR_CLEAR_NOT_WRITTEN;
        }
    }

    uint16_t write_buffer[QY8_NOR_WRITE_BYTES / 2];
    for (unsigned int i = 0; i < QY8_NOR_WRITE_BYTES / 2; i++)
        write_buffer[i] = 0xffff;
    for (unsigned int i = 0; i < 0x100 / 2; i++)
        write_buffer[i] = nor[i];
    write_buffer[QY8_NOR_BMF_OFF / 2] = 0;
    uint32_t new_checksum = 0;
    for (unsigned int i = 0; i < 0x100; i++)
        new_checksum += (i & 1) ? (write_buffer[i / 2] >> 8)
                                : (write_buffer[i / 2] & 0xff);
    new_checksum &= 0xffff;
    write_buffer[0x100 / 2] = (uint16_t)new_checksum;

    dual_printf("[shutdown] CFI %04x:%04x, BMF=%04x; erasing VEUP\n",
                manuf, device, bmf);
    /* LeafSDTools CApi_SetBootMode(0): AA/55/80, AA/55, 30 at 0x100000. */
    qy8_nor_unlock(flash);
    flash[QY8_NOR_UNLOCK0 / 2] = 0x0080;
    qy8_nor_unlock(flash);
    nor[0] = 0x0030;

    if (clock_gettime(CLOCK_MONOTONIC, &timeout_start) != 0) {
        dual_printf("[shutdown] monotonic clock failed during erase: %d\n",
                    errno);
        nor[0] = 0x00f0;
        munmap((void *)flash, flash_map_size);
        return QY8_NOR_CLEAR_ERASE_FAILED;
    }

    int erased = 0;
    for (;;) {
        uint16_t first = nor[0];
        uint16_t second = nor[0];
        if (first & 0x0020) { /* DQ5: confirm timeout/error with one more read. */
            uint16_t third = nor[0];
            if ((second ^ third) & 0x0040) {
                dual_printf("[shutdown] NOR erase DQ5 error\n");
                break;
            }
        }
        if (!((first ^ second) & 0x0040) && (second & 0x0080)) {
            erased = 1;
            break;
        }
        if (qy8_nor_timeout_expired(&timeout_start,
                                    QY8_NOR_ERASE_TIMEOUT_SEC))
            break;
        usleep(1);
    }
    nor[0] = 0x00f0;
    if (!erased) {
        dual_printf("[shutdown] NOR erase timed out; no BMF restore\n");
        munmap((void *)flash, flash_map_size);
        return QY8_NOR_CLEAR_ERASE_FAILED;
    }

    int sector_erased = 1;
    for (unsigned int i = 0; sector_erased && i < QY8_NOR_SECTOR_SIZE / 2; i++)
        sector_erased = nor[i] == 0xffff;
    if (!sector_erased) {
        dual_printf("[shutdown] VEUP erase verification failed\n");
        munmap((void *)flash, flash_map_size);
        return QY8_NOR_CLEAR_ERASE_FAILED;
    }

    /* Traced CApi write-buffer command: 25, 01FF, 512 words, 29. */
    qy8_nor_unlock(flash);
    nor[0] = 0x0025;
    nor[0] = QY8_NOR_WRITE_BYTES / 2 - 1;
    for (unsigned int i = 0; i < QY8_NOR_WRITE_BYTES / 2; i++)
        nor[i] = write_buffer[i];
    nor[0] = 0x0029;

    if (clock_gettime(CLOCK_MONOTONIC, &timeout_start) != 0) {
        dual_printf("[shutdown] monotonic clock failed during programming: %d\n",
                    errno);
        qy8_nor_write_buffer_abort_reset(flash);
        munmap((void *)flash, flash_map_size);
        return QY8_NOR_CLEAR_SECTOR_ERASED;
    }

    int programmed = 0;
    volatile uint16_t *last_word = nor + QY8_NOR_WRITE_BYTES / 2 - 1;
    for (;;) {
        uint16_t first = *last_word;
        uint16_t second = *last_word;
        if (first & 0x0020) {
            uint16_t third = *last_word;
            if ((second ^ third) & 0x0040) {
                dual_printf("[shutdown] NOR program DQ5 error\n");
                break;
            }
        }
        if (!((first ^ second) & 0x0040) &&
            (second & 0x0080) == (write_buffer[QY8_NOR_WRITE_BYTES / 2 - 1] & 0x0080)) {
            programmed = 1;
            break;
        }
        if (qy8_nor_timeout_expired(&timeout_start,
                                    QY8_NOR_PROGRAM_TIMEOUT_SEC))
            break;
        usleep(1);
    }
    if (!programmed) {
        qy8_nor_write_buffer_abort_reset(flash);
        dual_printf("[shutdown] NOR write-buffer abort reset sent\n");
        munmap((void *)flash, flash_map_size);
        return QY8_NOR_CLEAR_SECTOR_ERASED;
    }
    flash[0] = 0x00f0;

    uint32_t verify_sum = 0;
    for (unsigned int i = 0; i < 0x100; i++)
        verify_sum += (i & 1) ? (nor[i / 2] >> 8) : (nor[i / 2] & 0xff);
    verify_sum &= 0xffff;
    int valid = nor[QY8_NOR_BMF_OFF / 2] == 0 &&
                nor[0x100 / 2] == verify_sum &&
                verify_sum == new_checksum;
    for (unsigned int i = QY8_NOR_VEUP_BYTES / 2;
         valid && i < QY8_NOR_SECTOR_SIZE / 2; i++)
        valid = nor[i] == 0xffff;
    dual_printf("[shutdown] VEUP verify: BMF=%04x checksum=%04x (%s)\n",
                nor[QY8_NOR_BMF_OFF / 2], nor[0x100 / 2],
                valid ? "ok" : "failed");
    munmap((void *)flash, flash_map_size);
    return valid ? QY8_NOR_CLEAR_OK : QY8_NOR_CLEAR_VERIFY_FAILED;
}

static void handle_power_action(void)
{
    sig_atomic_t action = power_action;
    if (!action)
        return;
    power_action = 0;

    dual_printf("[shutdown] requested (signal %d); syncing\n", (int)action);
    sync();
    enum qy8_nor_clear_result clear_result = qy8_clear_bmf();
    if (clear_result == QY8_NOR_CLEAR_NOT_WRITTEN) {
        dual_printf("[shutdown] nothing written; NOR guard failed; watchdog not armed\n");
        return;
    }
    if (clear_result == QY8_NOR_CLEAR_ERASE_FAILED) {
        dual_printf("[shutdown] erase failed; NOR state uncertain; watchdog not armed\n");
        return;
    }
    if (clear_result == QY8_NOR_CLEAR_SECTOR_ERASED) {
        dual_printf("[shutdown] sector erased, VEUP block not programmed; watchdog not armed\n");
        return;
    }
    if (clear_result == QY8_NOR_CLEAR_VERIFY_FAILED) {
        dual_printf("[shutdown] VEUP was programmed; verification mismatch; watchdog not armed\n");
        return;
    }

    dual_printf("[shutdown] BMF normalized; remove the card now\n");
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (fd < 0) {
        dual_printf("[shutdown] /dev/mem open for WDT failed: %d\n", errno);
        return;
    }
    volatile uint32_t *wdt = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, fd, QY8_WDT_BASE);
    close(fd);
    if (wdt == MAP_FAILED) {
        dual_printf("[shutdown] WDT mmap failed: %d\n", errno);
        return;
    }
    /*
     * QY8652NB Software Update (T269): WTCNT=1,250,000 with key 0x5A,
     * RSTCR=0x550F4240, then WTCSR=0xA50000C0. This is the observed
     * QY8652NB Software Update watchdog restart sequence.
     */
    wdt[0] = 0x5a1312d0;
    wdt[2] = 0x550f4240;
    wdt[1] = 0xa50000c0;
    munmap((void *)wdt, 0x1000);
    for (;;)
        pause();
}

static void init_signal_handler(int signo)
{
    if (signo == SIGUSR1)
        power_action = signo;
}

#define QY8_USBPHY_BASE 0xFFE70800u
#define QY8_USBPHY_MAP_BASE 0xFFE70000u
#define QY8_USBPCTRL0   0x00u
#define QY8_USBPCTRL1   0x04u
#define QY8_USBST       0x08u
#define QY8_USBEH0      0x0Cu
#define QY8_USBOH0      0x1Cu
#define QY8_USBCTL0     0x58u
#define QY8_HSQCTL1     0x24u
#define QY8_HSQCTL2     0x28u
#define QY8_PHY_ENB     (1u << 0)
#define QY8_PLL_ENB     (1u << 1)
#define QY8_PHY_RST     (1u << 2)
#define QY8_ST_ACT      (1u << 31)
#define QY8_ST_PLL      (1u << 30)

static int screen_fd = -1;
static int serial_fd = -1;
static int report_fd = -1;

static volatile uint32_t *map_mmio_page(uint32_t base, int *fd_out)
{
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0)
        return NULL;
    uint32_t page = base & ~0xfffu;
    void *map = mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, fd, (off_t)page);
    if (map == MAP_FAILED) {
        close(fd);
        return NULL;
    }
    *fd_out = fd;
    return (volatile uint32_t *)((uint8_t *)map + (base & 0xfffu));
}

static volatile uint32_t *map_mmio_page_rw(uint32_t base, int *fd_out)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0)
        return NULL;
    uint32_t page = base & ~0xfffu;
    void *map = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                     MAP_SHARED, fd, (off_t)page);
    if (map == MAP_FAILED) {
        close(fd);
        return NULL;
    }
    *fd_out = fd;
    return (volatile uint32_t *)((uint8_t *)map + (base & 0xfffu));
}

static void unmap_mmio_page(volatile uint32_t *regs, uint32_t base, int fd)
{
    if (regs)
        munmap((void *)((uintptr_t)regs - (base & 0xfffu)), 0x1000);
    if (fd >= 0)
        close(fd);
}

static void report_qy8_registers(const char *when)
{
    static const uint32_t pfc_offsets[] = {
        0x000, 0x004, 0x008, 0x00c, 0x010, 0x014,
        0x020, 0x024, 0x028, 0x02c, 0x030, 0x034, 0x038, 0x03c,
        0x040, 0x044, 0x048, 0x050, 0x054,
        0x100, 0x104, 0x108, 0x10c, 0x110, 0x114,
    };
    int fd = -1;
    volatile uint32_t *pfc = map_mmio_page(0xfffc0000, &fd);
    if (!pfc) {
        dual_printf("[REG] %s PFC read failed: %d\n", when, errno);
    } else {
        dual_printf("[REG] %s PFC", when);
        for (size_t i = 0; i < sizeof(pfc_offsets) / sizeof(pfc_offsets[0]); i++)
            dual_printf(" %08x=%08x", 0xfffc0000u + pfc_offsets[i],
                        pfc[pfc_offsets[i] / 4]);
        dual_printf("\n");
        unmap_mmio_page(pfc, 0xfffc0000, fd);
    }

    for (unsigned int bank = 0; bank < 6; bank++) {
        uint32_t base = 0xffc40000u + bank * 0x1000u;
        fd = -1;
        volatile uint32_t *gpio = map_mmio_page(base, &fd);
        if (!gpio) {
            dual_printf("[REG] %s GPIO%u read failed: %d\n", when, bank, errno);
            continue;
        }
        dual_printf("[REG] %s GPIO%u INOUTSEL=%08x OUTDT=%08x INDT=%08x\n",
                    when, bank, gpio[0x04 / 4], gpio[0x08 / 4], gpio[0x0c / 4]);
        unmap_mmio_page(gpio, base, fd);
    }

    fd = -1;
    volatile uint32_t *tmu = map_mmio_page(0xffd80000, &fd);
    if (!tmu) {
        dual_printf("[REG] %s TMU read failed: %d\n", when, errno);
    } else {
        dual_printf("[REG] %s TMU TSTR=%08x", when, tmu[0x04 / 4]);
        for (unsigned int ch = 0; ch < 3; ch++) {
            uint32_t off = 0x08u + ch * 0x0cu;
            dual_printf(" CH%u(TCOR=%08x,TCNT=%08x,TCR=%08x)", ch,
                        tmu[off / 4], tmu[(off + 4) / 4], tmu[(off + 8) / 4]);
        }
        dual_printf("\n");
        unmap_mmio_page(tmu, 0xffd80000, fd);
    }

    fd = -1;
    volatile uint32_t *cpg = map_mmio_page(0xffc80000, &fd);
    if (!cpg) {
        dual_printf("[REG] %s CPG read failed: %d\n", when, errno);
    } else {
        dual_printf("[REG] %s CPG FRQCRB=%08x FRQCRC=%08x FRQCRD=%08x\n",
                    when, cpg[0x04 / 4], cpg[0x08 / 4], cpg[0x0c / 4]);
        dual_printf("[REG] %s CPG MSTPCR0=%08x MSTPCR1=%08x MSTPCR3=%08x MSTPCR5=%08x\n",
                    when, cpg[0x30 / 4], cpg[0x34 / 4], cpg[0x3c / 4], cpg[0x54 / 4]);
        unmap_mmio_page(cpg, 0xffc80000, fd);
    }

    fd = -1;
    volatile uint32_t *phy = map_mmio_page(QY8_USBPHY_BASE, &fd);
    if (!phy) {
        dual_printf("[REG] %s USBPHY read failed: %d\n", when, errno);
    } else {
        dual_printf("[REG] %s USBPHY PCTRL0=%08x PCTRL1=%08x USBST=%08x USBEH0=%08x USBOH0=%08x\n",
                    when, phy[QY8_USBPCTRL0 / 4], phy[QY8_USBPCTRL1 / 4],
                    phy[QY8_USBST / 4], phy[QY8_USBEH0 / 4], phy[QY8_USBOH0 / 4]);
        unmap_mmio_page(phy, QY8_USBPHY_BASE, fd);
    }

    fd = -1;
    volatile uint32_t *mode_reg = map_mmio_page(0xffe71800u, &fd);
    if (!mode_reg) {
        dual_printf("[REG] %s USB mode candidate 0xffe71800 read failed: %d\n",
                    when, errno);
    } else {
        dual_printf("[REG] %s USB mode candidate 0xffe71800=%08x\n",
                    when, mode_reg[0]);
        unmap_mmio_page(mode_reg, 0xffe71800u, fd);
    }

    const uint32_t host_base[] = { 0xffe70000u, 0xffe70400u };
    const char *host_name[] = { "EHCI", "OHCI" };
    for (unsigned int host = 0; host < 2; host++) {
        fd = -1;
        volatile uint32_t *regs = map_mmio_page(host_base[host], &fd);
        if (!regs) {
            dual_printf("[REG] %s %s read failed: %d\n", when, host_name[host], errno);
            continue;
        }
        dual_printf("[REG] %s %s", when, host_name[host]);
        for (unsigned int i = 0; i < 16; i++)
            dual_printf(" +%02x=%08x", i * 4, regs[i]);
        if (host == 0)
            dual_printf(" IPBUF(+94)=%08x IPBUF_EN(+9c)=%08x",
                        regs[0x94 / 4], regs[0x9c / 4]);
        dual_printf("\n");
        unmap_mmio_page(regs, host_base[host], fd);
    }
}

static void report_qy8_usb_phy_block(const char *when, uint32_t base,
                                     const char *name)
{
    int fd = -1;
    volatile uint32_t *regs = map_mmio_page(base, &fd);
    if (!regs) {
        dual_printf("[PHY-DUMP] %s %s map failed errno=%d\n", when, name, errno);
        return;
    }
    dual_printf("[PHY-DUMP] %s %s base=%08x", when, name, base);
    for (unsigned int offset = 0; offset < 0x100; offset += 4)
        dual_printf(" %02x=%08x", offset, regs[offset / 4]);
    dual_printf("\n");
    unmap_mmio_page(regs, base, fd);
}

static void report_qy8_usb_phy_blocks(const char *when)
{
    report_qy8_usb_phy_block(when, QY8_USBPHY_BASE, "PHY");
    report_qy8_usb_phy_block(when, 0xffe76000u, "HSQ");
    report_qy8_usb_phy_block(when, 0xffe70000u, "EHCI");
    report_qy8_usb_phy_block(when, 0xffe70400u, "OHCI");
    report_qy8_usb_phy_block(when, 0xffe71800u, "USBMODE");
}

static uint64_t timespec_ns(const struct timespec *ts)
{
    return (uint64_t)ts->tv_sec * 1000000000ull + (uint64_t)ts->tv_nsec;
}

static void report_wait_result(const char *name, int result, int error,
                               uint64_t start_ns, uint64_t end_ns)
{
    dual_printf("[TIME] %s result=%d errno=%d delta_mono_ns=%llu\n",
                name, result, error,
                (unsigned long long)(end_ns - start_ns));
}

static void report_wait_syscalls(void)
{
    struct timespec request = { .tv_sec = 1, .tv_nsec = 0 };
    struct timespec remain;
    struct timespec before, after;
    int result, error;

    clock_gettime(CLOCK_MONOTONIC, &before);
    errno = 0;
    result = (int)sleep(1);
    error = errno;
    clock_gettime(CLOCK_MONOTONIC, &after);
    report_wait_result("libc sleep(1)", result, error,
                       timespec_ns(&before), timespec_ns(&after));

    clock_gettime(CLOCK_MONOTONIC, &before);
    errno = 0;
    result = nanosleep(&request, &remain);
    error = errno;
    clock_gettime(CLOCK_MONOTONIC, &after);
    report_wait_result("libc nanosleep(1)", result, error,
                       timespec_ns(&before), timespec_ns(&after));

    clock_gettime(CLOCK_MONOTONIC, &before);
    errno = 0;
    result = clock_nanosleep(CLOCK_MONOTONIC, 0, &request, &remain);
    error = errno;
    clock_gettime(CLOCK_MONOTONIC, &after);
    report_wait_result("libc clock_nanosleep(1)", result, error,
                       timespec_ns(&before), timespec_ns(&after));

#ifdef __NR_nanosleep
    clock_gettime(CLOCK_MONOTONIC, &before);
    errno = 0;
    result = syscall(__NR_nanosleep, &request, &remain);
    error = errno;
    clock_gettime(CLOCK_MONOTONIC, &after);
    report_wait_result("syscall __NR_nanosleep(1)", result, error,
                       timespec_ns(&before), timespec_ns(&after));
#else
    dual_printf("[TIME] __NR_nanosleep is not defined by target headers\n");
#endif

#ifdef __NR_clock_nanosleep_time64
    struct { int64_t tv_sec; int64_t tv_nsec; } request64 = { 1, 0 }, remain64;
    clock_gettime(CLOCK_MONOTONIC, &before);
    errno = 0;
    result = syscall(__NR_clock_nanosleep_time64, CLOCK_MONOTONIC, 0,
                     &request64, &remain64);
    error = errno;
    clock_gettime(CLOCK_MONOTONIC, &after);
    report_wait_result("syscall __NR_clock_nanosleep_time64(1)", result, error,
                       timespec_ns(&before), timespec_ns(&after));
#else
    dual_printf("[TIME] __NR_clock_nanosleep_time64 is not defined by target headers\n");
#endif
}

static void report_tmu_clock_probe(void)
{
    int fd = -1;
    volatile uint32_t *tmu = map_mmio_page(0xffd80000, &fd);
    if (!tmu) {
        dual_printf("[TIME] TMU ch1 probe unavailable: %d\n", errno);
        return;
    }

    report_wait_syscalls();

    struct timespec mono0, mono1, real0, real1;
    clock_gettime(CLOCK_MONOTONIC, &mono0);
    clock_gettime(CLOCK_REALTIME, &real0);
    uint32_t count0 = tmu[0x18 / 4];
    struct timespec delay = { .tv_sec = 1, .tv_nsec = 0 };
    int wait_result = 0;
    while (nanosleep(&delay, &delay) < 0) {
        if (errno != EINTR) {
            wait_result = errno;
            break;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &mono1);
    clock_gettime(CLOCK_REALTIME, &real1);
    uint32_t count1 = tmu[0x18 / 4];

    char date0[64] = "unknown", date1[64] = "unknown";
    struct tm tm0, tm1;
    if (localtime_r(&real0.tv_sec, &tm0))
        strftime(date0, sizeof(date0), "%Y-%m-%dT%H:%M:%S%z", &tm0);
    if (localtime_r(&real1.tv_sec, &tm1))
        strftime(date1, sizeof(date1), "%Y-%m-%dT%H:%M:%S%z", &tm1);
    dual_printf("[TIME] TMU ch1 sample1 date=%s.%09ld mono_ns=%llu TCNT=%08x\n",
                date0, real0.tv_nsec, (unsigned long long)timespec_ns(&mono0), count0);
    dual_printf("[TIME] TMU ch1 sample2 requested_sleep_ns=1000000000 date=%s.%09ld mono_ns=%llu TCNT=%08x delta_mono_ns=%llu delta_tcnt_down=%u\n",
                date1, real1.tv_nsec, (unsigned long long)timespec_ns(&mono1), count1,
                (unsigned long long)(timespec_ns(&mono1) - timespec_ns(&mono0)),
                (uint32_t)(count0 - count1));
    if (wait_result)
        dual_printf("[TIME] one-second nanosleep failed: %d\n", wait_result);
    unmap_mmio_page(tmu, 0xffd80000, fd);
}

static void report_only_printf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    if (report_fd >= 0)
        vdprintf(report_fd, fmt, args);
    va_end(args);
}

static void dual_printf(const char *fmt, ...)
{
    va_list args, screen_args, report_args, serial_args;
    va_start(args, fmt);
    va_copy(screen_args, args);
    va_copy(report_args, args);
    va_copy(serial_args, args);
    if (screen_fd >= 0)
        vdprintf(screen_fd, fmt, screen_args);
    if (report_fd >= 0)
        vdprintf(report_fd, fmt, report_args);
    else if (serial_fd >= 0)
        vdprintf(serial_fd, fmt, serial_args);
    if (screen_fd < 0 && report_fd < 0 && serial_fd < 0)
        vprintf(fmt, args);
    va_end(serial_args);
    va_end(report_args);
    va_end(screen_args);
    va_end(args);
}

static int init_qy8_usb_phy(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        dual_printf("[PHY] /dev/mem open failed: %d\n", errno);
        return -1;
    }
    uint8_t *map = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                        MAP_SHARED, fd, QY8_USBPHY_MAP_BASE);
    close(fd);
    if (map == MAP_FAILED) {
        dual_printf("[PHY] mmap 0x%08x failed: %d\n", QY8_USBPHY_MAP_BASE, errno);
        return -1;
    }
    volatile uint32_t *regs = (volatile uint32_t *)(map +
                                            (QY8_USBPHY_BASE - QY8_USBPHY_MAP_BASE));

    uint32_t status = regs[QY8_USBST / 4];
    uint32_t ctl0_before = regs[QY8_USBCTL0 / 4];
    dual_printf("[PHY] WinCE-sequence start PCTRL0=%08x PCTRL1=%08x USBST=%08x USBCTL0=%08x\n",
                regs[QY8_USBPCTRL0 / 4], regs[QY8_USBPCTRL1 / 4],
                status, ctl0_before);

    /* WinCE NK QY8652NB: USBCTL0 |= 0x80 precedes the PHY sequence. */
    ctl0_before = regs[QY8_USBCTL0 / 4];
    regs[QY8_USBCTL0 / 4] = ctl0_before | 0x80u;
    dual_printf("[PHY] USBCTL0 RMW before=%08x after=%08x\n",
                ctl0_before, regs[QY8_USBCTL0 / 4]);

    int mode_fd = -1;
    volatile uint32_t *mode_reg = map_mmio_page_rw(0xffe71800u, &mode_fd);
    if (!mode_reg) {
        dual_printf("[PHY] 0xffe71800 map failed errno=%d\n", errno);
        munmap(map, 0x1000);
        return -1;
    }
    uint32_t mode_before = mode_reg[0];
    dual_printf("[PHY] 0xffe71800 before=%08x\n", mode_before);
    mode_reg[0] = 0;
    dual_printf("[PHY] 0xffe71800 WinCE mode=4 write=00000000 before=%08x after=%08x\n",
                mode_before, mode_reg[0]);
    unmap_mmio_page(mode_reg, 0xffe71800u, mode_fd);

    int gpio_fd = -1;
    volatile uint32_t *gpio4 = map_mmio_page(0xffc44000u, &gpio_fd);
    uint32_t gpio4_indt = gpio4 ? gpio4[0x0c / 4] : 0;
    if (!gpio4)
        dual_printf("[PHY] GPIO4 INDT read failed errno=%d; using zero straps\n", errno);
    uint32_t hsqctl1_value = (gpio4_indt & 0x00000200u) ? 0x41u : 0;
    uint32_t hsqctl2_value = (gpio4_indt & 0x04000000u) ? 0x0fu : 0x0du;
    dual_printf("[PHY] GPIO4 INDT=%08x HSQ write values=%08x/%08x\n",
                gpio4_indt, hsqctl1_value, hsqctl2_value);
    if (gpio4)
        unmap_mmio_page(gpio4, 0xffc44000u, gpio_fd);

    uint32_t pctrl1_before = regs[QY8_USBPCTRL1 / 4];
    regs[QY8_USBPCTRL1 / 4] = QY8_PHY_ENB;
    dual_printf("[PHY] PCTRL1 step1 before=%08x after=%08x\n",
                pctrl1_before, regs[QY8_USBPCTRL1 / 4]);
    pctrl1_before = regs[QY8_USBPCTRL1 / 4];
    regs[QY8_USBPCTRL1 / 4] = QY8_PHY_ENB | QY8_PLL_ENB;
    dual_printf("[PHY] PCTRL1 step2 before=%08x after=%08x\n",
                pctrl1_before, regs[QY8_USBPCTRL1 / 4]);
    int hsq_fd = -1;
    volatile uint32_t *hsq_map = map_mmio_page_rw(0xffe76000u, &hsq_fd);
    if (!hsq_map) {
        dual_printf("[PHY] HSQ block map failed errno=%d\n", errno);
        munmap(map, 0x1000);
        return -1;
    }
    volatile uint32_t *hsq = hsq_map;
    uint32_t hsqctl1_before = hsq[QY8_HSQCTL1 / 4];
    hsq[QY8_HSQCTL1 / 4] = hsqctl1_value;
    dual_printf("[PHY] HSQCTL1 before=%08x write=%08x readback=%08x\n",
                hsqctl1_before, hsqctl1_value, hsq[QY8_HSQCTL1 / 4]);
    uint32_t hsqctl2_before = hsq[QY8_HSQCTL2 / 4];
    hsq[QY8_HSQCTL2 / 4] = hsqctl2_value;
    dual_printf("[PHY] HSQCTL2 before=%08x write=%08x readback=%08x\n",
                hsqctl2_before, hsqctl2_value, hsq[QY8_HSQCTL2 / 4]);

    unsigned int attempt;
    for (attempt = 0; attempt < 0x7a1200u; attempt++) {
        status = regs[QY8_USBST / 4];
        if ((status & (QY8_ST_ACT | QY8_ST_PLL)) == (QY8_ST_ACT | QY8_ST_PLL))
            break;
    }
    unsigned int poll_count = attempt < 0x7a1200u ? attempt + 1 : attempt;
    dual_printf("[PHY] USBST poll=%u value=%08x (%s)\n", poll_count, status,
                (status & (QY8_ST_ACT | QY8_ST_PLL)) == (QY8_ST_ACT | QY8_ST_PLL)
                    ? "ready" : "TIMEOUT");
    if ((status & (QY8_ST_ACT | QY8_ST_PLL)) != (QY8_ST_ACT | QY8_ST_PLL)) {
        unmap_mmio_page(hsq_map, 0xffe76000u, hsq_fd);
        munmap(map, 0x1000);
        return -2;
    }

    pctrl1_before = regs[QY8_USBPCTRL1 / 4];
    regs[QY8_USBPCTRL1 / 4] = 7;
    dual_printf("[PHY] PCTRL1 final before=%08x after=%08x\n",
                pctrl1_before, regs[QY8_USBPCTRL1 / 4]);
    unmap_mmio_page(hsq_map, 0xffe76000u, hsq_fd);
    volatile uint32_t *ehci = (volatile uint32_t *)map;
    uint32_t ehci_ipbuf_before = ehci[0x94 / 4];
    ehci[0x94 / 4] = 0x00ff0040u;
    dual_printf("[PHY] EHCI IP internal buffer +0x94 before=%08x write=00ff0040 readback=%08x\n",
                ehci_ipbuf_before, ehci[0x94 / 4]);
    uint32_t ehci_ipbuf_enable_before = ehci[0x9c / 4];
    ehci[0x9c / 4] = 1;
    dual_printf("[PHY] EHCI IP internal buffer enable +0x9c before=%08x write=00000001 readback=%08x\n",
                ehci_ipbuf_enable_before, ehci[0x9c / 4]);
    uint32_t usbeh0_before = regs[QY8_USBEH0 / 4];
    regs[QY8_USBEH0 / 4] = 0;
    uint32_t usbeh0 = regs[QY8_USBEH0 / 4];
    dual_printf("[PHY] USBEH0 before=%08x after=%08x\n", usbeh0_before, usbeh0);
    uint32_t usboh0_before = regs[QY8_USBOH0 / 4];
    regs[QY8_USBOH0 / 4] = 0;
    dual_printf("[PHY] USBOH0 before=%08x after=%08x init OK\n",
                usboh0_before, regs[QY8_USBOH0 / 4]);
    munmap(map, 0x1000);
    return 0;
}

static int write_sysfs_value(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        dual_printf("[USB-REBIND] %s=%s open failed errno=%d\n", path, value, errno);
        return -1;
    }
    size_t size = strlen(value);
    ssize_t written = write(fd, value, size);
    int saved_errno = errno;
    close(fd);
    dual_printf("[USB-REBIND] %s=%s result=%ld errno=%d\n", path, value,
                (long)written, written == (ssize_t)size ? 0 : saved_errno);
    return written == (ssize_t)size ? 0 : -1;
}

static void rebind_qy8_usb_hosts(void)
{
    static const struct {
        const char *driver;
        const char *device;
    } hosts[] = {
        { "ehci-platform", "ffe70000.usb" },
        { "ohci-platform", "ffe70400.usb" },
    };
    for (size_t i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++) {
        char path[160];
        snprintf(path, sizeof(path), "/sys/bus/platform/drivers/%s/unbind", hosts[i].driver);
        write_sysfs_value(path, hosts[i].device);
    }
    sleep(1);
    for (size_t i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++) {
        char path[160];
        snprintf(path, sizeof(path), "/sys/bus/platform/drivers/%s/bind", hosts[i].driver);
        write_sysfs_value(path, hosts[i].device);
    }
}

static int read_sys_attr(const char *path, char *buf, size_t size)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    if (!fgets(buf, size, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    buf[strcspn(buf, "\r\n")] = '\0';
    return 0;
}

static int count_usb_devices(void)
{
    DIR *dir = opendir("/sys/bus/usb/devices");
    if (!dir)
        return 0;
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strchr(entry->d_name, ':') || !strchr(entry->d_name, '-'))
            continue;
        char path[512], value[64], product[64];
        snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/idVendor", entry->d_name);
        if (read_sys_attr(path, value, sizeof(value)) < 0)
            continue;
        snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/idProduct", entry->d_name);
        if (read_sys_attr(path, product, sizeof(product)) < 0)
            continue;
        snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/descriptors", entry->d_name);
        FILE *descriptors = fopen(path, "rb");
        if (descriptors) {
            fclose(descriptors);
            count++;
        }
    }
    closedir(dir);
    return count;
}

static int wait_usb_devices(unsigned int seconds)
{
    for (unsigned int elapsed = 0; elapsed <= seconds; elapsed++) {
        if (count_usb_devices() > 0) {
            sleep(1);
            return 1;
        }
        if (elapsed < seconds)
            sleep(1);
    }
    return 0;
}

static int contains_case(const char *line, const char *needle)
{
    size_t n = strlen(needle);
    for (; *line; line++) {
        size_t i;
        for (i = 0; i < n && line[i]; i++) {
            char a = line[i] >= 'A' && line[i] <= 'Z' ? line[i] + ('a' - 'A') : line[i];
            char b = needle[i] >= 'A' && needle[i] <= 'Z' ? needle[i] + ('a' - 'A') : needle[i];
            if (a != b)
                break;
        }
        if (i == n)
            return 1;
    }
    return 0;
}

static void print_usb_descriptors(const char *device, const char *base)
{
    char path[768];
    snprintf(path, sizeof(path), "%s/descriptors", base);
    FILE *f = fopen(path, "rb");
    if (!f) {
        dual_printf("[USB] %s descriptors unavailable\n", device);
        return;
    }
    unsigned char data[4096];
    size_t n = fread(data, 1, sizeof(data), f);
    fclose(f);
    for (size_t off = 0; off < n; off += 16) {
        dual_printf("[USB] %04zx:", off);
        size_t end = off + 16 < n ? off + 16 : n;
        for (size_t i = off; i < end; i++)
            dual_printf(" %02x", data[i]);
        dual_printf("\n");
    }
}

static void print_usb_inventory(int root_hubs)
{
    DIR *dir = opendir("/sys/bus/usb/devices");
    if (!dir) {
        dual_printf("[USB] cannot open /sys/bus/usb/devices\n");
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strchr(entry->d_name, ':'))
            continue;
        if ((root_hubs && strchr(entry->d_name, '-')) ||
            (!root_hubs && !strchr(entry->d_name, '-')))
            continue;
        char base[512], path[768], vendor[32], product_id[32];
        snprintf(base, sizeof(base), "/sys/bus/usb/devices/%s", entry->d_name);
        snprintf(path, sizeof(path), "%s/idVendor", base);
        if (read_sys_attr(path, vendor, sizeof(vendor)) < 0)
            continue;
        snprintf(path, sizeof(path), "%s/idProduct", base);
        if (read_sys_attr(path, product_id, sizeof(product_id)) < 0)
            strcpy(product_id, "????");
        dual_printf("[USB] %s %s:%s", entry->d_name, vendor, product_id);
        const char *attrs[] = {"manufacturer", "product", "speed", "bNumConfigurations"};
        const char *labels[] = {"mfr", "prod", "speed", "configs"};
        for (size_t a = 0; a < 4; a++) {
            char value[128];
            snprintf(path, sizeof(path), "%s/%s", base, attrs[a]);
            if (read_sys_attr(path, value, sizeof(value)) == 0)
                dual_printf(" %s=%s", labels[a], value);
        }
        dual_printf("\n");

        char iface_parent[512];
        if (!strncmp(entry->d_name, "usb", 3) && entry->d_name[3] >= '0' &&
            entry->d_name[3] <= '9')
            snprintf(iface_parent, sizeof(iface_parent), "%s-0", entry->d_name + 3);
        else
            snprintf(iface_parent, sizeof(iface_parent), "%s", entry->d_name);
        DIR *sub = opendir("/sys/bus/usb/devices");
        if (sub) {
            struct dirent *iface;
            while ((iface = readdir(sub))) {
                size_t parent_len = strlen(iface_parent);
                if (strncmp(iface->d_name, iface_parent, parent_len) ||
                    iface->d_name[parent_len] != ':')
                    continue;
                char ibase[512], value[512], driverpath[768], target[512];
                snprintf(ibase, sizeof(ibase), "/sys/bus/usb/devices/%s", iface->d_name);
                const char *fields[] = {"bInterfaceNumber", "bInterfaceClass",
                                        "bInterfaceSubClass", "bInterfaceProtocol"};
                char vals[4][32] = {{0}};
                for (size_t i = 0; i < 4; i++) {
                    snprintf(path, sizeof(path), "%s/%s", ibase, fields[i]);
                    if (read_sys_attr(path, vals[i], sizeof(vals[i])) < 0)
                        strcpy(vals[i], "?");
                }
                snprintf(driverpath, sizeof(driverpath), "%s/driver", ibase);
                ssize_t len = readlink(driverpath, target, sizeof(target) - 1);
                if (len >= 0) {
                    target[len] = '\0';
                    const char *slash = strrchr(target, '/');
                    snprintf(value, sizeof(value), "%s", slash ? slash + 1 : target);
                } else {
                    strcpy(value, "none");
                }
                dual_printf("[USB] %s i%s %s/%s/%s %s\n",
                            iface->d_name, vals[0], vals[1], vals[2], vals[3], value);
            }
            closedir(sub);
        }
        print_usb_descriptors(entry->d_name, base);
    }
    closedir(dir);
}

static void print_usb_kernel_log(void)
{
    char *buf = malloc(262144);
    if (!buf) {
        dual_printf("[USB] kernel log allocation failed\n");
        return;
    }
    int n = klogctl(3, buf, 262143);
    if (n <= 0) {
        report_only_printf("[K] kernel log unavailable\n");
        free(buf);
        return;
    }
    buf[n] = '\0';
    report_only_printf("[K] matching kernel log lines:\n");
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (contains_case(line, "usb") || contains_case(line, "cdc_acm") ||
            contains_case(line, "option") || contains_case(line, "ehci") ||
            contains_case(line, "ohci")) {
            report_only_printf("[K] %s\n", line);
        }
    }
    free(buf);
}

static void report_qy8_usb(void)
{
    int found = wait_usb_devices(10);
    print_usb_inventory(1);
    sleep(1);
    print_usb_inventory(0);
    int downstream = count_usb_devices() > 0;
    if (downstream)
        found = 1;
    sleep(1);
    print_usb_kernel_log();
    dual_printf("[USB] downstream=%s wait=%s\n",
                downstream ? "yes" : "no",
                found ? "enumerated" : "timeout");
}

static void report_qy8_sdhi(void)
{
    const char *device = "/sys/bus/platform/devices/ffe4c000.mmc";
    DIR *dir = opendir("/sys/bus/platform/drivers");
    if (!dir) {
        dual_printf("[USB] SDHI platform driver list unavailable: %d\n", errno);
    } else {
        struct dirent *entry;
        int found = 0;
        while ((entry = readdir(dir))) {
            if (contains_case(entry->d_name, "sdhi")) {
                dual_printf("[USB] SDHI platform driver: %s\n", entry->d_name);
                found = 1;
            }
        }
        if (!found)
            dual_printf("[USB] no SDHI platform driver registered\n");
        closedir(dir);
    }

    char target[512];
    ssize_t n = readlink("/sys/bus/platform/devices/ffe4c000.mmc/driver",
                         target, sizeof(target) - 1);
    if (n < 0) {
        dual_printf("[USB] SDHI0 driver binding: none (errno=%d)\n", errno);
    } else {
        target[n] = '\0';
        const char *name = strrchr(target, '/');
        dual_printf("[USB] SDHI0 driver binding: %s\n", name ? name + 1 : target);
    }

    char path[512];
    snprintf(path, sizeof(path), "%s/waiting_for_supplier", device);
    FILE *waiting = fopen(path, "r");
    if (!waiting) {
        dual_printf("[USB] SDHI0 waiting_for_supplier unavailable: %d\n", errno);
    } else {
        char value[64] = { 0 };
        if (fgets(value, sizeof(value), waiting))
            dual_printf("[USB] SDHI0 waiting_for_supplier: %s", value);
        else
            dual_printf("[USB] SDHI0 waiting_for_supplier: empty\n");
        fclose(waiting);
    }

    dir = opendir(device);
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            if (strncmp(entry->d_name, "supplier:", 9) != 0)
                continue;
            snprintf(path, sizeof(path), "%s/%s", device, entry->d_name);
            n = readlink(path, target, sizeof(target) - 1);
            if (n < 0) {
                dual_printf("[USB] SDHI0 %s: unavailable (%d)\n", entry->d_name, errno);
                continue;
            }
            target[n] = '\0';
            dual_printf("[USB] SDHI0 %s -> %s\n", entry->d_name, target);
        }
        closedir(dir);
    }

    FILE *deferred = fopen("/sys/kernel/debug/devices_deferred", "r");
    if (!deferred) {
        report_only_printf("[K] deferred-probe diagnostics unavailable: %d\n", errno);
    } else {
        char line[512];
        int found = 0;
        while (fgets(line, sizeof(line), deferred)) {
            report_only_printf("[K] devices_deferred: %s", line);
            if (strstr(line, "ffe4c000.mmc"))
                found = 1;
        }
        fclose(deferred);
        if (!found)
            report_only_printf("[K] SDHI0 absent from devices_deferred\n");
    }

    FILE *dmesg = popen("dmesg | grep -i defer", "r");
    if (!dmesg) {
        report_only_printf("[K] dmesg deferred-filter failed: %d\n", errno);
        return;
    }
    char line[512];
    int found_log = 0;
    while (fgets(line, sizeof(line), dmesg)) {
        report_only_printf("[K] dmesg: %s", line);
        found_log = 1;
    }
    int status = pclose(dmesg);
    if (!found_log)
        report_only_printf("[K] dmesg has no defer matches (status=%d)\n", status);
}

static void copy_report_to_serial(void)
{
    if (report_fd < 0 || serial_fd < 0)
        return;
    fsync(report_fd);
    if (lseek(report_fd, 0, SEEK_SET) < 0)
        return;
    char buf[512];
    ssize_t n;
    while ((n = read(report_fd, buf, sizeof(buf))) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t written = write(serial_fd, buf + off, (size_t)(n - off));
            if (written < 0) {
                if (errno == EINTR)
                    continue;
                return;
            }
            off += written;
        }
    }
}

static int fat_volume_is_hulinux(const char *device)
{
    unsigned char boot[512];
    int fd = open(device, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = pread(fd, boot, sizeof(boot), 0);
    close(fd);
    if (n != (ssize_t)sizeof(boot) || boot[510] != 0x55 || boot[511] != 0xaa)
        return 0;
    if (boot[11] != 0x00 || boot[12] != 0x02)
        return 0;
    return !memcmp(boot + 71, "HULINUX     ", 11);
}

static int find_hulinux_partition(char *device, size_t device_size)
{
    DIR *dir = opendir("/dev");
    if (!dir)
        return -1;
    struct dirent *entry;
    int found = 0;
    while ((entry = readdir(dir))) {
        if (strncmp(entry->d_name, "mmcblk", 6) || !strstr(entry->d_name, "p"))
            continue;
        char candidate[512];
        snprintf(candidate, sizeof(candidate), "/dev/%s", entry->d_name);
        if (fat_volume_is_hulinux(candidate)) {
            snprintf(device, device_size, "%s", candidate);
            found = 1;
            break;
        }
    }
    closedir(dir);
    return found;
}

static int copy_usb_report_to_hulinux(void)
{
    char device[512] = {0};
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    uint64_t deadline = timespec_ns(&start) + 15000000000ull;
    dual_printf("[USB] waiting for HULINUX partition (timeout=15s, CLOCK_MONOTONIC)\n");
    while (1) {
        int scan = find_hulinux_partition(device, sizeof(device));
        if (scan < 0) {
            dual_printf("[USB] HULINUX scan cannot open /dev: %d\n", errno);
            return -1;
        }
        if (scan > 0)
            break;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (timespec_ns(&now) >= deadline) {
            dual_printf("[USB] HULINUX FAT volume not found (CLOCK_MONOTONIC timeout)\n");
            return -1;
        }
        struct timespec delay = { .tv_sec = 0, .tv_nsec = 100000000 };
        int sleep_result;
        do {
            sleep_result = nanosleep(&delay, &delay);
        } while (sleep_result < 0 && errno == EINTR);
        if (sleep_result < 0) {
            dual_printf("[USB] HULINUX poll wait failed: %d\n", errno);
            return -1;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    dual_printf("[USB] HULINUX found: %s after %llu ms\n", device,
                (unsigned long long)((timespec_ns(&now) - timespec_ns(&start)) / 1000000ull));

    if (mkdir("/mnt", 0755) < 0 && errno != EEXIST) {
        dual_printf("[USB] HULINUX mkdir /mnt failed: %d\n", errno);
        return -1;
    }
    if (mkdir("/mnt/hulinux", 0755) < 0 && errno != EEXIST) {
        dual_printf("[USB] HULINUX mkdir failed: %d\n", errno);
        return -1;
    }
    if (mount(device, "/mnt/hulinux", "vfat", 0, "utf8") < 0) {
        dual_printf("[USB] HULINUX mount %s failed: %d\n", device, errno);
        return -1;
    }

    char target[256] = {0};
    unsigned int run;
    for (run = 1; run < 1000000; run++) {
        snprintf(target, sizeof(target), "/mnt/hulinux/usb-report-%06u.txt", run);
        if (access(target, F_OK) < 0 && errno == ENOENT)
            break;
    }
    int result = -1;
    int in = open("/tmp/usb-report.txt", O_RDONLY | O_CLOEXEC);
    int out = run < 1000000 ? open(target, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644) : -1;
    if (in < 0 || out < 0) {
        dual_printf("[USB] HULINUX report copy open failed: %d\n", errno);
    } else {
        char buf[4096];
        ssize_t n;
        result = 0;
        while ((n = read(in, buf, sizeof(buf))) > 0) {
            ssize_t off = 0;
            while (off < n) {
                ssize_t written = write(out, buf + off, (size_t)(n - off));
                if (written < 0 && errno == EINTR)
                    continue;
                if (written <= 0) {
                    result = -1;
                    break;
                }
                off += written;
            }
            if (result < 0)
                break;
        }
        if (n < 0 || fsync(out) < 0)
            result = -1;
    }
    if (in >= 0)
        close(in);
    if (out >= 0)
        close(out);
    sync();
    if (umount("/mnt/hulinux") < 0) {
        dual_printf("[USB] HULINUX umount failed: %d\n", errno);
        return -1;
    }
    if (result == 0)
        dual_printf("[USB] report saved: usb-report-%06u.txt (run %u)\n", run, run);
    else
        dual_printf("[USB] report copy failed\n");
    return result;
}

#endif

int main(int argc, char *argv[])
{
    /* Mount basic pseudo-filesystems */
    mkdir("/dev", 0755);
    mkdir("/proc", 0755);
    mkdir("/sys", 0755);
    mkdir("/tmp", 0777);

    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
#if defined(__arm__)
    mkdir("/sys/kernel/debug", 0755);
    mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);
#endif

    /* Start with the framebuffer console; QY7 switches all stdio to SCIF6. */
    int cons = open("/dev/console", O_RDWR);
    if (cons >= 0) {
        dup2(cons, 0);
        dup2(cons, 1);
        dup2(cons, 2);
        if (cons > 2) {
            close(cons);
        }
    }

#if defined(__sh__)
    init_mark("init: running\n");

    /* Put shell input and output entirely on SCIF6 (ttySC0). */
    int scif_fd = open("/dev/ttySC0", O_RDWR | O_NOCTTY);
    if (scif_fd >= 0) {
        dup2(scif_fd, STDIN_FILENO);
        dup2(scif_fd, STDOUT_FILENO);
        dup2(scif_fd, STDERR_FILENO);
        if (scif_fd > STDERR_FILENO) {
            close(scif_fd);
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = init_signal_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    init_mark("init: ttySC0 opened\n");

    /* Clear fbcon screen: clear previous bootloader frame and bands */
    screen_fd = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
    if (screen_fd >= 0) {
        dprintf(screen_fd, "\033[2J\033[H");
    }

    dual_printf("\n");
    dual_printf("=================================================================\n");
    dual_printf("   Clarion QY7 / Nissan Leaf\n");
    dual_printf("   Linux kernel v6.6 LTS (Bare Metal)\n");
    dual_printf("   CPU: SH-4A\n");
    dual_printf("   Display: 800x480 RGB565 via SimpleFB @ 0x0E700000\n");
    dual_printf("   Console: ttySC0 (SCIF6 shell input/output, 38400 8N1)\n");
    dual_printf("=================================================================\n\n");

    /* Print processor info from kernel log */
    print_cpu_id();

    /* Print DIPSW (from IPL / BOOTENHN @ 0xA00028CC, PA 0x19400002) */
    uint16_t dsw_raw = 0;
    uint8_t dsw_val = 0;
    if (read_qy7_dipsw(&dsw_raw, &dsw_val) == 0) {
        dual_printf("[INIT] DIPSW=%u (PA 0x19400002 = 0x%04X, DSW from IPL)\n",
                    dsw_val, dsw_raw);
    } else {
        dual_printf("[INIT] DIPSW: /dev/mem read failed (PA 0x19400000)\n");
    }

    FILE *f = fopen("/proc/version", "r");
    if (f) {
        char buf[256];
        if (fgets(buf, sizeof(buf), f)) {
            dual_printf("[INIT] Kernel version: %s", buf);
        }
        fclose(f);
    }

    f = fopen("/proc/meminfo", "r");
    if (f) {
        char buf[128];
        int count = 0;
        while (fgets(buf, sizeof(buf), f) && count++ < 3) {
            dual_printf("[INIT] %s", buf);
        }
        fclose(f);
    }

    dual_printf("\n[INIT] Starting interactive shell loop...\n");
    fflush(stdout);
    init_mark("init: banner written to ttySC0\n");

#elif defined(__arm__)
    struct sigaction shutdown_sa;
    memset(&shutdown_sa, 0, sizeof(shutdown_sa));
    shutdown_sa.sa_handler = init_signal_handler;
    sigemptyset(&shutdown_sa.sa_mask);
    sigaction(SIGUSR1, &shutdown_sa, NULL);

    screen_fd = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
    serial_fd = open("/dev/ttySC0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
    report_fd = open("/tmp/usb-report.txt",
                     O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

    /* The kernel has already probed EHCI/OHCI before /init starts. */
    report_qy8_usb_phy_blocks("earliest");
    report_qy8_registers("before-phy");
    report_qy8_usb_phy_blocks("before-init");
    report_tmu_clock_probe();
    int phy_result = init_qy8_usb_phy();
    dual_printf("[PHY] init result=%d\n", phy_result);
    report_qy8_registers("after-phy");
    report_qy8_usb_phy_blocks("after-init");
    rebind_qy8_usb_hosts();
    report_qy8_usb_phy_blocks("after-rebind");
    report_qy8_usb();
    report_qy8_sdhi();
    copy_report_to_serial();
    copy_usb_report_to_hulinux();
    if (report_fd >= 0) {
        close(report_fd);
        report_fd = -1;
    }
    dprintf(screen_fd, "full log: /tmp/usb-report.txt\n");
#endif

    /* Setup environment for BusyBox shell */
    setenv("HOME", "/", 1);
    setenv("PATH", "/sbin:/bin", 1);
    setenv("TERM", "linux", 1);
    setenv("PS1", "/ # ", 1);

    /* Infinite shell respawn loop on the selected console. */
    while (1) {
#if defined(__sh__)
        handle_power_action();
#elif defined(__arm__)
        handle_power_action();
#endif
        if (access("/bin/sh", X_OK) == 0) {
            pid_t pid = fork();
            if (pid == 0) {
#if defined(__sh__)
                setsid();
                int ctty = open("/dev/ttySC0", O_RDWR);
                if (ctty >= 0) {
                    ioctl(ctty, TIOCSCTTY, 0);
                    dup2(ctty, STDIN_FILENO);
                    dup2(ctty, STDOUT_FILENO);
                    dup2(ctty, STDERR_FILENO);
                    if (ctty > STDERR_FILENO) {
                        close(ctty);
                    }
                }
#elif defined(__arm__)
                if (setsid() >= 0) {
                    int ctty = open("/dev/tty0", O_RDWR);
                    if (ctty >= 0) {
                        if (ioctl(ctty, TIOCSCTTY, 0) == 0) {
                            dup2(ctty, STDIN_FILENO);
                            dup2(ctty, STDOUT_FILENO);
                            dup2(ctty, STDERR_FILENO);
                        }
                        if (ctty > STDERR_FILENO)
                            close(ctty);
                    }
                }
#endif
                char *shell_args[] = { "/bin/sh", NULL };
                execv("/bin/sh", shell_args);
                exit(127);
            } else if (pid > 0) {
                int status = 0;
                pid_t waited;

                do {
                    waited = waitpid(pid, &status, 0);
                    if (waited < 0 && errno == EINTR) {
#if defined(__sh__)
                        handle_power_action();
#elif defined(__arm__)
                        handle_power_action();
#endif
                    }
                } while (waited < 0 && errno == EINTR);

#if defined(__sh__)
                dual_printf("\n[INIT] Shell exited (status %d). Restarting in 1 second...\n", status);
#else
                printf("\n[INIT] Shell exited (status %d). Restarting in 1 second...\n", status);
#endif
                sleep(1);
                continue;
            }
        }

        /* Fallback if BusyBox is missing or fork failed */
#if defined(__sh__)
        dual_printf("[INIT] Fallback basic shell:\n");
#else
        printf("[INIT] Fallback basic shell:\n");
#endif
        char line[128];
        while (1) {
            printf("/ # ");
            fflush(stdout);
            if (!fgets(line, sizeof(line), stdin)) {
                sleep(1);
                continue;
            }
            if (strncmp(line, "exit", 4) == 0) {
                printf("[INIT] Shell exit requested, restarting loop...\n");
                break;
            }
            if (strncmp(line, "help", 4) == 0) {
                printf("Commands: help, uname, mem, exit\n");
            } else if (strncmp(line, "uname", 5) == 0) {
#if defined(__sh__)
                dual_printf("Linux clarion-qy7 6.6-sh4a\n");
#else
                printf("Linux qy8652nb 6.6-armv7\n");
#endif
            } else {
                printf("Executed: %s", line);
            }
        }
        sleep(1);
    }

    return 0;
}
