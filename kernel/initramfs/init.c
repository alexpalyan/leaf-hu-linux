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

#define QY8_USBPHY_BASE 0xFFE70800u
#define QY8_USBPHY_MAP_BASE 0xFFE70000u
#define QY8_USBPCTRL0   0x00u
#define QY8_USBPCTRL1   0x04u
#define QY8_USBST       0x08u
#define QY8_USBEH0      0x0Cu
#define QY8_USBOH0      0x1Cu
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

    uint32_t pctrl0 = regs[QY8_USBPCTRL0 / 4];
    uint32_t pctrl1 = regs[QY8_USBPCTRL1 / 4];
    uint32_t status = regs[QY8_USBST / 4];
    dual_printf("[PHY] PCTRL0=%08x PCTRL1=%08x USBST=%08x\n",
                pctrl0, pctrl1, status);
    if (status == (QY8_ST_ACT | QY8_ST_PLL)) {
        dual_printf("[PHY] already ready; no writes (OK)\n");
        munmap(map, 0x1000);
        return 0;
    }

    regs[QY8_USBPCTRL1 / 4] = QY8_PHY_ENB;
    pctrl1 = regs[QY8_USBPCTRL1 / 4];
    uint32_t pctrl1_step1 = pctrl1;
    regs[QY8_USBPCTRL1 / 4] = QY8_PHY_ENB | QY8_PLL_ENB;
    pctrl1 = regs[QY8_USBPCTRL1 / 4];
    dual_printf("[PHY] PCTRL1 step1=%08x step2=%08x\n", pctrl1_step1, pctrl1);
    /* rcar_phy_platform_data.ferrite_bead defaults false: HSQCTL1=0, HSQCTL2=7. */
    regs[QY8_HSQCTL1 / 4] = 0;
    uint32_t hsqctl1 = regs[QY8_HSQCTL1 / 4];
    regs[QY8_HSQCTL2 / 4] = 7;
    dual_printf("[PHY] HSQCTL1=%08x HSQCTL2=%08x ferrite=0\n",
                hsqctl1, regs[QY8_HSQCTL2 / 4]);

    int attempt;
    for (attempt = 0; attempt < 1024; attempt++) {
        usleep(10);
        status = regs[QY8_USBST / 4];
        if (status == (QY8_ST_ACT | QY8_ST_PLL))
            break;
    }
    dual_printf("[PHY] USBST poll=%d value=%08x (%s)\n",
                attempt < 1024 ? attempt + 1 : 1024, status,
                status == (QY8_ST_ACT | QY8_ST_PLL) ? "ready" : "TIMEOUT");
    if (status != (QY8_ST_ACT | QY8_ST_PLL)) {
        munmap(map, 0x1000);
        return -2;
    }

    regs[QY8_USBPCTRL1 / 4] = QY8_PHY_ENB | QY8_PLL_ENB | QY8_PHY_RST;
    pctrl1 = regs[QY8_USBPCTRL1 / 4];
    uint32_t pctrl1_step3 = pctrl1;
    /* v4.4 driver uses zeroed rcar_phy_platform_data for unspecified board pins. */
    regs[QY8_USBPCTRL0 / 4] = 0;
    uint32_t pctrl0_after = regs[QY8_USBPCTRL0 / 4];
    dual_printf("[PHY] PCTRL1 step3=%08x PCTRL0 pdata-default=%08x\n",
                pctrl1_step3, pctrl0_after);
    regs[QY8_USBEH0 / 4] = 0;
    uint32_t usbeh0 = regs[QY8_USBEH0 / 4];
    regs[QY8_USBOH0 / 4] = 0;
    dual_printf("[PHY] USBEH0=%08x USBOH0=%08x init OK\n",
                usbeh0, regs[QY8_USBOH0 / 4]);
    munmap(map, 0x1000);
    return 0;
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
        return;
    }
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), deferred)) {
        if (strstr(line, "ffe4c000.mmc")) {
            report_only_printf("[K] deferred SDHI0: %s", line);
            found = 1;
        }
    }
    fclose(deferred);
    if (!found)
        report_only_printf("[K] SDHI0 absent from devices_deferred\n");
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

static int copy_usb_report_to_hulinux(void)
{
    DIR *dir = opendir("/dev");
    if (!dir) {
        dual_printf("[USB] HULINUX scan cannot open /dev: %d\n", errno);
        return -1;
    }

    char device[512] = {0};
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strncmp(entry->d_name, "mmcblk", 6) || !strstr(entry->d_name, "p"))
            continue;
        char candidate[512];
        snprintf(candidate, sizeof(candidate), "/dev/%s", entry->d_name);
        if (fat_volume_is_hulinux(candidate)) {
            snprintf(device, sizeof(device), "%s", candidate);
            break;
        }
    }
    closedir(dir);
    if (!device[0]) {
        dual_printf("[USB] HULINUX FAT volume not found\n");
        return -1;
    }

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
    screen_fd = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
    serial_fd = open("/dev/ttySC0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
    report_fd = open("/tmp/usb-report.txt",
                     O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

    init_qy8_usb_phy();
    report_qy8_usb();
    report_qy8_sdhi();
    copy_report_to_serial();
    if (report_fd >= 0) {
        close(report_fd);
        report_fd = -1;
    }
    copy_usb_report_to_hulinux();
    dprintf(screen_fd, "full log: /tmp/usb-report.txt\n");
#endif

    /* Setup environment for BusyBox shell */
    setenv("HOME", "/", 1);
    setenv("TERM", "linux", 1);
    setenv("PS1", "/ # ", 1);

    /* Infinite shell respawn loop on the selected console. */
    while (1) {
#if defined(__sh__)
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
