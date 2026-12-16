/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _COMPRESSED_DIAG_BANDS_H
#define _COMPRESSED_DIAG_BANDS_H

#ifdef CONFIG_CLARION_DIAG_BANDS
static inline void clarion_decomp_band(int band, unsigned short color)
{
	volatile unsigned short *fb = (volatile unsigned short *)0x10119400;
	unsigned long a;
	int i;

	for (i = band * 40 * 800; i < (band + 1) * 40 * 800; i++)
		fb[i] = color;
	for (a = (unsigned long)&fb[band * 40 * 800];
	     a < (unsigned long)&fb[(band + 1) * 40 * 800]; a += 32)
		asm volatile("mcr p15, 0, %0, c7, c10, 1" : : "r" (a) : "memory");
	asm volatile("dsb" : : : "memory");
}
#else
static inline void clarion_decomp_band(int band, unsigned short color) {}
#endif

#endif /* _COMPRESSED_DIAG_BANDS_H */
