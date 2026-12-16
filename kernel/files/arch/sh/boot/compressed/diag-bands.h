/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _COMPRESSED_DIAG_BANDS_H
#define _COMPRESSED_DIAG_BANDS_H

#ifdef CONFIG_CLARION_DIAG_BANDS
static inline void clarion_decomp_band(int band, unsigned short color)
{
	volatile unsigned short *fb = (volatile unsigned short *)0xae700000;
	int i;

	for (i = band * 40 * 800; i < (band + 1) * 40 * 800; i++)
		fb[i] = color;
}
#else
static inline void clarion_decomp_band(int band, unsigned short color) {}
#endif

static inline void clarion_decomp_putc(char c)
{
	volatile unsigned short *scfsr = (volatile unsigned short *)0xffe46010;
	volatile unsigned char *scftdr = (volatile unsigned char *)0xffe4600c;
	while (!(*scfsr & 0x0020))
		;
	*scftdr = (unsigned char)c;
	*scfsr &= ~0x0020;
}

static inline void clarion_decomp_puts(const char *s)
{
	while (*s) {
		if (*s == '\n')
			clarion_decomp_putc('\r');
		clarion_decomp_putc(*s++);
	}
}

#endif /* _COMPRESSED_DIAG_BANDS_H */
