// SPDX-License-Identifier: GPL-2.0
/*
 * Clarion QY7 diagnostic framebuffer bands and initcall display.
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/font.h>
#include <linux/fb.h>
#include <linux/diag-bands.h>

extern int num_registered_fb;

void clarion_diag_band(int band, u16 color)
{
	clarion_diag_band_rows(band * 40, 40, color);
}

void clarion_diag_band_rows(unsigned int row, unsigned int rows, u16 color)
{
	volatile u16 *fb = (volatile u16 *)0xae700000 + row * 800;
	unsigned int i;

	for (i = 0; i < rows * 800; i++)
		fb[i] = color;
}

void __init clarion_diag_band_early(int band, u16 color)
{
	clarion_diag_band(band, color);
}

void clarion_diag_initcall(void *fn)
{
	static int idx;
	const struct font_desc *font = find_font("VGA8x16");
	char buf[101];
	int n, r, c;
	volatile u16 *fb = (volatile u16 *)0xae700000;

	if (num_registered_fb || !font)
		return;
	snprintf(buf, sizeof(buf), "%04d %ps", ++idx, fn);
	for (n = 0; n < 100; n++) {
		unsigned char ch = n < strlen(buf) ? buf[n] : ' ';
		const u8 *g = (const u8 *)font->data + ch * 16;

		for (r = 0; r < 16; r++) {
			for (c = 0; c < 8; c++) {
				fb[(368 + r) * 800 + n * 8 + c] =
					(g[r] & (0x80 >> c)) ? 0x0000 : 0xFFFF;
			}
		}
	}
}
