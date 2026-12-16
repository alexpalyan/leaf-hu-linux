// SPDX-License-Identifier: GPL-2.0
/*
 * Clarion QY8 diagnostic framebuffer bands and initcall display.
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/font.h>
#include <linux/fb.h>
#include <linux/io.h>
#include <asm/early_ioremap.h>
#include <linux/diag-bands.h>

extern int num_registered_fb;

void __init clarion_diag_band_early(int band, u16 color)
{
	phys_addr_t pa = 0x10119400 + band * 40 * 1600;
	void __iomem *p = early_ioremap(pa, 40 * 1600);
	int i;

	if (!p)
		return;
	for (i = 0; i < 40 * 800; i++)
		writew(color, p + i * 2);
	early_iounmap(p, 40 * 1600);
}

void clarion_diag_band(int band, u16 color)
{
	phys_addr_t pa = 0x10119400 + band * 40 * 1600;
	void __iomem *p = ioremap(pa, 40 * 1600);
	int i;

	if (!p)
		return;
	for (i = 0; i < 40 * 800; i++)
		writew(color, p + i * 2);
	iounmap(p);
}

void clarion_diag_initcall(void *fn)
{
	static void __iomem *fb;
	static int idx;
	const struct font_desc *font = find_font("VGA8x16");
	char buf[101];
	int n, r, c;

	if (num_registered_fb || !font)
		return;
	if (!fb)
		fb = ioremap(0x10119400, 800 * 480 * 2);
	if (!fb)
		return;
	snprintf(buf, sizeof(buf), "%04d %ps", ++idx, fn);
	for (n = 0; n < 100; n++) {
		unsigned char ch = n < strlen(buf) ? buf[n] : ' ';
		const u8 *g = (const u8 *)font->data + ch * 16;

		for (r = 0; r < 16; r++)
			for (c = 0; c < 8; c++)
				writew((g[r] & (0x80 >> c)) ? 0x0000 : 0xFFFF,
				       fb + ((368 + r) * 800 + n * 8 + c) * 2);
	}
}
