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

#define BCTL_BASE   0x18800000
#define BCTL_DIPSW  0x02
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
        return -1;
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

static int kernel_has_usb_enumeration(void)
{
    char buf[65536];
    int n = klogctl(3, buf, sizeof(buf) - 1);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    return strstr(buf, "new high-speed USB device") ||
           strstr(buf, "new full-speed USB device") ||
           strstr(buf, "new low-speed USB device");
}

static int wait_usb_devices(unsigned int seconds)
{
    for (unsigned int elapsed = 0; elapsed <= seconds; elapsed++) {
        if (count_usb_devices() > 0 && kernel_has_usb_enumeration()) {
            sleep(1);
            return 1;
        }
        if (elapsed < seconds)
            sleep(1);
    }
    return 0;
}

static int rebind_platform_driver(const char *driver)
{
    char dirpath[256], path[512], name[256];
    snprintf(dirpath, sizeof(dirpath), "/sys/bus/platform/drivers/%s", driver);
    DIR *dir = opendir(dirpath);
    if (!dir)
        return -1;
    struct dirent *entry;
    int rebound = 0;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.' || !strcmp(entry->d_name, "bind") ||
            !strcmp(entry->d_name, "unbind"))
            continue;
        snprintf(path, sizeof(path), "%s/unbind", dirpath);
        int fd = open(path, O_WRONLY);
        if (fd < 0)
            continue;
        snprintf(name, sizeof(name), "%s", entry->d_name);
        if (write(fd, name, strlen(name)) == (ssize_t)strlen(name)) {
            close(fd);
            snprintf(path, sizeof(path), "%s/bind", dirpath);
            fd = open(path, O_WRONLY);
            if (fd >= 0) {
                if (write(fd, name, strlen(name)) == (ssize_t)strlen(name))
                    rebound++;
                close(fd);
            }
        } else {
            close(fd);
        }
    }
    closedir(dir);
    return rebound;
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
            char iface_pending[512] = {0};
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
                char iface_line[512];
                snprintf(iface_line, sizeof(iface_line), "%s i%s %s/%s/%s %s",
                         iface->d_name, vals[0], vals[1], vals[2], vals[3], value);
                size_t have = strlen(iface_pending), next = strlen(iface_line);
                if (!have) {
                    snprintf(iface_pending, sizeof(iface_pending), "%s", iface_line);
                } else if (have + 3 + next <= 96) {
                    dual_printf("[USB] %s | %s\n", iface_pending, iface_line);
                    iface_pending[0] = '\0';
                } else {
                    dual_printf("[USB] %s\n", iface_pending);
                    snprintf(iface_pending, sizeof(iface_pending), "%s", iface_line);
                }
            }
            if (iface_pending[0])
                dual_printf("[USB] %s\n", iface_pending);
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
        dual_printf("[USB] kernel log unavailable\n");
        free(buf);
        return;
    }
    buf[n] = '\0';
    dual_printf("[USB] matching kernel log lines:\n");
    char pending[512] = {0};
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (contains_case(line, "usb") || contains_case(line, "cdc_acm") ||
            contains_case(line, "option") || contains_case(line, "ehci") ||
            contains_case(line, "ohci")) {
            char *message = line;
            char *close = strchr(message, ']');
            if (close) {
                message = close + 1;
                while (*message == ' ')
                    message++;
            }
            const char *prefixes[] = {
                "usbcore: registered new interface driver ",
                "usbcore: registered new device driver ",
                "usbserial: USB Serial support registered for ",
                "ehci-platform ffe70000.usb: ",
                "ohci-platform ffe70400.usb: ",
                "cdc_acm: USB Abstract Control Model driver for USB modems and ISDN adapters",
                "EHCI EHCI Host Controller",
                "EHCI new USB bus registered, assigned bus number 1",
                "EHCI irq 19, io mem 0xffe70000",
                "OHCI Generic Platform OHCI controller",
                "OHCI new USB bus registered, assigned bus number 2",
                "OHCI irq 19, io mem 0xffe70400",
                "EHCI USB 2.0 started, EHCI 1.00",
                "hub 1-0:1.0: ", "hub 2-0:1.0: ",
                "usb usb1: ", "usb usb2: ", "usb 1-1: "
            };
            const char *shorts[] = {
                "usbcore if ", "usbcore dev ", "usbserial ",
                "EHCI ", "OHCI ", "cdc_acm registered",
                "EHCI controller", "EHCI bus1 registered", "EHCI irq19 mem=ffe70000",
                "OHCI Generic Platform", "OHCI bus2 registered", "OHCI irq19 mem=ffe70400",
                "EHCI 2.0 started", "hub1 ", "hub2 ",
                "usb1 ", "usb2 ", "usb1-1 "
            };
            char compact[512];
            for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
                size_t prefix_len = strlen(prefixes[i]);
                if (!strncmp(message, prefixes[i], prefix_len)) {
                    snprintf(compact, sizeof(compact), "%s%s", shorts[i],
                             message + prefix_len);
                    message = compact;
                    break;
                }
            }
            size_t have = strlen(pending), next = strlen(message);
            if (!have) {
                snprintf(pending, sizeof(pending), "%s", message);
            } else if (have + 3 + next <= 96) {
                dual_printf("[K] %s | %s\n", pending, message);
                pending[0] = '\0';
            } else {
                dual_printf("[K] %s\n", pending);
                snprintf(pending, sizeof(pending), "%s", message);
            }
        }
    }
    if (pending[0])
        dual_printf("[K] %s\n", pending);
    free(buf);
}

static void report_qy8_usb(void)
{
    int found = wait_usb_devices(10);
    int ehci = -1, ohci = -1;
    if (!found) {
        ehci = rebind_platform_driver("ehci-platform");
        ohci = rebind_platform_driver("ohci-platform");
        found = wait_usb_devices(10);
    }
    for (unsigned int settle = 0; settle < 5 && count_usb_devices() == 0; settle++)
        sleep(1);
    print_usb_inventory(1);
    sleep(1);
    print_usb_inventory(0);
    sleep(1);
    print_usb_kernel_log();
    dual_printf("[USB] downstream=%s ehci-rebind=%d ohci-rebind=%d\n",
                count_usb_devices() > 0 ? "yes" : "no", ehci, ohci);
}

/* Read DIPSW via /dev/mem, 16-bit access only; -1 on failure */
static int read_bctl_dipsw(uint16_t *raw)
{
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) {
        return -1;
    }
    void *p = mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, fd, BCTL_BASE);
    close(fd);
    if (p == MAP_FAILED) {
        return -1;
    }
    *raw = *(volatile uint16_t *)((uint8_t *)p + BCTL_DIPSW);
    munmap(p, 0x1000);
    return 0;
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
    screen_fd = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
    serial_fd = open("/dev/ttySC0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
    if (screen_fd >= 0)
        dprintf(screen_fd, "\033[2J\033[H");

    dual_printf("QY8652NB Linux 6.6 R8A7778 | tty0 + SCIF3\n");

    uint16_t bctl = 0;
    if (read_bctl_dipsw(&bctl) == 0) {
        dual_printf("[INIT] DIPSW=%u (0x%08x=%04x)\n", bctl & 7, BCTL_BASE + BCTL_DIPSW, bctl);
    } else {
        dual_printf("[INIT] DIPSW read failed\n");
    }

    init_qy8_usb_phy();
    fflush(stdout);

    /* Let the USB hub worker run after the shell is available, then report. */
    pid_t usb_report_pid = fork();
    if (usb_report_pid == 0) {
        sleep(1);
        report_qy8_usb();
        _exit(0);
    }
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
