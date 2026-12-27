/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __QY8_USB_INIT_H
#define __QY8_USB_INIT_H

struct device;

#ifdef CONFIG_USB_QY8_R8A7778_INIT
int qy8_r8a7778_usb_host_init(struct device *dev);
#else
static inline int qy8_r8a7778_usb_host_init(struct device *dev)
{
	(void)dev;
	return 0;
}
#endif

#endif /* __QY8_USB_INIT_H */
