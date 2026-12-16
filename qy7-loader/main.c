// SPDX-License-Identifier: GPL-2.0-only
#include <stdint.h>

#define NULL ((void *)0)

/* =========================================================================
 * 1. MMIO addresses and registers for Renesas SH-4A (Clarion QY7)
 * ========================================================================= */

/* QY7 WDT registers use keyed 32-bit accesses. */
#define WDT_WDTST           (*(volatile uint32_t *)0xFFCC0000)
#define WDT_WTCSR           (*(volatile uint32_t *)0xFFCC0004)
#define WDT_WTBST           (*(volatile uint32_t *)0xFFCC0008)
#define WDT_WDTCNT          (*(volatile uint32_t *)0xFFCC0010)
#define WDT_WDTBCNT         (*(volatile uint32_t *)0xFFCC0018)
#define WDT_ENABLE          0xA50000E0
#define WDT_FEED_COUNT      0x5A000191
#define WDT_FEED_BASE       0x55000000
#define TMU0_CLOCK_HZ       2625000

/* CPU Identification & Cache / MMU */
#define MMUCR_REG           (*(volatile uint32_t *)0xFF000010)
#define CCR_REG             (*(volatile uint32_t *)0xFF00001C)
#define PVR_REG             (*(volatile uint32_t *)0xFF000030)
#define CVR_REG             (*(volatile uint32_t *)0xFF000040)
#define PRR_REG             (*(volatile uint32_t *)0xFF000044)

/* Clock Pulse Generator (CPG) */
#define CPG_FRQCR           (*(volatile uint32_t *)0xFFC80000)
#define SH_FRQCR            (*(volatile uint32_t *)0xFFC00000)
#define CPG_MSTPCR3         (*(volatile uint32_t *)0xFFC8003C)

/* QY7 LBSC addresses observed in the WinCE pre-DU trace. */
#define LBSC_ECSWCR3        (*(volatile uint32_t *)0xFF802044)
#define LBSC_ECSWCR4        (*(volatile uint32_t *)0xFF802048)
#define LBSC_CS0CTRL        (*(volatile uint32_t *)0xFF802000)
#define LBSC_ECS5CTRL       (*(volatile uint32_t *)0xFF80201C)
#define LBSC_ECS2CTRL       (*(volatile uint32_t *)0xFF802010)
#define LBSC_DMAWCR3        (*(volatile uint32_t *)0xFF802064)

/* USBPHY and ROSE writes copied from the WinCE pre-DU trace. */
#define USBPHY_REG(off)     (*(volatile uint32_t *)(0xFFE70800 + (off)))
#define USBPHY_SYS_REG(off) (*(volatile uint32_t *)(0xFFE70000 + (off)))
#define USBPHY_POLL_LIMIT   (10U * TMU0_CLOCK_HZ / 1000U)
#define ROSE_PA_REG         (*(volatile uint16_t *)0x19400012)
static uint32_t usbphy_poll_status;
static uint32_t usbphy_poll_ticks;
static uint32_t usbphy_ready;

/* Timer Unit (TMU0) */
#define TMU_TOCR            (*(volatile uint8_t  *)0xFFD80000)
#define TMU_TSTR            (*(volatile uint8_t  *)0xFFD80004)
#define TMU_TCOR0           (*(volatile uint32_t *)0xFFD80008)
#define TMU_TCNT0           (*(volatile uint32_t *)0xFFD8000C)
#define TMU_TCR0            (*(volatile uint16_t *)0xFFD80010)

/* Console UART: SCIF6 (P4 0xFFE46000) - QY7 bootloader console port */
#define SCIF6_BASE          0xFFE46000
#define SCIF6_SCFTDR        (*(volatile uint8_t  *)(SCIF6_BASE + 0x0C))
#define SCIF6_SCFSR         (*(volatile uint16_t *)(SCIF6_BASE + 0x10))

/* Display Micom UART: SCIF3 (P4 0xFFE43000) */
#define SCIF3_BASE          0xFFE43000
#define SCIF3_SCSMR         (*(volatile uint16_t *)(SCIF3_BASE + 0x00))
#define SCIF3_SCBRR         (*(volatile uint8_t  *)(SCIF3_BASE + 0x04))
#define SCIF3_SCSCR         (*(volatile uint16_t *)(SCIF3_BASE + 0x08))
#define SCIF3_SCFTDR        (*(volatile uint8_t  *)(SCIF3_BASE + 0x0C))
#define SCIF3_SCFSR         (*(volatile uint16_t *)(SCIF3_BASE + 0x10))
#define SCIF3_SCFRDR        (*(volatile uint8_t  *)(SCIF3_BASE + 0x14))
#define SCIF3_SCFCR         (*(volatile uint16_t *)(SCIF3_BASE + 0x18))
#define SCIF3_SCFDR         (*(volatile uint16_t *)(SCIF3_BASE + 0x1C))
#define SCIF3_SCSPTR        (*(volatile uint16_t *)(SCIF3_BASE + 0x20))
#define SCIF3_SCLSR         (*(volatile uint16_t *)(SCIF3_BASE + 0x24))

/* Display Unit (DU): P4 0xFFF80000 */
#define DU_BASE             0xFFF80000
#define DU_REG(off)         (*(volatile uint32_t *)(DU_BASE + (off)))

/* Framebuffer: physical 0x0E700000, mapped P2 uncached: 0xAE700000 */
#define FB_ADDR_P2          0xAE700000
#define FB_WIDTH            800
#define FB_HEIGHT           480

/* SDHI0 (P4 0xFFE4C000) */
#define SDHI0_BASE          0xFFE4C000
#define SD_CMD              (*(volatile uint16_t *)(SDHI0_BASE + 0x00))
#define SD_ARG0             (*(volatile uint16_t *)(SDHI0_BASE + 0x04))
#define SD_ARG1             (*(volatile uint16_t *)(SDHI0_BASE + 0x06))
#define SD_STOP             (*(volatile uint16_t *)(SDHI0_BASE + 0x08))
#define SD_SECCNT           (*(volatile uint16_t *)(SDHI0_BASE + 0x0A))
#define SD_RSP0             (*(volatile uint16_t *)(SDHI0_BASE + 0x0C))
#define SD_INFO1            (*(volatile uint16_t *)(SDHI0_BASE + 0x1C))
#define SD_INFO2            (*(volatile uint16_t *)(SDHI0_BASE + 0x1E))
#define SD_CLK_CTRL         (*(volatile uint16_t *)(SDHI0_BASE + 0x24))
#define SD_SIZE             (*(volatile uint16_t *)(SDHI0_BASE + 0x26))
#define SD_BUF0             (*(volatile uint16_t *)(SDHI0_BASE + 0x30))

/* Saved entry CPU registers structure from entry.S (placed in .data) */
struct saved_cpu_regs {
    uint32_t r0, r1, r2, r3, r4, r5, r6, r7;
    uint32_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint32_t sr, pr, vbr, gbr, mach, macl;
};

volatile struct saved_cpu_regs saved_regs
    __attribute__((section(".noinit")));

/* Initial state of TMU and clock registers upon entry */
static uint32_t entry_tstr = 0;
static uint32_t entry_tcr0 = 0;
static uint32_t entry_tcor0 = 0;
static uint32_t entry_tcnt0 = 0;
static uint32_t entry_frqcr_cpg = 0;
static uint32_t entry_frqcr_sh = 0;
static uint32_t entry_ccr = 0;
static uint32_t final_ccr = 0;
static uint32_t du_entry[18];
static uint32_t dmac_entry[8];
static uint32_t intc_entry[16];
static uint32_t du_mstpcr3_before;
static uint32_t du_mstpcr3_after;
static uint32_t loader_tmu_start;
static uint32_t tmu_at_du_init;
static uint32_t tmu_at_dppr_enable;
static uint32_t tmu_at_first_panel_frame;
static uint32_t panel_frame_count;
static uint32_t escr02_after_du_init;

#define OCI_BIT             0x00000800
#define ICI_BIT             0x00000008

static __attribute__((noinline)) void prepare_kernel_cache(void)
{
    uint32_t ccr = CCR_REG;

    entry_ccr = ccr;
    CCR_REG = (ccr & ~OCI_BIT) | ICI_BIT;
    __asm__ volatile("synco" ::: "memory");
    final_ccr = CCR_REG;
}

static void snapshot_entry_hardware(void)
{
    static const uint16_t du_offsets[18] = {
        0x0000, 0x0004, 0x0008, 0x000c, 0x0018,
        0x0100, 0x0104, 0x0110, 0x0114, 0x0120,
        0x0200, 0x0204, 0x0210, 0x0214, 0x0220,
        0x0300, 0x0400, 0x0040,
    };
    volatile uint32_t *int2 = (volatile uint32_t *)0xFF804000;

    for (int i = 0; i < 18; i++) {
        du_entry[i] = DU_REG(du_offsets[i]);
    }
    volatile uint32_t *hpb_common = (volatile uint32_t *)0xFFC09000;
    volatile uint32_t *hpb_chan = (volatile uint32_t *)0xFFC08000;
    dmac_entry[0] = hpb_common[0x24 / 4]; /* DACTSR0 */
    dmac_entry[1] = hpb_common[0x28 / 4]; /* DACTSR1 */
    dmac_entry[2] = hpb_common[0x0c / 4]; /* DINTSR0 */
    dmac_entry[3] = hpb_common[0x10 / 4]; /* DINTSR1 */
    dmac_entry[4] = hpb_common[0x1c / 4]; /* DINTMR0 */
    dmac_entry[5] = hpb_common[0x20 / 4]; /* DINTMR1 */
    dmac_entry[6] = hpb_chan[0x810 / 4];  /* QY7 DTE0 */
    dmac_entry[7] = hpb_chan[0x814 / 4];  /* QY7 DTE1 */
    intc_entry[0] = *(volatile uint32_t *)0xFF000028; /* INTEVT */
    intc_entry[1] = int2[0x40 / 4]; /* INT2 mask */
    intc_entry[2] = int2[0x3c / 4]; /* INT2 pending groups */
}

/* Display panel communication logs via SCIF3 */
#define MAX_PANEL_LOG 256
#define MAX_PANEL_RX_FRAMES 32
static uint8_t panel_rx_log[MAX_PANEL_LOG];
static uint32_t panel_rx_count = 0;
static uint32_t tmu_at_first_rx_byte = 0;
static uint8_t has_first_rx_byte = 0;

struct panel_rx_frame_ts {
    uint32_t tmu;
    uint16_t start;
    uint16_t end;
    uint8_t kind; /* 1 = DLE STX ... DLE ETX BCC, 2 = DLE ACK/NAK */
};
static struct panel_rx_frame_ts panel_rx_frames[MAX_PANEL_RX_FRAMES];
static uint32_t panel_rx_frame_count = 0;
static uint8_t rx_parse_state = 0;
static uint16_t rx_cur_start = 0;

/* Step-by-step handshake journal (printed in c_main after panel setup) */
#define MAX_PANEL_HS_EVENTS 64
enum {
    HS_TX = 1,
    HS_RX_ACK = 2,
    HS_RX_NAK = 3,
    HS_RX_FRAME = 4,
    HS_RX_BAD_BCC = 5,
    HS_STOP_NO_ACK = 6,
    HS_STOP_NO_REPLY = 7,
};
struct panel_hs_event {
    uint32_t tmu;
    uint8_t type;
    uint8_t cmd;
    uint8_t arg;
    uint8_t data[16];
};
static struct panel_hs_event panel_hs_events[MAX_PANEL_HS_EVENTS];
static uint32_t panel_hs_count = 0;

static void hs_log_event(uint32_t tmu, uint8_t type, uint8_t cmd, uint8_t arg,
                         const uint8_t *data, uint8_t len)
{
    if (panel_hs_count >= MAX_PANEL_HS_EVENTS) {
        return;
    }
    struct panel_hs_event *ev = &panel_hs_events[panel_hs_count++];
    ev->tmu = tmu;
    ev->type = type;
    ev->cmd = cmd;
    ev->arg = arg;
    if (data && len) {
        uint8_t copy_len = len > sizeof(ev->data) ? (uint8_t)sizeof(ev->data) : len;
        for (uint8_t i = 0; i < copy_len; i++) {
            ev->data[i] = data[i];
        }
    }
}

static uint8_t panel_tx_wire_log[MAX_PANEL_LOG];
static uint32_t panel_tx_wire_count = 0;
static uint8_t marker_810_stage1[512];
static uint8_t marker_811_entry[512];
static uint8_t marker_813_entry[512];

/* =========================================================================
 * 2. Helper functions for console (SCIF6)
 * ========================================================================= */
static void scif6_putc(char c)
{
    while (!(SCIF6_SCFSR & (1 << 5)));
    SCIF6_SCFTDR = (uint8_t)c;
    SCIF6_SCFSR &= ~(1 << 5);
}

static void scif6_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') scif6_putc('\r');
        scif6_putc(*s++);
    }
}

static void scif6_puthex32(uint32_t v)
{
    const char h[] = "0123456789ABCDEF";
    scif6_puts("0x");
    for (int i = 7; i >= 0; i--) {
        scif6_putc(h[(v >> (i * 4)) & 0xF]);
    }
}

static void scif6_puthex8(uint8_t b)
{
    const char h[] = "0123456789ABCDEF";
    scif6_putc(h[(b >> 4) & 0xF]);
    scif6_putc(h[b & 0xF]);
}

/* =========================================================================
 * 3. Exact timers (TMU0)
 * ========================================================================= */
static void tmu_init(void)
{
    /* Stop TMU0 before reconfiguring */
    TMU_TSTR &= ~1;
    TMU_TCR0 = 0x0001; /* Prescaler P/16 */
    TMU_TCOR0 = 0xFFFFFFFF;
    TMU_TCNT0 = 0xFFFFFFFF;
    TMU_TSTR |= 1; /* Start free-running TMU0 */
}

static uint32_t tmu_elapsed_ticks(uint32_t count)
{
    return loader_tmu_start - count;
}

static void delay_ms(uint32_t ms)
{
    uint32_t start = TMU_TCNT0;
    uint32_t ticks = ms * 2625; /* 2625 ticks per 1 ms at P=42 MHz / 16 */
    while ((start - TMU_TCNT0) < ticks) {
    }
}

static void wdt_feed(void)
{
    WDT_WDTST = WDT_FEED_COUNT;
    WDT_WTBST = WDT_FEED_BASE;
}

static void wdt_enable(void)
{
    WDT_WTCSR = WDT_ENABLE;
    wdt_feed();
}

/* =========================================================================
 * 4. SDHI driver: writing diagnostic markers to card sectors
 * ========================================================================= */
static void sdhi_clock_enable(void)
{
    uint16_t clk = SD_CLK_CTRL;
    if (!(clk & 0x0100)) {
        SD_CLK_CTRL = (clk | 0x0100);
        delay_ms(1);
    }
}

static void sdhi_clock_disable(void)
{
    uint16_t clk = SD_CLK_CTRL;
    if (clk & 0x0100) {
        SD_CLK_CTRL = (clk & ~0x0100);
        delay_ms(1);
    }
}

static int sdhi_write_sector(uint32_t lba, const void *buf)
{
    const uint16_t *src16 = (const uint16_t *)buf;
    uint32_t arg;
    uint32_t timeout;

    sdhi_clock_enable();

    uint8_t is_sdhc = 1;
    volatile uint8_t *p_sdhc = (volatile uint8_t *)0x8B0B13B9;
    if (*p_sdhc == 0) {
        is_sdhc = 0;
    }

    arg = is_sdhc ? lba : (lba << 9);

    SD_SIZE   = 512;
    SD_SECCNT = 1;
    SD_STOP   = 0x0000;
    SD_ARG0   = (uint16_t)(arg & 0xFFFF);
    SD_ARG1   = (uint16_t)((arg >> 16) & 0xFFFF);
    SD_INFO1  = 0x0000;
    SD_INFO2  = 0x0800;
    SD_CMD    = 0x0818; /* CMD24 */

    timeout = 1000000;
    while (!(SD_INFO2 & 0x0200)) {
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

    timeout = 1000000;
    while (!(SD_INFO1 & 0x0004)) {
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

/* =========================================================================
 * 5. Display Unit (DU) initialization - exact sequence for QY7
 * ========================================================================= */
static void du_clock_enable(void)
{
    /*
     * The IPL leaves MSTPCR3 = 0x1F003F02, which stops the DU. The WinCE
     * kernel starts it at 0x8804915E with this mask before the first DU
     * access; QY8 uses the same bit 28.
     */
    du_mstpcr3_before = CPG_MSTPCR3;
    CPG_MSTPCR3 &= 0x0FFFFFFF;
    du_mstpcr3_after = CPG_MSTPCR3;
}

static void predu_platform_init(void)
{
    /*
     * WinCE/EH12 first sets LBSC timing before DU. The SH7770 BSP names
     * these registers; exact QY7 CS device mappings remain unconfirmed.
     */
    LBSC_ECSWCR3 = 0xC0000000; /* EH12 wait-state value, repeated in trace. */
    LBSC_CS0CTRL = 0x00800000; /* EH12/NK CS0 value. */
    LBSC_ECS5CTRL = 0xA0000000; /* EH12 CS5 value before NK update. */
    LBSC_ECS2CTRL = 0xD0000000; /* EH12/NK CS2 value. */
    LBSC_DMAWCR3 = 0x80000000; /* EH12/NK DMA wait-state value. */

    /*
     * NK clears MSTPCR3 bits 28..31 (RMW mask 0x0fffffff). This enables
     * the clock domain used by DU; QEMU begins at zero, unlike hardware.
     */
    du_clock_enable();

    /* Match the complete WinCE USBPHY initialization and bounded ready poll. */
    USBPHY_REG(0x58) |= 0x00000080; /* nk.exe+0x490EE read-modify-write. */
    USBPHY_REG(0x00) = 0x00000001; /* nk.exe+0x490FA. */
    USBPHY_REG(0x04) = 0x00000001; /* nk.exe+0x490FE. */
    USBPHY_REG(0x04) = 0x00000003; /* nk.exe+0x49100. */
    uint32_t poll_start = TMU_TCNT0;
    do {
        usbphy_poll_status = USBPHY_REG(0x08);
        usbphy_poll_ticks = poll_start - TMU_TCNT0;
        if ((usbphy_poll_status & 0xC0000000) == 0xC0000000) {
            usbphy_ready = 1;
            break;
        }
    } while (usbphy_poll_ticks < USBPHY_POLL_LIMIT);
    USBPHY_REG(0x04) = 0x00000007; /* nk.exe+0x49110. */
    USBPHY_SYS_REG(0x94) = 0x00FF0040; /* nk.exe+0x49116. */
    USBPHY_SYS_REG(0x9C) = 0x00000001; /* nk.exe+0x4911A. */
    USBPHY_REG(0x0C) = 0x00000000; /* nk.exe+0x49120. */
    USBPHY_REG(0x1C) = 0x00000000; /* nk.exe+0x49126 delay slot. */

    /* NK re-applies LBSC timing and changes ECS5CTRL before DU. */
    LBSC_ECSWCR3 = 0xFF000000; /* NK final ECSWCR3 value. */
    LBSC_ECSWCR4 = 0xFF000000; /* NK ECSWCR4 value. */
    LBSC_CS0CTRL = 0x00800000; /* NK re-applies CS0 timing. */
    LBSC_ECS5CTRL = 0x80000000; /* NK changes the EH12 CS5 value. */
    LBSC_ECS2CTRL = 0xD0000000; /* NK re-applies CS2 timing. */

    /* NK clears bit 3 of this 16-bit ROSE register via read-modify-write. */
    ROSE_PA_REG &= (uint16_t)~0x0008; /* nk.exe+0x3E2CE clears bit 3. */

    /* DMAWCR3 is written again by NK immediately after the ROSE operation. */
    LBSC_DMAWCR3 = 0x80000000; /* nk.exe+0x3E2D6 restores DMAWCR3. */
}

static void du_init(void)
{
    tmu_at_du_init = TMU_TCNT0;
    DU_REG(0x00000) = 0x00000200; /* DSYSR: stop display timing */
    DU_REG(0x00018) = 0x76543210; /* Disable every display plane */
    DU_REG(0x00004) = 0x0700C000;
    DU_REG(0x0000C) = 0x0000CB3F; /* DSRCR */
    DU_REG(0x00018) = 0x76000000; /* DPPR */
    DU_REG(0x00090) = 0x0000007C; /* DOOR */
    DU_REG(0x00094) = 0x00000800; /* CDER */
    DU_REG(0x00098) = 0x00000000; /* BPOR: black background (UPNK) */
    DU_REG(0x013FC) = 0x00000800;
    DU_REG(0x00014) = 0x00010000;
#ifdef QY7_ESCR02_FIX
    DU_REG(0x10000) = 0x00000000; /* ESCR02: UPNK/WinCE Du0escr default */
#endif

    DU_REG(0x00040) = 0x000000B0; /* HDSR = 176 */
    DU_REG(0x00044) = 0x000003E0; /* HDER = 992 (active 800) */
    DU_REG(0x00048) = 0x0000001F; /* VDSR = 31 */
    DU_REG(0x0004C) = 0x00000201; /* VDER = 513 (active 480) */
    DU_REG(0x00050) = 0x0000041F; /* HCR  = 1055 */
    DU_REG(0x00054) = 0x0000004E; /* HSWR = 78 */
    DU_REG(0x00058) = 0x0000020C; /* VCR  = 524 */
    DU_REG(0x0005C) = 0x00000209; /* VSPR = 521 */

    DU_REG(0x00000) = 0x00000100; /* DSYSR DEN=1 */

    DU_REG(0x0013C) = 0x00000FFF;
    DU_REG(0x0023C) = 0x00000FFF;
    DU_REG(0x0033C) = 0x00000FFF;
    DU_REG(0x0043C) = 0x00000FFF;

    DU_REG(0x00078) = 0x000000C2;
    DU_REG(0x0007C) = 0x00000330;
    DU_REG(0x00010) = 0x00000800; /* DIER VBE=1 */

    /* Plane 1 setup in WinCE order (after DSYSR=0x100). */
    DU_REG(0x00100) = 0x00004001; /* P1MR: 16bpp RGB565 */
    DU_REG(0x00104) = 0x00000320; /* P1MWR: 800 */
    DU_REG(0x00108) = 0x000000FF; /* P1ALPHAR */
    DU_REG(0x00110) = 0x00000320; /* P1DSXR: width 800 */
    DU_REG(0x00114) = 0x000001E0; /* P1DSYR: height 480 */
    /* P1DPXR/P1DPYR/P1SPXR: inferred from WinCE PC steps between traced writes. */
    DU_REG(0x00118) = 0x00000000; /* P1DPXR: X pos 0 */
    DU_REG(0x0011C) = 0x00000000; /* P1DPYR: Y pos 0 */
    DU_REG(0x00120) = 0x0E700000; /* P1DSA0R: physical FB address */
    DU_REG(0x00130) = 0x00000000; /* P1SPXR: src X offset 0 */
    DU_REG(0x00134) = 0x00000000; /* P1SPYR: src Y offset 0 */
    /* P1WASPR: WinCE may not write this, but hardware leaves garbage here. */
    DU_REG(0x00138) = 0x00000000; /* P1WASPR: 0 */
    DU_REG(0x00018) = 0x76000008; /* DPPR Plane 1 enabled */
    tmu_at_dppr_enable = TMU_TCNT0;
    escr02_after_du_init = DU_REG(0x10000);
}

/* =========================================================================
 * 6. SCIF3 initialization and Display Micom protocol (exact BCC formula)
 * ========================================================================= */
static void scif3_init(void)
{
    /* 1. Stop transmitter and receiver before reconfiguring */
    SCIF3_SCSCR = 0x0000;

    /* 2. Hardware FIFO reset */
    SCIF3_SCFCR = 0x00F0;

    /* 3. Clear error status flags */
    SCIF3_SCFSR = 0x0000;
    SCIF3_SCLSR = 0x0000;

    /* 4. Frame format: 8 data bits, odd parity (PE=1, PM=1 -> 0x0030), 1 stop bit, CKS=0 */
    SCIF3_SCSMR = 0x0030;

    /* 5. Baud rate 9600: SCBRR = 0x88 at P=42 MHz */
    SCIF3_SCBRR = 0x88;

    /* 6. Pin control SPTR */
    SCIF3_SCSPTR = 0x0000;

    /* 7. Release FIFO reset (activate buffers) */
    SCIF3_SCFCR = 0x0000;

    /* 8. Enable transmitter and receiver (TE=1, RE=1) */
    SCIF3_SCSCR = 0x0030;
}

static int scif3_send_byte(uint8_t b)
{
    uint32_t lim = 50000;
    while (!(SCIF3_SCFSR & (1 << 5))) { /* TDFE */
        if (!--lim) return -1;
    }
    SCIF3_SCFTDR = b;
    SCIF3_SCFSR &= ~((1 << 5) | (1 << 6)); /* clear TDFE & TEND */

    if (panel_tx_wire_count < MAX_PANEL_LOG) {
        panel_tx_wire_log[panel_tx_wire_count++] = b;
    }
    return 0;
}

/*
 * Clarion Display Micom BCC calculation:
 * XOR of all bytes after 10 02 up to ETX inclusive, with DLE stuffing and DLE before ETX.
 */
static int panel_send_frame(const uint8_t *data, uint32_t len)
{
    uint8_t bcc = 0;
    if (scif3_send_byte(0x10) < 0) return -1; /* DLE */
    if (scif3_send_byte(0x02) < 0) return -1; /* STX */

    for (uint32_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (scif3_send_byte(b) < 0) return -1;
        bcc ^= b;
        if (b == 0x10) {
            /* DLE stuffing: send second DLE and include it in BCC */
            if (scif3_send_byte(0x10) < 0) return -1;
            bcc ^= 0x10;
        }
    }

    /* DLE before ETX: send and include in BCC */
    if (scif3_send_byte(0x10) < 0) return -1;
    bcc ^= 0x10;

    /* ETX (0x03): send and include in BCC */
    if (scif3_send_byte(0x03) < 0) return -1;
    bcc ^= 0x03;

    /* BCC checksum byte */
    if (scif3_send_byte(bcc) < 0) return -1;
    if (panel_frame_count == 0) {
        tmu_at_first_panel_frame = TMU_TCNT0;
    }
    panel_frame_count++;
    return 0;
}

static int panel_send_ack_code(uint8_t code)
{
    if (scif3_send_byte(0x10) < 0) return -1;
    if (scif3_send_byte(code) < 0) return -1;
    return 0;
}

static uint8_t hs_got_ack = 0;
static uint8_t hs_got_nak = 0;
static uint8_t hs_last_cmd = 0;
static uint8_t rx_body[64];
static uint8_t rx_body_len = 0;
static uint8_t rx_bcc = 0;

static void scif3_step_rx(void)
{
    while ((SCIF3_SCFSR & 0x0003) || (SCIF3_SCFDR & 0x001F)) {
        uint8_t b = SCIF3_SCFRDR;
        uint32_t now = TMU_TCNT0;
        SCIF3_SCFSR &= ~0x0003;
        if (!has_first_rx_byte) {
            tmu_at_first_rx_byte = now;
            has_first_rx_byte = 1;
        }
        uint16_t cur_idx = (uint16_t)panel_rx_count;
        if (panel_rx_count < MAX_PANEL_LOG) {
            panel_rx_log[panel_rx_count++] = b;
        }
        switch (rx_parse_state) {
        case 0: /* IDLE */
            if (b == 0x10) {
                rx_cur_start = cur_idx;
                rx_parse_state = 1;
            }
            break;
        case 1: /* DLE */
            if (b == 0x02) {
                rx_body_len = 0;
                rx_bcc = 0;
                rx_parse_state = 2;
            } else if (b == 0x06 || b == 0x15) {
                if (panel_rx_frame_count < MAX_PANEL_RX_FRAMES) {
                    panel_rx_frames[panel_rx_frame_count].tmu = now;
                    panel_rx_frames[panel_rx_frame_count].start = rx_cur_start;
                    panel_rx_frames[panel_rx_frame_count].end = (uint16_t)panel_rx_count;
                    panel_rx_frames[panel_rx_frame_count].kind = 2;
                    panel_rx_frame_count++;
                }
                if (b == 0x06) {
                    hs_got_ack = 1;
                    hs_log_event(now, HS_RX_ACK, 0x06, 0, 0, 0);
                } else {
                    hs_got_nak = 1;
                    hs_log_event(now, HS_RX_NAK, 0x15, 0, 0, 0);
                }
                rx_parse_state = 0;
            } else if (b != 0x10) {
                rx_parse_state = 0;
            } else {
                rx_cur_start = cur_idx;
            }
            break;
        case 2: /* IN_FRAME */
            rx_bcc ^= b;
            if (b == 0x10) {
                rx_parse_state = 3;
            } else if (rx_body_len < sizeof(rx_body)) {
                rx_body[rx_body_len++] = b;
            }
            break;
        case 3: /* IN_FRAME_DLE */
            rx_bcc ^= b;
            if (b == 0x10) {
                if (rx_body_len < sizeof(rx_body)) {
                    rx_body[rx_body_len++] = 0x10;
                }
                rx_parse_state = 2;
            } else if (b == 0x03) {
                rx_parse_state = 4;
            } else {
                rx_parse_state = 0;
            }
            break;
        case 4: /* WAIT_BCC */
            if (panel_rx_frame_count < MAX_PANEL_RX_FRAMES) {
                panel_rx_frames[panel_rx_frame_count].tmu = now;
                panel_rx_frames[panel_rx_frame_count].start = rx_cur_start;
                panel_rx_frames[panel_rx_frame_count].end = (uint16_t)panel_rx_count;
                panel_rx_frames[panel_rx_frame_count].kind = 1;
                panel_rx_frame_count++;
            }
            if (b == rx_bcc) {
                panel_send_ack_code(0x06);
                if (rx_body_len > 0) {
                    hs_last_cmd = rx_body[0];
                }
                hs_log_event(now, HS_RX_FRAME, hs_last_cmd, rx_body_len,
                             rx_body, rx_body_len);
            } else {
                panel_send_ack_code(0x15);
                hs_log_event(now, HS_RX_BAD_BCC, b, rx_bcc, 0, 0);
            }
            rx_parse_state = 0;
            break;
        }
    }
}

static void scif3_drain_rx(uint32_t timeout_ms)
{
    uint32_t start = TMU_TCNT0;
    uint32_t ticks = timeout_ms * 2625;
    while ((start - TMU_TCNT0) < ticks) {
        scif3_step_rx();
    }
}

static int panel_send_cmd(const uint8_t *body, uint32_t len, uint8_t wait_cmd)
{
    uint8_t acked = 0;

    for (uint8_t attempt = 0; attempt < 2; attempt++) {
        hs_got_ack = 0;
        hs_got_nak = 0;
        if (wait_cmd) {
            hs_last_cmd = 0;
        }
        hs_log_event(TMU_TCNT0, HS_TX, body[0], attempt, body, (uint8_t)len);
        if (panel_send_frame(body, len) < 0) {
            hs_log_event(TMU_TCNT0, HS_STOP_NO_ACK, body[0], attempt, 0, 0);
            return -1;
        }

        uint32_t start = TMU_TCNT0;
        uint32_t ack_ticks = 60 * 2625; /* 60 ms ACK timeout (8i) */
        while (!hs_got_ack && !hs_got_nak && (start - TMU_TCNT0) < ack_ticks) {
            scif3_step_rx();
        }

        if (hs_got_ack) {
            acked = 1;
            break;
        }
        if (attempt == 0) {
            scif3_drain_rx(50); /* 50 ms retry pause while still servicing RX */
        }
    }

    if (!acked) {
        hs_log_event(TMU_TCNT0, HS_STOP_NO_ACK, body[0], 0, 0, 0);
        return -1;
    }

    if (wait_cmd) {
        uint32_t start = TMU_TCNT0;
        uint32_t wait_ticks = 500 * 2625; /* 500 ms reply wait (panelctl) */
        while (hs_last_cmd != wait_cmd && (start - TMU_TCNT0) < wait_ticks) {
            scif3_step_rx();
        }
        if (hs_last_cmd != wait_cmd) {
            hs_log_event(TMU_TCNT0, HS_STOP_NO_REPLY, wait_cmd, hs_last_cmd, 0, 0);
            return -1;
        }
    }
    return 0;
}

static void panel_init_sequence(void)
{
    static const uint8_t f_info[] = { 0x23 };
    static const uint8_t f_link[] = { 0x25 };
    static const uint8_t f_keep[] = { 0x71 };
    static const uint8_t f_disp[] = { 0x42, 0x31, 0x31, 0x31, 0x09, 0x31 };
    static const uint8_t f_bl[]   = { 0x43, 0x31, 0x16, 0x10, 0x10, 0x10, 0x10 };

    /* Drain any leftover or unsolicited panel frames before probing. */
    scif3_drain_rx(100);

    if (panel_send_cmd(f_info, sizeof(f_info), 0x24) < 0) return;
    if (panel_send_cmd(f_link, sizeof(f_link), 0x70) < 0) return;
    if (panel_send_cmd(f_keep, sizeof(f_keep), 0x71) < 0) return;
    if (panel_send_cmd(f_disp, sizeof(f_disp), 0x42) < 0) return;
    (void)panel_send_cmd(f_bl, sizeof(f_bl), 0x43);
}

/* =========================================================================
 * 7. Rendering boot screen (white background, border, glyphs)
 * ========================================================================= */
static const uint8_t glyph_q[8] = { 0x00, 0x00, 0x3A, 0x46, 0x42, 0x3E, 0x02, 0x07 };
static const uint8_t glyph_y[8] = { 0x00, 0x00, 0x42, 0x42, 0x24, 0x18, 0x10, 0x20 };
static const uint8_t glyph_7[8] = { 0x7E, 0x04, 0x08, 0x10, 0x20, 0x20, 0x20, 0x00 };
static const uint8_t glyph_dash[8] = { 0x00, 0x00, 0x00, 0x7E, 0x7E, 0x00, 0x00, 0x00 };
static const uint8_t glyph_b[8] = { 0x40, 0x40, 0x5C, 0x62, 0x42, 0x62, 0x5C, 0x00 };
static const uint8_t glyph_o[8] = { 0x00, 0x00, 0x3C, 0x42, 0x42, 0x42, 0x3C, 0x00 };
static const uint8_t glyph_t[8] = { 0x10, 0x10, 0x7C, 0x10, 0x10, 0x10, 0x0E, 0x00 };

static void draw_glyph(uint16_t *fb, int x0, int y0, const uint8_t *glyph, int scale, uint16_t color)
{
    for (int r = 0; r < 8; r++) {
        uint8_t row = glyph[r];
        for (int c = 0; c < 8; c++) {
            if (row & (0x80 >> c)) {
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) {
                        int x = x0 + c * scale + dx;
                        int y = y0 + r * scale + dy;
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
    uint16_t *fb = (uint16_t *)FB_ADDR_P2;

    for (int i = 0; i < FB_WIDTH * FB_HEIGHT; i++) {
        fb[i] = 0xFFFF; /* White RGB565 */
    }

    int bx0 = 120, by0 = 140, bw = 560, bh = 180;
    for (int y = by0; y < by0 + bh; y++) {
        for (int x = bx0; x < bx0 + bw; x++) {
            fb[y * FB_WIDTH + x] = 0x0012;
        }
    }

    int ix0 = 130, iy0 = 150, iw = 540, ih = 160;
    for (int y = iy0; y < iy0 + ih; y++) {
        for (int x = ix0; x < ix0 + iw; x++) {
            fb[y * FB_WIDTH + x] = 0x0841;
        }
    }

    int scale = 5;
    int step = 48;
    int tx = 210;
    int ty = 190;
    uint16_t white = 0xFFFF;
    uint16_t cyan = 0x07FF;

    draw_glyph(fb, tx + 0 * step, ty, glyph_q, scale, white);
    draw_glyph(fb, tx + 1 * step, ty, glyph_y, scale, white);
    draw_glyph(fb, tx + 2 * step, ty, glyph_7, scale, cyan);
    draw_glyph(fb, tx + 3 * step, ty, glyph_dash, scale, cyan);
    draw_glyph(fb, tx + 4 * step, ty, glyph_b, scale, white);
    draw_glyph(fb, tx + 5 * step, ty, glyph_o, scale, white);
    draw_glyph(fb, tx + 6 * step, ty, glyph_o, scale, white);
    draw_glyph(fb, tx + 7 * step, ty, glyph_t, scale, white);
}

/* =========================================================================
 * 8. Diagnostic markers write (LBA 0x810..0x814)
 * ========================================================================= */
static uint8_t sector_buf[512];

static void build_marker_0x810(uint8_t *dst, uint32_t stage, uint32_t status)
{
    for (int i = 0; i < 512; i++) dst[i] = 0;
    dst[0] = 'Q'; dst[1] = 'Y'; dst[2] = '7'; dst[3] = 'B';
    dst[4] = 'O'; dst[5] = 'O'; dst[6] = 'T'; dst[7] = '1';

    *(uint32_t *)(dst + 0x08) = stage;
    *(uint32_t *)(dst + 0x0C) = status;
    *(uint32_t *)(dst + 0x10) = TMU_TCNT0;
}

static void write_marker_0x810(uint32_t stage, uint32_t status)
{
    build_marker_0x810(sector_buf, stage, status);
    sdhi_write_sector(0x810, sector_buf);
}

static void build_marker_0x811(uint8_t *dst)
{
    for (int i = 0; i < 512; i++) dst[i] = 0;
    dst[0] = 'Q'; dst[1] = 'Y'; dst[2] = '7'; dst[3] = 'C';
    dst[4] = 'P'; dst[5] = 'U'; dst[6] = 'S'; dst[7] = 'T';

    *(uint32_t *)(dst + 0x08) = saved_regs.sr;
    *(uint32_t *)(dst + 0x0C) = saved_regs.pr;
    *(uint32_t *)(dst + 0x10) = saved_regs.vbr;
    *(uint32_t *)(dst + 0x14) = saved_regs.r15;
    *(uint32_t *)(dst + 0x18) = entry_ccr;
    *(uint32_t *)(dst + 0x1C) = MMUCR_REG;
    *(uint32_t *)(dst + 0x20) = PVR_REG;
    *(uint32_t *)(dst + 0x24) = PRR_REG;
    *(uint32_t *)(dst + 0x80) = CVR_REG;
    *(uint32_t *)(dst + 0x84) = entry_ccr;
    *(uint32_t *)(dst + 0x88) = final_ccr;

    /* TMU and CPG FRQCR register values at entry */
    *(uint32_t *)(dst + 0x28) = entry_tstr;
    *(uint32_t *)(dst + 0x2C) = entry_tcr0;
    *(uint32_t *)(dst + 0x30) = entry_tcor0;
    *(uint32_t *)(dst + 0x34) = entry_tcnt0;
    *(uint32_t *)(dst + 0x38) = entry_frqcr_cpg;
    *(uint32_t *)(dst + 0x3C) = entry_frqcr_sh;

    /* Entry registers R0..R14 */
    uint32_t *registers = (uint32_t *)(dst + 0x40);
    volatile uint32_t *src = (volatile uint32_t *)&saved_regs;
    for (int i = 0; i < 15; i++) {
        registers[i] = src[i];
    }
}

static void write_marker_0x812(void)
{
    for (int i = 0; i < 512; i++) sector_buf[i] = 0;
    sector_buf[0] = 'Q'; sector_buf[1] = 'Y'; sector_buf[2] = '7'; sector_buf[3] = 'P';
    sector_buf[4] = 'A'; sector_buf[5] = 'N'; sector_buf[6] = 'E'; sector_buf[7] = 'L';

    *(uint32_t *)(sector_buf + 0x08) = panel_rx_count;
    *(uint32_t *)(sector_buf + 0x0C) = panel_tx_wire_count;

    /* Save first 220 bytes of transmission (TX wire) */
    uint32_t copy_tx = panel_tx_wire_count;
    if (copy_tx > 220) copy_tx = 220;
    for (uint32_t i = 0; i < copy_tx; i++) {
        sector_buf[0x10 + i] = panel_tx_wire_log[i];
    }

    /* Save first 220 bytes of reception (RX wire) */
    uint32_t copy_rx = panel_rx_count;
    if (copy_rx > 220) copy_rx = 220;
    for (uint32_t i = 0; i < copy_rx; i++) {
        sector_buf[0xF0 + i] = panel_rx_log[i];
    }

    sdhi_write_sector(0x812, sector_buf);
}

static void build_marker_0x813(uint8_t *dst)
{
    for (int i = 0; i < 512; i++) {
        dst[i] = 0;
    }
    dst[0] = 'Q'; dst[1] = 'Y'; dst[2] = '7';
    dst[3] = 'H'; dst[4] = 'W'; dst[5] = 'S';
    dst[6] = 'T'; dst[7] = '1';
    *(uint32_t *)(dst + 0x08) = 18;
    *(uint32_t *)(dst + 0x0c) = 39;
    *(uint32_t *)(dst + 0x10) = 3;
    for (int i = 0; i < 18; i++) {
        *(uint32_t *)(dst + 0x20 + i * 4) = du_entry[i];
    }
    for (int i = 0; i < 8; i++) {
        *(uint32_t *)(dst + 0x68 + i * 4) = dmac_entry[i];
    }
    for (int i = 0; i < 16; i++) {
        *(uint32_t *)(dst + 0x88 + i * 4) = intc_entry[i];
    }
}

static void write_marker_0x814(void)
{
    uint32_t wdtcnt_before = WDT_WDTCNT;
    uint32_t wdtbcnt_before = WDT_WDTBCNT;
    uint32_t tcnt_before = TMU_TCNT0;

    delay_ms(100);

    uint32_t wdtcnt_after = WDT_WDTCNT;
    uint32_t wdtbcnt_after = WDT_WDTBCNT;
    uint32_t tcnt_after = TMU_TCNT0;

    for (int i = 0; i < 512; i++) {
        sector_buf[i] = 0;
    }
    sector_buf[0] = 'Q'; sector_buf[1] = 'Y'; sector_buf[2] = '7';
    sector_buf[3] = 'W'; sector_buf[4] = 'D'; sector_buf[5] = 'T';
    sector_buf[6] = '0'; sector_buf[7] = '1';
    *(uint32_t *)(sector_buf + 0x08) = wdtcnt_before;
    *(uint32_t *)(sector_buf + 0x0c) = wdtcnt_after;
    *(uint32_t *)(sector_buf + 0x10) = wdtbcnt_before;
    *(uint32_t *)(sector_buf + 0x14) = wdtbcnt_after;
    *(uint32_t *)(sector_buf + 0x18) = tcnt_before;
    *(uint32_t *)(sector_buf + 0x1c) = tcnt_after;
    *(uint32_t *)(sector_buf + 0x20) = WDT_WTCSR;
    *(uint32_t *)(sector_buf + 0x24) = TMU0_CLOCK_HZ;
    *(uint32_t *)(sector_buf + 0x28) = WDT_FEED_COUNT & 0x00FFFFFF;
    *(uint32_t *)(sector_buf + 0x2c) = WDT_FEED_BASE & 0x00FFFFFF;
    sdhi_write_sector(0x814, sector_buf);
}

/* Register snapshot marker occupies LBAs 0x815..0x817. */
#define QY7_REG_MARKER_BYTES 1536
#define QY7_REG_MARKER_HEADER 32
static uint8_t reg_marker[QY7_REG_MARKER_BYTES];
static uint32_t reg_marker_count;

static void marker_put32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16);
    dst[3] = (uint8_t)(value >> 24);
}

static void capture_reg32(uint32_t address)
{
    uint32_t value = *(volatile uint32_t *)address;
    uint32_t offset = QY7_REG_MARKER_HEADER + reg_marker_count * 8;

    marker_put32(reg_marker + offset, address);
    marker_put32(reg_marker + offset + 4, value);
    reg_marker_count++;
}

static void capture_reg16(uint32_t address)
{
    uint32_t value = *(volatile uint16_t *)address;
    uint32_t offset = QY7_REG_MARKER_HEADER + reg_marker_count * 8;

    marker_put32(reg_marker + offset, address);
    marker_put32(reg_marker + offset + 4, value);
    reg_marker_count++;
}

static void capture_marker_value(uint32_t address, uint32_t value)
{
    uint32_t offset = QY7_REG_MARKER_HEADER + reg_marker_count * 8;

    if (offset + 8 > QY7_REG_MARKER_BYTES) {
        return;
    }
    marker_put32(reg_marker + offset, address);
    marker_put32(reg_marker + offset + 4, value);
    reg_marker_count++;
}

static void capture_qy7_registers(void)
{
    uint32_t address;

    for (uint32_t i = 0; i < QY7_REG_MARKER_BYTES; i++) {
        reg_marker[i] = 0;
    }
    reg_marker_count = 0;

    for (address = 0xFFF80000; address <= 0xFFF8007C; address += 4) {
        capture_reg32(address);
    }
    for (address = 0xFFF80090; address <= 0xFFF80098; address += 4) {
        capture_reg32(address);
    }
    for (uint32_t plane = 1; plane <= 4; plane++) {
        uint32_t base = 0xFFF80000 + plane * 0x100;
        for (address = base; address <= base + 0x3C; address += 4) {
            capture_reg32(address);
        }
    }
    capture_reg32(0xFFF813FC);
    capture_reg32(0xFFF90000); /* DU0 ESCR02: Du0escr */
    capture_reg32(0xFFF90004); /* DU0 OTAR02 */
    capture_reg32(0xFFFB1000); /* DU1 ESCR13 */
    capture_reg32(0xFFFB1004); /* DU1 OTAR13 */
    capture_reg32(0xFFF91000); /* DORCR */
    capture_reg32(0xFFF91004); /* DPTSR */
    capture_reg32(0xFFF91008); /* DAPTSR */
    for (address = 0xFFC80000; address <= 0xFFC8003C; address += 4) {
        capture_reg32(address);
    }
    static const uint8_t rose_offsets[] = { 0x00, 0x02, 0x04, 0x06, 0x08, 0x12 };
    for (uint32_t i = 0;
         i < sizeof(rose_offsets) / sizeof(rose_offsets[0]); i++) {
        capture_reg16(0xB9400000 + rose_offsets[i]);
    }
    for (address = 0xFFFC0000; address <= 0xFFFC0030; address += 4) {
        capture_reg32(address);
    }
    for (uint32_t bank = 0; bank < 4; bank++) {
        uint32_t base = 0xFFC40000 + bank * 0x1000;
        for (address = base; address <= base + 0x28; address += 4) {
            capture_reg32(address);
        }
    }
    capture_marker_value(0xFFFFFFFE, usbphy_poll_status);
    capture_marker_value(0xFFFFFFFC, usbphy_poll_ticks);

    reg_marker[0] = 'Q'; reg_marker[1] = 'Y'; reg_marker[2] = '7';
    reg_marker[3] = 'R'; reg_marker[4] = 'E'; reg_marker[5] = 'G';
    reg_marker[6] = '0'; reg_marker[7] = '1';
    marker_put32(reg_marker + 8, 1);
    marker_put32(reg_marker + 12, reg_marker_count);
    marker_put32(reg_marker + 16, du_mstpcr3_before);
    marker_put32(reg_marker + 20, du_mstpcr3_after);
    marker_put32(reg_marker + 24, 8);
    marker_put32(reg_marker + 28, QY7_REG_MARKER_HEADER);
}

static void print_qy7_register_snapshot(void)
{
    scif6_puts("[REG] QY7 register snapshot begin\n");
    for (uint32_t i = 0; i < reg_marker_count; i++) {
        uint32_t offset = QY7_REG_MARKER_HEADER + i * 8;
        uint32_t address = (uint32_t)reg_marker[offset]
                         | (uint32_t)reg_marker[offset + 1] << 8
                         | (uint32_t)reg_marker[offset + 2] << 16
                         | (uint32_t)reg_marker[offset + 3] << 24;
        uint32_t value = (uint32_t)reg_marker[offset + 4]
                       | (uint32_t)reg_marker[offset + 5] << 8
                       | (uint32_t)reg_marker[offset + 6] << 16
                       | (uint32_t)reg_marker[offset + 7] << 24;

        scif6_puts("[REG] ");
        scif6_puthex32(address); scif6_puts("=");
        scif6_puthex32(value); scif6_puts("\n");
    }
    scif6_puts("[REG] QY7 register snapshot count=");
    scif6_puthex32(reg_marker_count);
    scif6_puts(" held in RAM\n");
}

static void write_qy7_register_snapshot(void)
{
    for (uint32_t sector = 0; sector < 3; sector++) {
        for (uint32_t i = 0; i < 512; i++) {
            sector_buf[i] = reg_marker[sector * 512 + i];
        }
        sdhi_write_sector(0x815 + sector, sector_buf);
    }
    scif6_puts("[REG] QY7 register snapshot count=");
    scif6_puthex32(reg_marker_count);
    scif6_puts(" written to 0x815..0x817\n");
}

/* =========================================================================
 * 9. Main entry point c_main()
 * ========================================================================= */
void c_main(void)
{
    /* Access CCR and invalidate I-cache through the uncached P2 alias. */
    ((void (*)(void))((uintptr_t)prepare_kernel_cache | 0x20000000))();
    snapshot_entry_hardware();

    /* Stop only HPB-DMAC channels reported active in the entry snapshot. */
    volatile uint32_t *hpb_chan = (volatile uint32_t *)0xFFC08000;
    for (int i = 0; i < 39; i++) {
        uint32_t active = i < 32 ? dmac_entry[0] : dmac_entry[1];
        uint32_t bit = i < 32 ? (uint32_t)1 << i : (uint32_t)1 << (i - 32);

        if (active & bit) {
            hpb_chan[(i * 0x40 + 0x30) / 4] = 1;
        }
    }

    /* Snapshot TMU0 and CPG FRQCR registers before reconfiguration. */
    entry_tstr = TMU_TSTR;
    entry_tcr0 = TMU_TCR0;
    entry_tcor0 = TMU_TCOR0;
    entry_tcnt0 = TMU_TCNT0;
    entry_frqcr_cpg = CPG_FRQCR;
    entry_frqcr_sh = SH_FRQCR;

    /* 3. Initialize TMU0 timer */
    tmu_init();
    loader_tmu_start = TMU_TCNT0;

    /* Run CCR access and I-cache invalidation from the uncached P2 alias. */
    ((void (*)(void))((uintptr_t)prepare_kernel_cache | 0x20000000))();

    /* Stage entry markers in RAM at their original pre-display capture point. */
    build_marker_0x810(marker_810_stage1, 1, 0x1111);
    build_marker_0x811(marker_811_entry);
    build_marker_0x813(marker_813_entry);

    /* Enable DU clock and capture entry state without console or SD writes. */
    predu_platform_init();
    capture_qy7_registers();

    /* Bring up display hardware before console output and card diagnostics. */
    delay_ms(200);
    du_init();
    draw_boot_screen();
    delay_ms(500);
    scif3_init();
    panel_init_sequence();

    /* Defer serial output until the first graphics and panel setup complete. */
    scif6_puts("\n\n========================================\n");
    scif6_puts("   qy7-loader: Clarion QY7 Bootloader  \n");
    scif6_puts("   SH-4A Platform                       \n");
    scif6_puts("========================================\n");

    scif6_puts("CPU Entry SR:    "); scif6_puthex32(saved_regs.sr); scif6_puts("\n");
    scif6_puts("CPU Entry SP:    "); scif6_puthex32(saved_regs.r15); scif6_puts("\n");
    scif6_puts("CPU Entry VBR:   "); scif6_puthex32(saved_regs.vbr); scif6_puts("\n");
    scif6_puts("CPU CCR entry:   "); scif6_puthex32(entry_ccr); scif6_puts("\n");
    scif6_puts("CPU CCR after:   "); scif6_puthex32(final_ccr); scif6_puts("\n");
    scif6_puts("CPU MMUCR:       "); scif6_puthex32(MMUCR_REG); scif6_puts("\n");
    scif6_puts("CPU PVR:         "); scif6_puthex32(PVR_REG); scif6_puts("\n");
    scif6_puts("CPU PRR:         "); scif6_puthex32(PRR_REG); scif6_puts("\n");
    scif6_puts("TMU TSTR/TCR0:   "); scif6_puthex32((entry_tstr << 16) | entry_tcr0); scif6_puts("\n");
    scif6_puts("CPG FRQCR (P4):  "); scif6_puthex32(entry_frqcr_cpg); scif6_puts("\n");

    scif6_puts("[TIMING] DU_INIT elapsed_tmu_ticks=");
    scif6_puthex32(tmu_elapsed_ticks(tmu_at_du_init));
    scif6_puts(" raw_tcnt="); scif6_puthex32(tmu_at_du_init); scif6_puts("\n");
    scif6_puts("[TIMING] DPPR_ENABLE elapsed_tmu_ticks=");
    scif6_puthex32(tmu_elapsed_ticks(tmu_at_dppr_enable));
    scif6_puts(" raw_tcnt="); scif6_puthex32(tmu_at_dppr_enable); scif6_puts("\n");
    scif6_puts("[TIMING] PANEL_FIRST_FRAME elapsed_tmu_ticks=");
    scif6_puthex32(tmu_elapsed_ticks(tmu_at_first_panel_frame));
    scif6_puts(" raw_tcnt="); scif6_puthex32(tmu_at_first_panel_frame); scif6_puts("\n");

    scif6_puts("[VIDEO] MSTPCR3 before: ");
    scif6_puthex32(du_mstpcr3_before); scif6_puts("\n");
    scif6_puts("[VIDEO] MSTPCR3 after:  ");
    scif6_puthex32(du_mstpcr3_after); scif6_puts("\n");
    scif6_puts("[VIDEO] ESCR02 after du_init: ");
    scif6_puthex32(escr02_after_du_init); scif6_puts("\n");
    scif6_puts("[VIDEO] BPOR (0xFFF80098): ");
    scif6_puthex32(DU_REG(0x00098)); scif6_puts("\n");
    for (uint32_t off = 0x0100; off <= 0x013C; off += 4) {
        scif6_puts("[VIDEO] ");
        scif6_puthex32(0xFFF80000 + off);
        scif6_puts(": ");
        scif6_puthex32(DU_REG(off));
        scif6_puts("\n");
    }
    print_qy7_register_snapshot();

    scif6_puts("[VIDEO] Screen and SCIF3 panel initialized.\n");
    if (!usbphy_ready) {
        scif6_puts("[USBPHY] ready poll timed out; status=");
        scif6_puthex32(usbphy_poll_status);
        scif6_puts(" TMU ticks=");
        scif6_puthex32(usbphy_poll_ticks);
        scif6_puts("; continuing\n");
    }
    scif6_puts("[SDHI] Writing stage-1 hardware markers...\n");
    sdhi_write_sector(0x810, marker_810_stage1);
    sdhi_write_sector(0x811, marker_811_entry);
    sdhi_write_sector(0x813, marker_813_entry);
    write_qy7_register_snapshot();
    scif6_puts("[SDHI] Stage-1 markers written.\n");

    scif6_puts("[PANEL] Frames sent. Wire TX bytes: ");
    scif6_puthex32(panel_tx_wire_count);
    scif6_puts(", RX bytes: ");
    scif6_puthex32(panel_rx_count);
    scif6_puts("\n");

    /* Print transmitted bytes to console */
    scif6_puts("[PANEL] TX wire dump: ");
    for (uint32_t i = 0; i < panel_tx_wire_count; i++) {
        scif6_puthex8(panel_tx_wire_log[i]);
        scif6_putc(' ');
    }
    scif6_puts("\n");

    /* Print received bytes and RX frame timings to console */
    scif6_puts("[PANEL] RX wire dump: ");
    for (uint32_t i = 0; i < panel_rx_count; i++) {
        scif6_puthex8(panel_rx_log[i]);
        scif6_putc(' ');
    }
    scif6_puts("\n");

    if (has_first_rx_byte) {
        scif6_puts("[TIMING] PANEL_FIRST_RX_BYTE elapsed_tmu_ticks=");
        scif6_puthex32(tmu_elapsed_ticks(tmu_at_first_rx_byte));
        scif6_puts(" raw_tcnt="); scif6_puthex32(tmu_at_first_rx_byte); scif6_puts("\n");
    } else {
        scif6_puts("[TIMING] PANEL_FIRST_RX_BYTE none\n");
    }

    for (uint32_t i = 0; i < panel_rx_frame_count; i++) {
        scif6_puts("[PANEL] RX frame ");
        scif6_puthex8((uint8_t)i);
        scif6_puts(" elapsed_tmu_ticks=");
        scif6_puthex32(tmu_elapsed_ticks(panel_rx_frames[i].tmu));
        scif6_puts(" bytes=");
        for (uint16_t j = panel_rx_frames[i].start;
             j < panel_rx_frames[i].end && j < MAX_PANEL_LOG; j++) {
            scif6_puthex8(panel_rx_log[j]);
            scif6_putc(' ');
        }
        scif6_puts("\n");
    }

    for (uint32_t i = 0; i < panel_hs_count; i++) {
        struct panel_hs_event *ev = &panel_hs_events[i];
        scif6_puts("[PANEL] HS ticks=");
        scif6_puthex32(tmu_elapsed_ticks(ev->tmu));
        switch (ev->type) {
        case HS_TX:
            scif6_puts(" TX cmd=");
            scif6_puthex8(ev->cmd);
            scif6_puts(" retry=");
            scif6_puthex8(ev->arg);
            break;
        case HS_RX_ACK:
            scif6_puts(" RX 10 06 (ACK)");
            break;
        case HS_RX_NAK:
            scif6_puts(" RX 10 15 (NAK)");
            break;
        case HS_RX_FRAME:
            scif6_puts(" RX frame cmd=");
            scif6_puthex8(ev->cmd);
            scif6_puts(" len=");
            scif6_puthex8(ev->arg);
            scif6_puts(" -> TX 10 06");
            break;
        case HS_RX_BAD_BCC:
            scif6_puts(" RX bad_bcc=");
            scif6_puthex8(ev->cmd);
            scif6_puts(" exp=");
            scif6_puthex8(ev->arg);
            scif6_puts(" -> TX 10 15");
            break;
        case HS_STOP_NO_ACK:
            scif6_puts(" STOP: no ACK for cmd=");
            scif6_puthex8(ev->cmd);
            break;
        case HS_STOP_NO_REPLY:
            scif6_puts(" STOP: no reply wait_cmd=");
            scif6_puthex8(ev->cmd);
            scif6_puts(" last=");
            scif6_puthex8(ev->arg);
            break;
        }
        scif6_puts("\n");
    }

    /* 10. Write final markers: LBA 0x812 (panel log) and 0x810 (stage 2 DONE) */
    scif6_puts("[SDHI] Writing panel log (0x812) and final stage (0x810 stage 2)...\n");
    write_marker_0x812();
    write_marker_0x810(2, 0x2222);
    scif6_puts("[SDHI] Final markers written successfully.\n");

    scif6_puts("========================================\n");
    scif6_puts("   qy7-loader: All steps completed!     \n");
    scif6_puts("========================================\n\n");

    /* 11. Jump to Linux zImage (if present at 0x88010000) */
    scif6_puts("[BOOT] Checking for Linux zImage at 0x88010000...\n");
    volatile uint32_t *zimage_src = (volatile uint32_t *)0x88010000;
    if (zimage_src[0] == 0 || zimage_src[0] == 0xFFFFFFFF) {
        scif6_puts("[BOOT] No zImage payload attached. Halting.\n");
        while (1) {
            delay_ms(1000);
        }
    }

    scif6_puts("[BOOT] Relocating zImage (6 MiB) uncached to 0xA8800000...\n");
    wdt_enable();
    scif6_puts("[WDT] Enabled and fed; writing timing marker 0x814...\n");
    write_marker_0x814();
    volatile uint32_t *zimage_dst = (volatile uint32_t *)0xA8800000;
    volatile uint32_t *zimage_src_uncached = (volatile uint32_t *)0xA8010000;
    /* Copy 6 MiB through P2 uncached */
    for (uint32_t i = 0; i < (6 * 1024 * 1024 / 4); i++) {
        zimage_dst[i] = zimage_src_uncached[i];
    }

    scif6_puts("[BOOT] I-cache invalidated from P2. CCR after: ");
    scif6_puthex32(final_ccr);
    scif6_puts("\n");

    scif6_puts("[BOOT] zImage ready! Drawing pre-jump band (Band 0 Blue)...\n");
    /* Diagnostic Band 0 (Blue 0x001F) on P2 0xAE700000 (lines 0..39) */
    volatile uint16_t *fb = (volatile uint16_t *)0xAE700000;
    for (uint32_t i = 0; i < 40 * 800; i++) {
        fb[i] = 0x001F;
    }

    scif6_puts("[BOOT] Stopping TMU0 timer...\n");
    TMU_TSTR &= ~1;

    scif6_puts("[BOOT] Jumping to Linux zImage @ 0x88800000...\n\n");
    wdt_feed();

    /* Jump to zImage: use unbanked registers r8/r9 (r8..r15) because ldc changes RB bit */
    register uint32_t target_pc asm("r8") = 0x88800000;
    register uint32_t target_sr asm("r9") = 0x500000F0;
    asm volatile(
        "ldc %0, sr\n\t"
        "jmp @%1\n\t"
        "nop\n\t"
        :
        : "r" (target_sr), "r" (target_pc)
        : "memory"
    );

    /* Infinite loop if returned */
    while (1) {
        delay_ms(1000);
    }
}
