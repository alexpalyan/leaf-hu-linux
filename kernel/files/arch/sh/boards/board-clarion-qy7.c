// SPDX-License-Identifier: GPL-2.0
/*
 * Clarion QY7 (QY7221NL / QY7201NE) board support.
 * Renesas SH-4A platform (Nissan Leaf ZE1).
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/serial.h>
#include <linux/serial_sci.h>
#include <linux/sh_timer.h>
#include <linux/sh_intc.h>
#include <linux/platform_data/simplefb.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/jiffies.h>
#include <linux/kernel_stat.h>
#include <linux/reboot.h>
#include <linux/sh_clk.h>
#include <linux/timer.h>
#include <linux/workqueue.h>
#include <asm/machvec.h>
#include <asm/platform_early.h>

/*
 * Interrupt Controller (INT2 at 0xFF804000)
 *
 * Vectors:
 *   TMU0: 0x400
 *   TMU1: 0x420
 *   TMU2: 0x440
 *   SCIF6: 0x980
 *
 * Mask registers (0xFF804040 set, 0xFF804044 clear):
 *   Bit 1: TMU group (index 31 - 1 = 30)
 *   Bit 14: SCIF group (index 31 - 14 = 17)
 */
enum {
	UNUSED = 0,
	TMU0, TMU1, TMU2,
	SCIF3, SCIF6,
	TMU_GROUP,
	SCIF_GROUP,
};

static struct intc_vect qy7_vectors[] __initdata = {
	INTC_VECT(TMU0, 0x400),
	INTC_VECT(TMU1, 0x420),
	INTC_VECT(TMU2, 0x440),
	INTC_VECT(SCIF3, 0x920),
	INTC_VECT(SCIF6, 0x980),
};

static struct intc_group qy7_groups[] __initdata = {
	INTC_GROUP(TMU_GROUP, TMU0, TMU1, TMU2),
	INTC_GROUP(SCIF_GROUP, SCIF3, SCIF6),
};

static struct intc_mask_reg qy7_mask_registers[] __initdata = {
	{ 0xff804040, 0xff804044, 32,
	  { [17] = SCIF_GROUP,
	    [30] = TMU_GROUP } },
};

static DECLARE_INTC_DESC(qy7_intc_desc, "qy7-int2", qy7_vectors,
			 qy7_groups, qy7_mask_registers, NULL, NULL);

/*
 * Group priorities, as written by the WinCE kernel at 0x8803E20C..0x8803E244.
 * The IPL sets only the first two registers, which leaves the SCIF groups
 * without a priority.
 */
static const u32 qy7_int2_priorities[] __initconst = {
	0x08020202, 0x02020012, 0x0000101c, 0x00000800, 0x16161600,
	0x141c1c00, 0x1c1c1c1c, 0x00141600, 0x00000006, 0x00000000,
};

void __init plat_irq_setup(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(qy7_int2_priorities); i++)
		__raw_writel(qy7_int2_priorities[i],
			     (void __iomem *)(0xff804000 + i * 4));

	register_intc_controller(&qy7_intc_desc);
}

/*
 * SCIF6 Console at 0xFFE46000
 *
 * The IPL does not use SCBRR on this port: it selects the external clock
 * (SCSCR.CKE1) through the baud rate generator with SCDL=12, SCCKS=0, which
 * gives 38400 baud. Linux keeps that clock path: "sck" is the generator
 * output, 7372800 / 12 Hz, and SCIx_SH4_SCIF_REGTYPE has no SCDL/SCCKS, so
 * the values set by the IPL stay in place.
 */
static struct clk scif6_sck_clk = {
	.rate		= 614400,
};

static struct clk_lookup scif6_sck_lookup =
	CLKDEV_ICK_ID("sck", "sh-sci.0", &scif6_sck_clk);

static struct plat_sci_port scif6_platform_data = {
	.type		= PORT_SCIF,
	.regtype	= SCIx_SH4_SCIF_REGTYPE,
	.scscr		= SCSCR_RE | SCSCR_TE | SCSCR_REIE,
	.flags		= UPF_BOOT_AUTOCONF,
};

/* SCIF3 drives the display micom at 9600 baud (ttySC1). */
static struct plat_sci_port scif3_platform_data = {
	.type		= PORT_SCIF,
	.regtype	= SCIx_SH4_SCIF_REGTYPE,
	.scscr		= SCSCR_RE | SCSCR_TE | SCSCR_REIE,
	.flags		= UPF_BOOT_AUTOCONF,
};

static struct clk scif3_fck_clk = {
	.rate		= 42000000,
};

static struct clk_lookup scif3_fck_lookup =
	CLKDEV_ICK_ID("fck", "sh-sci.1", &scif3_fck_clk);

static struct resource scif3_resources[] = {
	DEFINE_RES_MEM(0xffe43000, 0x100),
	DEFINE_RES_IRQ(evt2irq(0x920)),
};

static struct platform_device scif3_device = {
	.name		= "sh-sci",
	.id		= 1,
	.resource	= scif3_resources,
	.num_resources	= ARRAY_SIZE(scif3_resources),
	.dev		= {
		.platform_data	= &scif3_platform_data,
	},
};

static struct resource scif6_resources[] = {
	DEFINE_RES_MEM(0xffe46000, 0x100),
	DEFINE_RES_IRQ(evt2irq(0x980)),
};

static struct platform_device scif6_device = {
	.name		= "sh-sci",
	.id		= 0,
	.resource	= scif6_resources,
	.num_resources	= ARRAY_SIZE(scif6_resources),
	.dev		= {
		.platform_data	= &scif6_platform_data,
	},
};

/*
 * TMU Timer 0 at 0xFFD80000
 */
static struct sh_timer_config tmu0_platform_data = {
	.channels_mask = 7,
};

static struct resource tmu0_resources[] = {
	DEFINE_RES_MEM(0xffd80000, 0x30),
	DEFINE_RES_IRQ(evt2irq(0x400)),
	DEFINE_RES_IRQ(evt2irq(0x420)),
	DEFINE_RES_IRQ(evt2irq(0x440)),
};

static struct platform_device tmu0_device = {
	.name		= "sh-tmu",
	.id		= 0,
	.dev = {
		.platform_data	= &tmu0_platform_data,
	},
	.resource	= tmu0_resources,
	.num_resources	= ARRAY_SIZE(tmu0_resources),
};

/*
 * SimpleFB at 0x0E700000 (800x480 RGB565)
 */
static struct simplefb_platform_data qy7_simplefb_data = {
	.width		= 800,
	.height		= 480,
	.stride		= 800 * 2,
	.format		= "r5g6b5",
};

static struct resource qy7_simplefb_resources[] = {
	DEFINE_RES_MEM(0x0e700000, 800 * 480 * 2),
};

static struct platform_device qy7_simplefb_device = {
	.name		= "simple-framebuffer",
	.id		= -1,
	.dev = {
		.platform_data	= &qy7_simplefb_data,
	},
	.resource	= qy7_simplefb_resources,
	.num_resources	= ARRAY_SIZE(qy7_simplefb_resources),
};

static struct platform_device *qy7_early_devices[] __initdata = {
	&scif6_device,
	&scif3_device,
	&tmu0_device,
};

static struct platform_device *qy7_devices[] __initdata = {
	&scif6_device,
	&scif3_device,
	&qy7_simplefb_device,
};

void __init plat_early_device_setup(void)
{
	clk_add_alias("fck", "sh-tmu.0", "peripheral_clk", NULL);
	clk_add_alias("fck", "sh-sci.0", "peripheral_clk", NULL);
	sh_early_platform_add_devices(qy7_early_devices,
				      ARRAY_SIZE(qy7_early_devices));
}

/*
 * The SCIF6 interrupt has not been seen working on hardware yet. A periodic
 * call of its handler keeps the shell usable either way; the kernel runs with
 * noirqdebug because most of these calls find nothing to do.
 */
#define QY7_SCIF6_IRQ	evt2irq(0x980)
#define QY7_SCIF3_IRQ	evt2irq(0x920)

static struct timer_list qy7_scif6_poll_timer;
static unsigned long qy7_scif6_poll_calls;
static struct timer_list qy7_scif3_poll_timer;
static unsigned long qy7_scif3_poll_calls;

static void qy7_scif6_poll(struct timer_list *unused)
{
	unsigned long flags;

	if (irq_has_action(QY7_SCIF6_IRQ)) {
		local_irq_save(flags);
		qy7_scif6_poll_calls++;
		generic_handle_irq(QY7_SCIF6_IRQ);
		local_irq_restore(flags);
	}
	mod_timer(&qy7_scif6_poll_timer, jiffies + 1);
}

static void qy7_scif3_poll(struct timer_list *unused)
{
	unsigned long flags;

	if (irq_has_action(QY7_SCIF3_IRQ)) {
		local_irq_save(flags);
		qy7_scif3_poll_calls++;
		generic_handle_irq(QY7_SCIF3_IRQ);
		local_irq_restore(flags);
	}
	mod_timer(&qy7_scif3_poll_timer, jiffies + 1);
}

/* State for the boot log: one run has to answer as much as possible. */
static void qy7_diag_work_fn(struct work_struct *work);
static DECLARE_DELAYED_WORK(qy7_diag_work, qy7_diag_work_fn);

static void qy7_diag_work_fn(struct work_struct *work)
{
	static int runs;
	unsigned long total = kstat_irqs_usr(QY7_SCIF6_IRQ);

	pr_info("qy7-diag: INT2 pri %08x %08x %08x %08x %08x mask %08x\n",
		__raw_readl((void __iomem *)0xff804000),
		__raw_readl((void __iomem *)0xff804004),
		__raw_readl((void __iomem *)0xff804008),
		__raw_readl((void __iomem *)0xff80400c),
		__raw_readl((void __iomem *)0xff804010),
		__raw_readl((void __iomem *)0xff804040));
	pr_info("qy7-diag: SCIF6 SCSCR %04x SCFSR %04x SCLSR %04x SCFDR %04x\n",
		__raw_readw((void __iomem *)0xffe46008),
		__raw_readw((void __iomem *)0xffe46010),
		__raw_readw((void __iomem *)0xffe46024),
		__raw_readw((void __iomem *)0xffe4601c));
	pr_info("qy7-diag: SCIF6 irq %lu handler calls, %lu from poll, %lu real\n",
		total, qy7_scif6_poll_calls, total - qy7_scif6_poll_calls);
	pr_info("qy7-diag: MSTPCR3 %08x DSYSR %08x DSSR %08x DPPR %08x P1DSA0R %08x\n",
		__raw_readl((void __iomem *)0xffc8003c),
		__raw_readl((void __iomem *)0xfff80000),
		__raw_readl((void __iomem *)0xfff80004),
		__raw_readl((void __iomem *)0xfff80018),
		__raw_readl((void __iomem *)0xfff80120));
	pr_info("qy7-diag: fb first pixels %04x %04x\n",
		__raw_readw((void __iomem *)0xae700000),
		__raw_readw((void __iomem *)0xae700002));

	if (++runs < 3)
		schedule_delayed_work(&qy7_diag_work, 10 * HZ);
}

static int __init qy7_devices_setup(void)
{
	clk_register(&scif6_sck_clk);
	clkdev_add(&scif6_sck_lookup);
	clk_register(&scif3_fck_clk);
	clkdev_add(&scif3_fck_lookup);

	timer_setup(&qy7_scif6_poll_timer, qy7_scif6_poll, 0);
	mod_timer(&qy7_scif6_poll_timer, jiffies + 1);
	timer_setup(&qy7_scif3_poll_timer, qy7_scif3_poll, 0);
	mod_timer(&qy7_scif3_poll_timer, jiffies + 1);
	schedule_delayed_work(&qy7_diag_work, 3 * HZ);

	return platform_add_devices(qy7_devices, ARRAY_SIZE(qy7_devices));
}
arch_initcall(qy7_devices_setup);

static void qy7_power_off(void)
{
	pr_info("Clarion QY7: clearing power hold\n");
	__raw_writew(0, (void __iomem *)0xb9100000);
}

static int __init qy7_power_off_init(void)
{
	int ret = register_platform_power_off(qy7_power_off);

	if (!ret)
		pr_info("Clarion QY7: power-off handler registered\n");

	return ret;
}
arch_initcall(qy7_power_off_init);

static void __init qy7_setup(char **cmdline_p)
{
	pr_info("Clarion QY7 (SH-4A) board setup\n");
}

static struct sh_machine_vector mv_clarion_qy7 __initmv = {
	.mv_name	= "Clarion QY7",
	.mv_setup	= qy7_setup,
};
