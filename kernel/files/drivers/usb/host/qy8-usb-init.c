// SPDX-License-Identifier: GPL-2.0
/* QY8 R8A7778 USB host setup, shared by the EHCI and OHCI platform drivers. */

#include <linux/bits.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>

#include "qy8-usb-init.h"

#define QY8_USBST_READY		GENMASK(31, 30)
#define QY8_USBST_TIMEOUT_US	1000000

#define QY8_USBCTL0		0x58
#define QY8_USBPCTRL1		0x04
#define QY8_USBST		0x08
#define QY8_USBEH0		0x0c
#define QY8_USBOH0		0x1c
#define QY8_HSQCTL1		0x24
#define QY8_HSQCTL2		0x28
#define QY8_GPIO4_INDT		0x0c

static DEFINE_MUTEX(qy8_usb_init_lock);
static bool qy8_usb_initialized;

static bool qy8_usb_host_node(struct device *dev)
{
	return dev->of_node &&
		(of_device_is_compatible(dev->of_node, "renesas,r8a7778-ehci") ||
		 of_device_is_compatible(dev->of_node, "renesas,r8a7778-ohci"));
}

int qy8_r8a7778_usb_host_init(struct device *dev)
{
	struct device_node *init_np, *ehci_np;
	void __iomem *phy, *mode, *hsq, *gpio4, *ehci;
	u32 gpio4_indt, hsqctl1, hsqctl2, status;
	int ret = 0;

	if (!qy8_usb_host_node(dev))
		return 0;

	mutex_lock(&qy8_usb_init_lock);
	if (qy8_usb_initialized)
		goto out_unlock;

	init_np = of_parse_phandle(dev->of_node, "renesas,usb-host-init", 0);
	if (!init_np) {
		dev_err(dev, "missing renesas,usb-host-init phandle\n");
		ret = -EINVAL;
		goto out_unlock;
	}

	ehci_np = of_parse_phandle(init_np, "ehci", 0);
	if (!ehci_np) {
		dev_err(dev, "USB setup node is missing the EHCI resource\n");
		ret = -EINVAL;
		goto out_put_init;
	}

	phy = of_iomap(init_np, 0);
	mode = of_iomap(init_np, 1);
	hsq = of_iomap(init_np, 2);
	gpio4 = of_iomap(init_np, 3);
	ehci = of_iomap(ehci_np, 0);
	if (!phy || !mode || !hsq || !gpio4 || !ehci) {
		dev_err(dev, "failed to map R8A7778 USB setup registers\n");
		ret = -ENOMEM;
		goto out_unmap;
	}

	/* Match the QY8652NB WinCE host initialization order. */
	writel(readl(phy + QY8_USBCTL0) | BIT(7), phy + QY8_USBCTL0);
	writel(0, mode);
	writel(BIT(0), phy + QY8_USBPCTRL1);
	writel(BIT(0) | BIT(1), phy + QY8_USBPCTRL1);

	gpio4_indt = readl(gpio4 + QY8_GPIO4_INDT);
	hsqctl1 = (gpio4_indt & BIT(9)) ? 0x41 : 0;
	hsqctl2 = (gpio4_indt & BIT(26)) ? 0x0f : 0x0d;
	writel(hsqctl1, hsq + QY8_HSQCTL1);
	writel(hsqctl2, hsq + QY8_HSQCTL2);

	ret = readl_poll_timeout(phy + QY8_USBST, status,
				 (status & QY8_USBST_READY) == QY8_USBST_READY,
				 10, QY8_USBST_TIMEOUT_US);
	if (ret) {
		dev_err(dev,
			"R8A7778 USB PHY timeout: USBST=%08x GPIO4_INDT=%08x "
			"HSQCTL1=%08x HSQCTL2=%08x\n",
			status, gpio4_indt, hsqctl1, hsqctl2);
		goto out_unmap;
	}

	writel(BIT(0) | BIT(1) | BIT(2), phy + QY8_USBPCTRL1);
	writel(0x00ff0040, ehci + 0x94);
	writel(1, ehci + 0x9c);
	writel(0, phy + QY8_USBEH0);
	writel(0, phy + QY8_USBOH0);
	qy8_usb_initialized = true;
	dev_info(dev,
		 "R8A7778 USB PHY and host setup complete: USBST=%08x GPIO4_INDT=%08x "
		 "HSQCTL1=%08x HSQCTL2=%08x\n",
		 status, gpio4_indt, hsqctl1, hsqctl2);

out_unmap:
	if (ehci)
		iounmap(ehci);
	if (gpio4)
		iounmap(gpio4);
	if (hsq)
		iounmap(hsq);
	if (mode)
		iounmap(mode);
	if (phy)
		iounmap(phy);
	of_node_put(ehci_np);
out_put_init:
	of_node_put(init_np);
out_unlock:
	mutex_unlock(&qy8_usb_init_lock);
	return ret;
}
