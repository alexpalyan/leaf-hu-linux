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
#include <sys/reboot.h>
#include <signal.h>
#include <errno.h>
#include <stdint.h>
#include <stdarg.h>
#if defined(__arm__)
#include <dirent.h>
#include <time.h>
#endif
#if defined(__sh__)
#include <sys/klog.h>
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
static int hulinux_mounted;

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
    if (hulinux_mounted) {
        if (umount("/mnt/hulinux") == 0)
            hulinux_mounted = 0;
        else
            dual_printf("[shutdown] HULINUX umount failed: %d\n", errno);
    }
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

    dual_printf("[shutdown] First turn off the vehicle.\n"
                "[shutdown] Remove the card only after the head unit is off.\n");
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
     * QY8652NB Software Update: WTCNT=1,250,000 with key 0x5A,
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

static int screen_fd = -1;
static int serial_fd = -1;

static void dual_printf(const char *fmt, ...)
{
    va_list args, screen_args, serial_args;
    va_start(args, fmt);
    va_copy(screen_args, args);
    va_copy(serial_args, args);
    if (screen_fd >= 0)
        vdprintf(screen_fd, fmt, screen_args);
    if (serial_fd >= 0)
        vdprintf(serial_fd, fmt, serial_args);
    if (screen_fd < 0 && serial_fd < 0)
        vprintf(fmt, args);
    va_end(serial_args);
    va_end(screen_args);
    va_end(args);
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

static uint64_t timespec_ns(const struct timespec *ts)
{
    return (uint64_t)ts->tv_sec * 1000000000ull + (uint64_t)ts->tv_nsec;
}

static void print_usb_inventory(void)
{
    DIR *dir = opendir("/sys/bus/usb/devices");
    if (!dir) {
        dual_printf("[USB] device list unavailable: %d\n", errno);
        return;
    }

    struct dirent *entry;
    int count = 0;
    while (count < 6 && (entry = readdir(dir))) {
        if (strchr(entry->d_name, ':'))
            continue;
        if (strncmp(entry->d_name, "usb", 3) && !strchr(entry->d_name, '-'))
            continue;

        char base[512], path[768], vendor[32], product_id[32];
        snprintf(base, sizeof(base), "/sys/bus/usb/devices/%s", entry->d_name);
        snprintf(path, sizeof(path), "%s/idVendor", base);
        if (read_sys_attr(path, vendor, sizeof(vendor)) < 0)
            continue;
        snprintf(path, sizeof(path), "%s/idProduct", base);
        if (read_sys_attr(path, product_id, sizeof(product_id)) < 0)
            strcpy(product_id, "????");

        dual_printf("%s%s:%s", count++ ? " " : "[USB] ", vendor, product_id);
    }
    closedir(dir);
    if (count)
        dual_printf("\n");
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

static int mount_hulinux(void)
{
    char device[512] = {0};
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    uint64_t deadline = timespec_ns(&start) + 15000000000ull;
    while (1) {
        int scan = find_hulinux_partition(device, sizeof(device));
        if (scan < 0) {
            dual_printf("HULINUX scan cannot open /dev: %d\n", errno);
            return -1;
        }
        if (scan > 0)
            break;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (timespec_ns(&now) >= deadline) {
            dual_printf("HULINUX not found\n");
            return -1;
        }
        struct timespec delay = { .tv_sec = 0, .tv_nsec = 100000000 };
        int sleep_result;
        do {
            sleep_result = nanosleep(&delay, &delay);
        } while (sleep_result < 0 && errno == EINTR);
        if (sleep_result < 0) {
            dual_printf("HULINUX poll wait failed: %d\n", errno);
            return -1;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    dual_printf("HULINUX found: %s after %llu ms\n", device,
                (unsigned long long)((timespec_ns(&now) - timespec_ns(&start)) / 1000000ull));

    if (mkdir("/mnt", 0755) < 0 && errno != EEXIST) {
        dual_printf("HULINUX mkdir /mnt failed: %d\n", errno);
        return -1;
    }
    if (mkdir("/mnt/hulinux", 0755) < 0 && errno != EEXIST) {
        dual_printf("HULINUX mkdir failed: %d\n", errno);
        return -1;
    }
    if (mount(device, "/mnt/hulinux", "vfat", 0, "utf8") < 0) {
        dual_printf("HULINUX mount %s failed: %d\n", device, errno);
        return -1;
    }

    hulinux_mounted = 1;
    dual_printf("HULINUX mounted\n");
    return 0;
}

/* The shell and USB inventory must not wait for the sub-CPU. */
static void start_can1_probe(void)
{
    pid_t child = fork();

    if (child < 0) {
        dual_printf("[INIT] can1 fork failed: %d\n", errno);
        return;
    }
    if (child == 0) {
        const struct timespec target = { .tv_sec = 5 };
        int ret;

        do {
            ret = clock_nanosleep(CLOCK_BOOTTIME, TIMER_ABSTIME, &target, NULL);
        } while (ret == EINTR);
        if (ret) {
            dprintf(STDERR_FILENO, "[INIT] can1 boot delay failed: %d\n", ret);
            _exit(1);
        }
        execl("/bin/sh", "sh", "/sbin/can1-boot", (char *)NULL);
        dprintf(STDERR_FILENO, "[INIT] cannot start can1 probe: %d\n", errno);
        _exit(127);
    }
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
    if (mount_hulinux() == 0)
        start_can1_probe();
    print_usb_inventory();
#endif

    /* Setup environment for BusyBox shell */
    setenv("HOME", "/", 1);
    setenv("PATH", "/sbin:/bin", 1);
#if defined(__arm__)
    if (hulinux_mounted)
        setenv("PATH", "/sbin:/bin:/mnt/hulinux/bin", 1);
#endif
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
#if defined(__arm__)
                    /* Reap the boot probe while the interactive shell runs. */
                    waited = waitpid(-1, &status, 0);
#else
                    waited = waitpid(pid, &status, 0);
#endif
                    if (waited < 0 && errno == EINTR) {
#if defined(__sh__)
                        handle_power_action();
#elif defined(__arm__)
                        handle_power_action();
#endif
                    }
                } while ((waited > 0 && waited != pid) ||
                         (waited < 0 && errno == EINTR));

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
