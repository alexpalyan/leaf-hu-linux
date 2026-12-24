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

static int read_text_file(const char *path, char *buf, size_t size)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return -1;
    }
    if (!fgets(buf, size, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    buf[strcspn(buf, "\r\n")] = '\0';
    return 0;
}

static int count_named_devices(const char *prefix)
{
    int count = 0;
    for (int i = 0; i < 32; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/%s%d", prefix, i);
        if (access(path, F_OK) == 0) {
            count++;
        }
    }
    return count;
}

/* Inventory enumerated USB interfaces only; never open or write to the modem. */
static void report_usb_devices(void)
{
    int acm_ports = 0, usb_serial_ports = 0, cdc_wdm = 0;

    for (int attempt = 0; attempt < 10; attempt++) {
        acm_ports = count_named_devices("ttyACM");
        usb_serial_ports = count_named_devices("ttyUSB");
        cdc_wdm = count_named_devices("cdc-wdm");
        if (acm_ports || usb_serial_ports || cdc_wdm) {
            break;
        }
        sleep(1);
    }

    DIR *dir = opendir("/sys/bus/usb/devices");
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            char path[320], vendor[32], product[32], cls[32];
            if (entry->d_name[0] == '.' || !strchr(entry->d_name, '-')) {
                continue;
            }
            char device[256];
            snprintf(device, sizeof(device), "%s", entry->d_name);
            char *interface = strchr(device, ':');
            if (interface) {
                *interface = '\0';
            }
            snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/idVendor", device);
            if (read_text_file(path, vendor, sizeof(vendor)) < 0) {
                continue;
            }
            snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/idProduct", device);
            if (read_text_file(path, product, sizeof(product)) < 0) {
                continue;
            }
            if (interface) {
                snprintf(path, sizeof(path),
                         "/sys/bus/usb/devices/%s/bInterfaceClass", entry->d_name);
                if (read_text_file(path, cls, sizeof(cls)) == 0) {
                    printf("[USB] interface=%s class=%s VID:PID=%s:%s\n",
                           entry->d_name, cls, vendor, product);
                }
            } else {
                snprintf(path, sizeof(path),
                         "/sys/bus/usb/devices/%s/bDeviceClass", device);
                if (read_text_file(path, cls, sizeof(cls)) < 0) {
                    strcpy(cls, "unknown");
                }
                printf("[USB] device=%s class=%s VID:PID=%s:%s\n",
                       entry->d_name, cls, vendor, product);
            }
        }
        closedir(dir);
    }

    printf("[USB] enumeration %s; ttyACM ports=%d\n",
           (acm_ports || usb_serial_ports || cdc_wdm) ? "complete" :
           "no modem nodes seen (10 s timeout)", acm_ports);
    printf("[USB] ttyUSB ports=%d cdc-wdm nodes=%d\n",
           usb_serial_ports, cdc_wdm);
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
    /* Clear fbcon screen */
    printf("\033[2J\033[H");

    printf("\n");
    printf("=================================================================\n");
    printf("   Clarion QY8652NB / Nissan Leaf ZE1\n");
    printf("   Linux kernel v6.6 LTS (Bare Metal)\n");
    printf("   CPU: Renesas R-Car M1A (R8A7778), ARM Cortex-A9\n");
    printf("   Display: 800x480 RGB565 via SimpleFB @ 0x10119400\n");
    printf("   Console: tty0 (screen) + ttySC0 (SCIF3, kernel log)\n");
    printf("=================================================================\n\n");

    uint16_t bctl = 0;
    if (read_bctl_dipsw(&bctl) == 0) {
        printf("[INIT] DIPSW=%u (PA 0x%08x = 0x%04x)\n", bctl & 7, BCTL_BASE + BCTL_DIPSW, bctl);
    } else {
        printf("[INIT] DIPSW: /dev/mem read failed\n");
    }

    FILE *f = fopen("/proc/version", "r");
    if (f) {
        char buf[256];
        if (fgets(buf, sizeof(buf), f)) {
            printf("[INIT] Kernel version: %s", buf);
        }
        fclose(f);
    }

    f = fopen("/proc/meminfo", "r");
    if (f) {
        char buf[128];
        int count = 0;
        while (fgets(buf, sizeof(buf), f) && count++ < 3) {
            printf("[INIT] %s", buf);
        }
        fclose(f);
    }

    report_usb_devices();

    printf("\n[INIT] Starting interactive shell loop...\n");
    fflush(stdout);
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
