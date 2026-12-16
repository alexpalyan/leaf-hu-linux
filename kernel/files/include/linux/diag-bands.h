/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_DIAG_BANDS_H
#define _LINUX_DIAG_BANDS_H

#include <linux/types.h>

#ifdef CONFIG_CLARION_DIAG_BANDS
void clarion_diag_band(int band, u16 color);
void clarion_diag_band_rows(unsigned int row, unsigned int rows, u16 color);
void clarion_diag_band_early(int band, u16 color);
void clarion_diag_initcall(void *fn);
#else
static inline void clarion_diag_band(int band, u16 color) {}
static inline void clarion_diag_band_rows(unsigned int row, unsigned int rows,
					  u16 color) {}
static inline void clarion_diag_band_early(int band, u16 color) {}
static inline void clarion_diag_initcall(void *fn) {}
#endif

#endif /* _LINUX_DIAG_BANDS_H */
