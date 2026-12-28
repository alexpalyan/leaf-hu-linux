// SPDX-License-Identifier: GPL-2.0-only
#include <stdint.h>
#include "video_seq.h"

#define NULL ((void *)0)

/* Watchdog Timer (WDT) */
#define WTCSR       (*(volatile uint32_t *)0xFFCC0004)
#define WTCNT       (*(volatile uint32_t *)0xFFCC0000)

/* Clock Pulse Generator (CPG) */
#define CPG_MSTPCR0 (*(volatile uint32_t *)0xFFC80030)
#define CPG_MSTPCR1 (*(volatile uint32_t *)0xFFC80034)
#define CPG_MSTPCR3 (*(volatile uint32_t *)0xFFC8003C)
#define CPG_MSTPCR5 (*(volatile uint32_t *)0xFFC80054)

/* Timing Controller (TCON, PA 0xFFF18000) */
#define TCON_BASE   0xFFF18000
#define TCON_REG(off) (*(volatile uint32_t *)(TCON_BASE + (off)))

/* Console UART: SCIF3 (PA 0xFFE43000) */
#define SCIF3_BASE  0xFFE43000
#define SCIF3_FTDR  (*(volatile uint8_t  *)(SCIF3_BASE + 0x0C))
#define SCIF3_FSR   (*(volatile uint16_t *)(SCIF3_BASE + 0x10))

/* Display Micom UART: SCIF1 (PA 0xFFE41000) */
#define SCIF1_BASE  0xFFE41000
#define SCIF1_SCSMR (*(volatile uint16_t *)(SCIF1_BASE + 0x00))
#define SCIF1_SCBRR (*(volatile uint8_t  *)(SCIF1_BASE + 0x04))
#define SCIF1_SCSCR (*(volatile uint16_t *)(SCIF1_BASE + 0x08))
#define SCIF1_SCFTDR (*(volatile uint8_t  *)(SCIF1_BASE + 0x0C))
#define SCIF1_SCFSR (*(volatile uint16_t *)(SCIF1_BASE + 0x10))
#define SCIF1_SCFRDR (*(volatile uint8_t  *)(SCIF1_BASE + 0x14))
#define SCIF1_SCFCR (*(volatile uint16_t *)(SCIF1_BASE + 0x18))
#define SCIF1_SCFDR (*(volatile uint16_t *)(SCIF1_BASE + 0x1C))
#define SCIF1_SCSPTR (*(volatile uint16_t *)(SCIF1_BASE + 0x20))
#define SCIF1_DL    (*(volatile uint16_t *)(SCIF1_BASE + 0x30))
#define SCIF1_CKS   (*(volatile uint16_t *)(SCIF1_BASE + 0x34))

/* Framebuffer */
#define FB_ADDR     0x10119400
#define FB_WIDTH    800
#define FB_HEIGHT   480

/* SDHI0 (PA 0xFFE4C000) */
#define SDHI0_BASE   0xFFE4C000
#define SD_CMD       (*(volatile uint16_t *)(SDHI0_BASE + 0x00))
#define SD_ARG0      (*(volatile uint16_t *)(SDHI0_BASE + 0x04))
#define SD_ARG1      (*(volatile uint16_t *)(SDHI0_BASE + 0x06))
#define SD_STOP      (*(volatile uint16_t *)(SDHI0_BASE + 0x08))
#define SD_SECCNT    (*(volatile uint16_t *)(SDHI0_BASE + 0x0A))
#define SD_RSP0      (*(volatile uint16_t *)(SDHI0_BASE + 0x0C))
#define SD_RSP1      (*(volatile uint16_t *)(SDHI0_BASE + 0x0E))
#define SD_INFO1     (*(volatile uint16_t *)(SDHI0_BASE + 0x1C))
#define SD_INFO2     (*(volatile uint16_t *)(SDHI0_BASE + 0x1E))
#define SD_CLK_CTRL  (*(volatile uint16_t *)(SDHI0_BASE + 0x24))
#define SD_SIZE      (*(volatile uint16_t *)(SDHI0_BASE + 0x26))
#define SD_ERR_STS1  (*(volatile uint16_t *)(SDHI0_BASE + 0x2C))
#define SD_ERR_STS2  (*(volatile uint16_t *)(SDHI0_BASE + 0x2E))
#define SD_BUF0      (*(volatile uint16_t *)(SDHI0_BASE + 0x30))

/* Eboot SD structure: VA 0x97CFC0E0 / PA 0x17CFC0E0;
 * is_sdhc at +0x4A and RCA at +0x4E. */
#define EBOOT_SD_IS_SDHC (*(volatile uint8_t  *)0x17CFC12A)
#define EBOOT_SD_RCA     (*(volatile uint16_t *)0x17CFC12E)

/* RGB565 colors */
#define COLOR_BLACK     0x0000
#define COLOR_DARK_BG   0x0841  /* Very dark grey-blue */
#define COLOR_WHITE     0xFFFF
#define COLOR_CYAN      0x07FF

/* Linux kernel entry address */
#define KERNEL_ENTRY_ADDR 0x08100000

/* Prototypes */
static void uart_putc(char c);
static void uart_puts(const char *s);
static void uart_puthex(uint32_t val);
static void delay_cycles(volatile uint32_t count);
static int sdhi_wait_cmd13(uint16_t rca, uint32_t *out_card_status);
static int sdhi_write_sector(uint32_t lba, const void *buf, uint32_t *out_card_status);
static void update_stage(uint32_t stage, uint8_t *buf, uint32_t cpsr, uint32_t sctlr,
                         uint32_t wtcsr, uint32_t wtcnt, uint8_t is_sdhc);
static void cpg_video_init(void);
static void video_init(void);
static void scif1_init(void);
static int panel_send_frame(const uint8_t *data, uint32_t len);
static int panel_poll_event(uint32_t max_loops);
static void draw_boot_screen(void);
static void write_marker_0x804(uint8_t *buf, uint32_t *out_card_status, const int8_t *panel, int panel_n);
static void __attribute__((naked, noreturn)) jump_to_kernel(uint32_t entry_addr);

/* ---------------- UART SCIF3 Helpers ---------------- */
static void uart_putc(char c)
{
    while (!(SCIF3_FSR & (1 << 5)));
    SCIF3_FTDR = (uint8_t)c;
    SCIF3_FSR &= ~(1 << 5);
}

static void uart_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s++);
    }
}

static void uart_puthex(uint32_t val)
{
    const char hex[] = "0123456789ABCDEF";
    uart_puts("0x");
    for (int i = 7; i >= 0; i--) {
        uart_putc(hex[(val >> (i * 4)) & 0xF]);
    }
}

static void delay_cycles(volatile uint32_t count)
{
    while (count--) {
        __asm__ volatile ("nop");
    }
}

/* ---------------- SDHI / Marker Helpers (Exact hu-hello v6 implementation) ---------------- */
static void sdhi_clock_enable(void)
{
    uint16_t clk = SD_CLK_CTRL;
    if (!(clk & 0x0100)) {
        SD_CLK_CTRL = (clk | 0x0100);
        for (volatile int i = 0; i < 1000; i++);
    }
}

static void sdhi_clock_disable(void)
{
    uint16_t clk = SD_CLK_CTRL;
    if (clk & 0x0100) {
        SD_CLK_CTRL = (clk & ~0x0100);
        for (volatile int i = 0; i < 1000; i++);
    }
}

static int sdhi_write_sector(uint32_t lba, const void *buf, uint32_t *out_card_status)
{
    const uint16_t *src16 = (const uint16_t *)buf;
    uint32_t arg;
    uint32_t timeout;

    sdhi_clock_enable();

    if (EBOOT_SD_IS_SDHC) {
        arg = lba;
    } else {
        arg = lba << 9;
    }

    SD_SIZE   = 512;
    SD_SECCNT = 1;
    SD_STOP   = 0x0000;
    SD_ARG0   = (uint16_t)(arg & 0xFFFF);
    SD_ARG1   = (uint16_t)((arg >> 16) & 0xFFFF);
    SD_INFO1  = 0x0000;
    SD_INFO2  = 0x0800;
    SD_CMD    = 0x0818; /* CMD24 */

    timeout = 500000;
    while (!(SD_INFO2 & 0x0200)) {
        WTCNT = 0x5A0000C0;
        if (SD_INFO2 & 0x007F) {
            sdhi_clock_disable();
            return -1;
        }
        if (!--timeout) {
            sdhi_clock_disable();
            return -2;
        }
    }

    for (int i = 0; i < 256; i++) {
        SD_BUF0 = src16[i];
    }

    timeout = 500000;
    while (!(SD_INFO1 & 0x0004)) {
        WTCNT = 0x5A0000C0;
        if (SD_INFO2 & 0x007F) {
            sdhi_clock_disable();
            return -3;
        }
        if (!--timeout) {
            sdhi_clock_disable();
            return -4;
        }
    }

    SD_INFO1 = 0x0000;
    sdhi_clock_disable();
    return 0;
}

static void update_stage(uint32_t stage, uint8_t *sector_buf, uint32_t in_cpsr, uint32_t in_sctlr,
                         uint32_t in_wtcsr, uint32_t in_wtcnt, uint8_t is_sdhc)
{
    uint32_t card_status = 0;
    for (int i = 0; i < 512; i++) sector_buf[i] = 0;

    sector_buf[0] = 'H'; sector_buf[1] = 'U';
    sector_buf[2] = 'B'; sector_buf[3] = 'O';
    sector_buf[4] = 'O'; sector_buf[5] = 'T';
    sector_buf[6] = '0'; sector_buf[7] = '1';

    *(uint32_t *)&sector_buf[0x08] = 1;
    *(uint32_t *)&sector_buf[0x0C] = in_cpsr;
    *(uint32_t *)&sector_buf[0x10] = in_sctlr;
    *(uint32_t *)&sector_buf[0x14] = in_wtcsr;
    *(uint32_t *)&sector_buf[0x18] = in_wtcnt;
    *(uint32_t *)&sector_buf[0x1C] = (uint32_t)is_sdhc;

    const uint8_t *ram_eboot = (const uint8_t *)0x08000000;
    for (int i = 0; i < 16; i++) {
        sector_buf[0x20 + i] = ram_eboot[i];
    }

    *(uint32_t *)&sector_buf[0x30] = stage;
    sdhi_write_sector(0x800, sector_buf, &card_status);
}

/* ---------------- CPG / Video / DU ---------------- */
static void cpg_video_init(void)
{
    /* MSTPCR3: clear DU and peripheral clock-gating bits (RMW &= only) */
    CPG_MSTPCR3 &= 0x8021523D;

    /* MSTPCR5: clear peripheral clock-gating bits in sequence */
    CPG_MSTPCR5 &= ~(1u << 29);
    CPG_MSTPCR5 &= ~(1u << 17);
    CPG_MSTPCR5 &= ~(1u << 15);
    CPG_MSTPCR5 &= ~(1u << 13);
    CPG_MSTPCR5 &= ~(1u << 1);
}

static void video_init(void)
{
    int count = sizeof(video_init_seq) / sizeof(video_init_seq[0]);
    for (int i = 0; i < count; i++) {
        volatile uint32_t *reg = (volatile uint32_t *)video_init_seq[i].addr;
        *reg = video_init_seq[i].val;
    }
}

/* ---------------- SCIF1 Display Panel ---------------- */
static uint32_t scif1_tx_timeouts = 0;

static void scif1_init(void)
{
    SCIF1_SCSCR  = 0x0000;
    SCIF1_SCFSR  = 0x0000;
    SCIF1_SCBRR  = 0x00;
    SCIF1_SCSPTR = 0x0080;
    SCIF1_SCFCR  = 0x0006;
    SCIF1_SCSMR  = 0x0000;

    SCIF1_CKS    = 0x0000;
    SCIF1_SCSCR  = 0x0002;
    SCIF1_DL     = 0x0030;
    SCIF1_SCSMR  = 0x0000;
    SCIF1_SCSMR  = 0x0000;
    SCIF1_SCSMR  = 0x0000;
    SCIF1_SCFCR  = 0x00F0;
    SCIF1_SCSCR  = 0x002E;

    SCIF1_SCFCR  = 0x00F2;
    SCIF1_SCFCR  = 0x00F0;
    SCIF1_CKS    = 0x0000;
    SCIF1_SCSCR  = 0x002E;
    SCIF1_DL     = 0x000C; /* 38400 baud */
    SCIF1_SCSMR  = 0x0030; /* 8E1 ODD Parity */
    SCIF1_SCSPTR = 0x0000;
    SCIF1_SCSCR  = 0x003E;
    SCIF1_SCFCR  = 0x00F4;
    SCIF1_SCFCR  = 0x00F0;
}

static int scif1_putc(uint8_t c)
{
    uint32_t lim = 50000;
    while (!(SCIF1_SCFSR & 0x0020)) {
        if (!--lim) {
            scif1_tx_timeouts++;
            return -1;
        }
    }
    SCIF1_SCFTDR = c;
    SCIF1_SCFSR &= ~0x0060;
    return 0;
}

/*
 * Receive polling with a timeout:
 * The lower 5 bits of SCFDR (0x001F) contain the RX FIFO count.
 * The upper byte contains the TX FIFO count, so compare (SCFDR & 0x001F).
 */
static int scif1_getc_timeout(uint8_t *out, uint32_t loops)
{
    while (loops--) {
        if ((SCIF1_SCFSR & 0x0002) || (SCIF1_SCFDR & 0x001F) > 0) {
            *out = SCIF1_SCFRDR;
            SCIF1_SCFSR &= ~0x0002;
            return 1;
        }
    }
    return 0;
}

static int panel_send_frame(const uint8_t *data, uint32_t len)
{
    uint8_t bcc = 0;
    if (scif1_putc(0x10) < 0) return -1;
    if (scif1_putc(0x02) < 0) return -1;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (scif1_putc(b) < 0) return -1;
        bcc ^= b;
        if (b == 0x10) {
            if (scif1_putc(0x10) < 0) return -1;
            bcc ^= 0x10;
        }
    }
    if (scif1_putc(0x10) < 0) return -1;
    bcc ^= 0x10;
    if (scif1_putc(0x03) < 0) return -1;
    bcc ^= 0x03;
    if (scif1_putc(bcc) < 0) return -1;
    return 0;
}

static uint8_t panel_rx_raw[256];
static uint32_t panel_rx_count = 0;

static int panel_poll_event(uint32_t max_loops)
{
    uint8_t b;
    int state = 0;
    uint8_t frame_cmd = 0;

    while (max_loops--) {
        if (!scif1_getc_timeout(&b, 100)) {
            continue;
        }
        if (panel_rx_count < sizeof(panel_rx_raw)) {
            panel_rx_raw[panel_rx_count++] = b;
        }

        switch (state) {
        case 0:
            if (b == 0x10) state = 1;
            break;
        case 1:
            if (b == 0x02) {
                state = 2;
            } else if (b == 0x06) {
                state = 0;
            } else {
                state = 0;
            }
            break;
        case 2:
            frame_cmd = b;
            state = 3;
            break;
        case 3:
            if (b == 0x10) state = 4;
            break;
        case 4:
            if (b == 0x03) {
                state = 5;
            } else {
                state = 3;
            }
            break;
        case 5:
            if (frame_cmd == 0x24) return 1;
            if (frame_cmd == 0x40) return 2;
            state = 0;
            break;
        }
    }
    return 0;
}

static const uint8_t font_h[8] = { 0x40, 0x40, 0x58, 0x64, 0x44, 0x44, 0x44, 0x00 };
static const uint8_t font_u[8] = { 0x00, 0x00, 0x44, 0x44, 0x44, 0x44, 0x3C, 0x00 };
static const uint8_t font_dash[8] = { 0x00, 0x00, 0x00, 0x7E, 0x7E, 0x00, 0x00, 0x00 };
static const uint8_t font_b[8] = { 0x40, 0x40, 0x5C, 0x62, 0x42, 0x62, 0x5C, 0x00 };
static const uint8_t font_o[8] = { 0x00, 0x00, 0x3C, 0x42, 0x42, 0x42, 0x3C, 0x00 };
static const uint8_t font_t[8] = { 0x10, 0x10, 0x7C, 0x10, 0x10, 0x10, 0x0E, 0x00 };

static void draw_glyph(volatile uint16_t *fb, int x0, int y0, const uint8_t *glyph, int scale, uint16_t color)
{
    for (int row = 0; row < 8; row++) {
        uint8_t b = glyph[row];
        for (int col = 0; col < 8; col++) {
            if (b & (0x80 >> col)) {
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) {
                        int x = x0 + col * scale + dx;
                        int y = y0 + row * scale + dy;
                        if (x >= 0 && x < FB_WIDTH && y >= 0 && y < FB_HEIGHT) {
                            fb[y * FB_WIDTH + x] = color;
                        }
                    }
                }
            }
        }
    }
}

static void draw_boot_screen(void)
{
    volatile uint16_t *fb = (volatile uint16_t *)FB_ADDR;

    /* Fill the buffer with white so the boot screen is easy to distinguish */
    for (int i = 0; i < FB_WIDTH * FB_HEIGHT; i++) {
        fb[i] = COLOR_WHITE;
    }

    /* Four-pixel border */
    for (int x = 0; x < FB_WIDTH; x++) {
        for (int t = 0; t < 4; t++) {
            fb[t * FB_WIDTH + x] = COLOR_CYAN;
            fb[(FB_HEIGHT - 1 - t) * FB_WIDTH + x] = COLOR_CYAN;
        }
    }
    for (int y = 0; y < FB_HEIGHT; y++) {
        for (int t = 0; t < 4; t++) {
            fb[y * FB_WIDTH + t] = COLOR_CYAN;
            fb[y * FB_WIDTH + (FB_WIDTH - 1 - t)] = COLOR_CYAN;
        }
    }

    /* Text "hu-boot": 7 characters, scale 6 -> 48x48 pixels per glyph */
    /* Text width: 7 * (48 + 8) = 384 pixels; centered at x=208, y=216 */
    int scale = 6;
    int step = 8 * scale + 8;
    int x = (FB_WIDTH - (7 * step - 8)) / 2;
    int y = (FB_HEIGHT - 8 * scale) / 2;

    draw_glyph(fb, x + 0 * step, y, font_h, scale, COLOR_BLACK);
    draw_glyph(fb, x + 1 * step, y, font_u, scale, COLOR_BLACK);
    draw_glyph(fb, x + 2 * step, y, font_dash, scale, COLOR_CYAN);
    draw_glyph(fb, x + 3 * step, y, font_b, scale, COLOR_BLACK);
    draw_glyph(fb, x + 4 * step, y, font_o, scale, COLOR_BLACK);
    draw_glyph(fb, x + 5 * step, y, font_o, scale, COLOR_BLACK);
    draw_glyph(fb, x + 6 * step, y, font_t, scale, COLOR_BLACK);
}

/* ---------------- Marker 0x804: MODEMR and MSTPCR0..6 ---------------- */
static void write_marker_0x804(uint8_t *buf, uint32_t *out_card_status, const int8_t *panel, int panel_n)
{
    for (int i = 0; i < 512; i++) buf[i] = 0;

    /* Sector signature */
    buf[0] = 'M'; buf[1] = 'O'; buf[2] = 'D'; buf[3] = 'E';
    buf[4] = 'M'; buf[5] = 'S'; buf[6] = 'T'; buf[7] = 'P';

    /* Read MODEMR (0xFFCC0020) */
    volatile uint32_t *modemr_reg = (volatile uint32_t *)0xFFCC0020;
    *(uint32_t *)&buf[0x08] = *modemr_reg;

    /* Read MSTPCR0..10 (0xFFC80030 .. 0xFFC80058) */
    volatile uint32_t *mstp_base = (volatile uint32_t *)0xFFC80030;
    for (int i = 0; i < 11; i++) {
        *(uint32_t *)&buf[0x10 + i * 4] = mstp_base[i];
    }

    /* +0x40: "PANL" and SCIF1 panel exchange results */
    buf[0x40] = 'P'; buf[0x41] = 'A'; buf[0x42] = 'N'; buf[0x43] = 'L';
    for (int i = 0; i < panel_n; i++) {
        buf[0x44 + i] = (uint8_t)panel[i];
    }

    /* +0x5C: received byte count; +0x60..: raw log (up to 416 bytes) */
    *(uint32_t *)&buf[0x5C] = panel_rx_count;
    for (uint32_t i = 0; i < panel_rx_count && i < 416; i++) {
        buf[0x60 + i] = panel_rx_raw[i];
    }

    sdhi_write_sector(0x804, buf, out_card_status);
}

/* ---------------- L2 (PL310 @0xF0100000) and CPU state: marker 0x805 ---------------- */
#define L2C_BASE        0xF0100000
#define L2C_REG(off)    (*(volatile uint32_t *)(L2C_BASE + (off)))
#define L2C_CTRL        0x100
#define L2C_AUX         0x104
#define L2C_SYNC        0x730
#define L2C_INV_WAY     0x77C

/*
 * The kernel decompressor enables caches. If eboot left L2 enabled, the
 * decompressed kernel may remain in L2 after only L1 is cleared. Disable and
 * invalidate L2 without writeback: the bootloader and kernel are already
 * correct in RAM, while dirty L2 lines contain stale eboot data.
 */
static void l2_disable_and_mark(uint8_t *buf, uint32_t *out_card_status)
{
    uint32_t v;

    for (int i = 0; i < 512; i++) buf[i] = 0;
    buf[0] = 'C'; buf[1] = 'P'; buf[2] = 'U'; buf[3] = 'S';
    buf[4] = 'T'; buf[5] = 'A'; buf[6] = 'T'; buf[7] = 'E';

    __asm__ volatile ("mrc p15, 0, %0, c0, c0, 0" : "=r" (v));   /* MIDR */
    *(uint32_t *)&buf[0x08] = v;
    __asm__ volatile ("mrc p15, 4, %0, c15, c0, 0" : "=r" (v));  /* CBAR */
    *(uint32_t *)&buf[0x0C] = v;
    __asm__ volatile ("mrc p15, 0, %0, c1, c0, 1" : "=r" (v));   /* ACTLR */
    *(uint32_t *)&buf[0x10] = v;

    uint32_t ctrl = L2C_REG(L2C_CTRL);
    uint32_t aux = L2C_REG(L2C_AUX);
    *(uint32_t *)&buf[0x14] = ctrl;
    *(uint32_t *)&buf[0x18] = aux;

    if (ctrl & 1) {
        uint32_t ways = (aux & (1u << 16)) ? 0xFFFF : 0xFF;
        L2C_REG(L2C_CTRL) = 0;
        __asm__ volatile ("dsb" : : : "memory");
        L2C_REG(L2C_INV_WAY) = ways;
        while (L2C_REG(L2C_INV_WAY) & ways);
        L2C_REG(L2C_SYNC) = 0;
        while (L2C_REG(L2C_SYNC) & 1);
    }
    *(uint32_t *)&buf[0x1C] = L2C_REG(L2C_CTRL);

    sdhi_write_sector(0x805, buf, out_card_status);
}

/* ---------------- Jump to Linux kernel (ARM Linux Protocol) ---------------- */
static void __attribute__((naked, noreturn)) jump_to_kernel(uint32_t entry_addr)
{
    /*
     * AAPCS: entry_addr is passed in r0.
     * ARM Linux boot protocol:
     * - r0 = 0
     * - r1 = 0xFFFFFFFF (~0UL)
     * - r2 = 0 (for an appended DTB / CONFIG_ARM_APPENDED_DTB)
     * - MMU and caches disabled, IRQ/FIQ masked.
     */
    __asm__ volatile (
        "mov r3, r0\n\t"       /* preserve entry_addr in r3 */
        "cpsid if\n\t"         /* mask IRQ and FIQ */
        "mov r0, #0\n\t"       /* r0 = 0 */
        "mvn r1, #0\n\t"       /* r1 = ~0 = 0xFFFFFFFF */
        "mov r2, #0\n\t"       /* r2 = 0 */
        "bx r3\n\t"            /* branch to entry_addr in ARM state */
    );
}

/* ---------------- Main entry point ---------------- */
int main(uint32_t in_cpsr, uint32_t in_sctlr, uint32_t in_wtcsr, uint32_t in_wtcnt)
{
    static uint8_t sector_buf[512] __attribute__((aligned(4)));
    uint32_t card_status = 0;
    uint8_t is_sdhc = EBOOT_SD_IS_SDHC;

    /* 1. Stop watchdog timer */
    WTCSR = 0xA5000000;

    uart_puts("\r\n======================================================\r\n");
    uart_puts("   Clarion QY8652NB Bare-Metal Bootloader\r\n");
    uart_puts("   Linux from SD update slot (Bare Metal)\r\n");
    uart_puts("======================================================\r\n");
    uart_puts("[BOOT] CPSR="); uart_puthex(in_cpsr);
    uart_puts(" SCTLR="); uart_puthex(in_sctlr);
    uart_puts(" WTCSR="); uart_puthex(in_wtcsr);
    uart_puts(" is_sdhc="); uart_puthex(is_sdhc);
    uart_puts("\r\n");

    /* 2. Write marker 0x800: stage = 1 */
    uart_puts("[BOOT] 1. Writing marker 0x800 stage 1...\r\n");
    update_stage(1, sector_buf, in_cpsr, in_sctlr, in_wtcsr, in_wtcnt, is_sdhc);

    /* 3. Initialize display (CPG, DU+TCON, SCIF1 panel, draw boot screen) */
    uart_puts("[BOOT] 2. Initializing Display (CPG, DU, TCON)...\r\n");
    cpg_video_init();
    video_init();

    uart_puts("[BOOT] 3. Rendering 'hu-boot' screen...\r\n");
    draw_boot_screen();

    uart_puts("[BOOT] 4. Panel SCIF1 exchange...\r\n");
    scif1_init();
    int8_t panel[13];
    int pn = 0;
    panel[pn++] = panel_send_frame((const uint8_t[]){ 0x23 }, 1);
    panel[pn++] = panel_poll_event(10000);
    panel[pn++] = panel_poll_event(30000);
    panel[pn++] = panel_send_frame((const uint8_t[]){ 0x25 }, 1);
    panel[pn++] = panel_poll_event(10000);
    panel[pn++] = panel_send_frame((const uint8_t[]){ 0x71 }, 1);
    panel[pn++] = panel_poll_event(10000);
    panel[pn++] = panel_poll_event(30000);
    panel[pn++] = panel_send_frame((const uint8_t[]){ 0x40, 0x30, 0x31, 0x10 }, 4);
    panel[pn++] = panel_poll_event(5000);
    panel[pn++] = panel_send_frame((const uint8_t[]){ 0x40, 0x31, 0x31, 0x10 }, 4);
    panel[pn++] = panel_poll_event(10000);

    /* 4. Write marker 0x804 (MODEMR and MSTPCR0..6) */
    uart_puts("[BOOT] 5. Writing hardware status to marker 0x804 (MODEMR, MSTPCR)...\r\n");
    write_marker_0x804(sector_buf, &card_status, panel, pn);

    /* 4b. L2 and CPU state: marker 0x805 */
    uart_puts("[BOOT] 5a. L2 (PL310) check/disable, marker 0x805...\r\n");
    l2_disable_and_mark(sector_buf, &card_status);

    /* 5. Write marker 0x800: stage = 2 (ready to jump) */
    uart_puts("[BOOT] 6. Writing marker 0x800 stage 2 (ready to jump)...\r\n");
    update_stage(2, sector_buf, in_cpsr, in_sctlr, in_wtcsr, in_wtcnt, is_sdhc);

    /* 6. Check SCTLR and prepare to jump */
    uint32_t sctlr;
    __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r" (sctlr));
    uart_puts("[BOOT] Current SCTLR="); uart_puthex(sctlr); uart_puts("\r\n");

    /* Ensure MMU (bit 0), D-cache (bit 2), and I-cache (bit 12) are disabled */
    sctlr &= ~((1 << 0) | (1 << 2) | (1 << 12));
    __asm__ volatile ("mcr p15, 0, %0, c1, c0, 0" : : "r" (sctlr));

    uart_puts("[BOOT] JUMPING TO LINUX KERNEL @ 0x08100000...\r\n");

    /* Jump to Linux kernel */
    jump_to_kernel(KERNEL_ENTRY_ADDR);

    /* Never reached */
    while (1);
    return 0;
}
