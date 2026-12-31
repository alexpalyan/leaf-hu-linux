// SPDX-License-Identifier: GPL-2.0-only
/* Clarion QY8 normal mailboxes, following the stock CAN.dll MMIO sequence. */
#include <linux/bitfield.h>
#include <linux/can/dev.h>
#include <linux/clk.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#include "qy8_rx_ids.h"

#define MB(i)		((i) * 16)
#define DLC		4
#define DATA		6
#define TX		63
#define MKIVLR1		0x428
#define MIER1		0x42c
#define MKIVLR0		0x438
#define MIER0		0x43c
#define MCTL(i)		(0x800 + (i))
#define READY		BIT(0)
#define MSGLOST		BIT(2)
#define RECREQ		BIT(6)
#define TRMREQ		BIT(7)
#define CTLR		0x840
#define RESET_MODE	0x100
#define HALT_MODE	0x200
#define STR		0x842
#define BCR		0x844
#define STOCK_BCR	0xf00412
#define CLKR		0x847
#define EIER		0x84c
#define EIFR		0x84d
#define RECR		0x84e
#define TECR		0x84f
#define ECSR		0x850
#define AFSR		0x856
#define TCR		0x858
#define IER		0x860
#define ISR		0x861
#define TX_IRQ		BIT(0)
#define RX_IRQ		BIT(1)
#define RX_ALT_IRQ	BIT(2)
#define RX_EVENTS	(RX_IRQ | RX_ALT_IRQ)
#define STOP_IRQS	(BIT(3) | BIT(5))
#define EMPTY_LIMIT	4096

static ushort rx_ids[32] = { 0x683, 0x6a8, 0x6ac, 0x747, 0x6d1 };
static unsigned int nr_ids = 5;
static struct kparam_array rx_param = {
	.max = ARRAY_SIZE(rx_ids),
	.num = &nr_ids,
	.ops = &param_ops_ushort,
	.elemsize = sizeof(rx_ids[0]),
	.elem = rx_ids,
};
module_param_cb(rx_ids, &qy8_rx_ops, &rx_param, 0644);
MODULE_PARM_DESC(rx_ids, "Exact standard CAN IDs for receive mailboxes 0-31");

struct qy8_can {
	struct can_priv can;
	u16 ids[ARRAY_SIZE(rx_ids)];
	unsigned int count;
	void __iomem *base;
	u32 bitrate;
	spinlock_t lock; /* Serializes the TX request and completion. */
	bool pending;
	bool irq_disabled;
	u32 irq04, irq08, irq20;
	u32 irq04_empty;
	unsigned int empty_run;
	bool irq_dumped;
};

static int qy8_mode(struct net_device *dev, u16 mode)
{
	struct qy8_can *priv = netdev_priv(dev);
	u16 status;
	int err;

	readw(priv->base + CTLR);
	writew(mode, priv->base + CTLR);
	err = readw_poll_timeout(priv->base + STR, status,
				 (status & 0x700) == mode, 10, 100000);
	if (err)
		netdev_err(dev, "mode %#x timed out (STR %#x)\n", mode, status);
	return err;
}

static void qy8_timing(void __iomem *base)
{
	/* Leave the adjacent clock selector untouched. */
	writew(STOCK_BCR >> 8, base + BCR);
	writeb(STOCK_BCR & 0xff, base + BCR + 2);
}

static int qy8_start(struct net_device *dev)
{
	struct qy8_can *priv = netdev_priv(dev);
	void __iomem *base = priv->base;
	int i, err;

	err = qy8_mode(dev, RESET_MODE);
	if (err)
		return err;

	writew(0, base + AFSR);
	for (i = 0; i < 64; i++) {
		writew(0, base + MB(i));
		writew(0, base + MB(i) + 2);
		writew(8, base + MB(i) + DLC);
		writeb(RECREQ, base + MCTL(i));
	}
	qy8_timing(base);
	err = qy8_mode(dev, HALT_MODE);
	if (err)
		return err;

	writeb((readb(base + TCR) & 0x20) | 7, base + TCR);
	writeb(0x08, base + EIER);
	err = qy8_mode(dev, 0);
	if (err)
		return err;

	/* Stock filter setup follows the controller memory tests. */
	err = qy8_mode(dev, HALT_MODE);
	if (err)
		return err;
	err = qy8_mode(dev, RESET_MODE);
	if (err)
		return err;

	writew(0, base + AFSR);
	writel(U32_MAX, base + MKIVLR0);
	writel(U32_MAX, base + MKIVLR1);
	for (i = 0; i < 64; i++) {
		int j;

		for (j = 0; j < 6; j += 2)
			writew(0, base + MB(i) + j);
		for (j = 6; j < 14; j++)
			writeb(0, base + MB(i) + j);
		writew(0, base + MB(i) + 14);
	}
	writel(0, base + MIER0);
	writel(0, base + MIER1);
	writeb(0x08, base + EIER);
	readb(base + IER);
	writeb(0x2f, base + IER);
	qy8_timing(base);
	err = qy8_mode(dev, 0);
	if (err)
		return err;

	for (i = 0; i < priv->count; i++) {
		writeb(readb(base + IER) | RX_IRQ, base + IER);
		writew(priv->ids[i] << 2, base + MB(i));
		writew(0, base + MB(i) + 2);
		writew(8, base + MB(i) + DLC);
		writeb(RECREQ, base + MCTL(i));
		writel(readl(base + MIER0) | BIT(i), base + MIER0);
	}
	return 0;
}

static void qy8_receive(struct net_device *dev, unsigned int index, u8 status)
{
	struct qy8_can *priv = netdev_priv(dev);
	void __iomem *mb = priv->base + MB(index);
	void __iomem *ctl = priv->base + MCTL(index);
	struct can_frame *cf;
	struct sk_buff *skb;
	u8 len;
	u16 id;
	int i;

	if (!(status & READY))
		return;

	if (status & MSGLOST) {
		writeb(readb(ctl) & ~MSGLOST, ctl);
		dev->stats.rx_over_errors++;
		dev->stats.rx_dropped++;
		dev->stats.rx_errors++;
	}

	readw(mb + DLC);
	len = can_cc_dlc2len(readw(mb + DLC) & 0xf);
	id = readw(mb) >> 2;
	skb = alloc_can_skb(dev, &cf);
	if (skb) {
		cf->can_id = id & CAN_SFF_MASK;
		cf->len = len;
		for (i = 0; i < len; i++)
			cf->data[i] = readb(mb + DATA + i);
		dev->stats.rx_packets++;
		dev->stats.rx_bytes += len;
	} else {
		dev->stats.rx_dropped++;
	}

	writeb(readb(ctl) & ~READY, ctl);
	readb(ctl);
	if (skb)
		netif_rx(skb);
}

static void qy8_irq_diag(struct net_device *dev, u8 isr, bool fatal)
{
	struct qy8_can *priv = netdev_priv(dev);
	void __iomem *base = priv->base;
	const char *level = fatal ? KERN_ERR : KERN_INFO;

	priv->irq04 += !!(isr & RX_ALT_IRQ);
	priv->irq08 += !!(isr & BIT(3));
	priv->irq20 += !!(isr & BIT(5));

	if (priv->irq_dumped && !fatal)
		return;
	netdev_printk(level, dev, "ISR=%02x IER=%02x totals 04=%u 08=%u 20=%u empty04=%u\n",
		      isr, readb(base + IER), priv->irq04, priv->irq08, priv->irq20,
		      priv->irq04_empty);
	if (priv->irq_dumped)
		return;

	priv->irq_dumped = true;
	netdev_printk(level, dev, "EIFR=%02x EIER=%02x ECSR=%02x TECR=%02x RECR=%02x\n",
		      readb(base + EIFR), readb(base + EIER), readb(base + ECSR),
		      readb(base + TECR), readb(base + RECR));
	netdev_printk(level, dev, "STR=%04x CTLR=%04x BCR=%04x%02x CLKR=%02x\n",
		      readw(base + STR), readw(base + CTLR), readw(base + BCR),
		      readb(base + BCR + 2), readb(base + CLKR));
}

/*
 * At 500 kbit/s even a 47-bit frame including intermission takes 94 us.
 * At one 0x04 per frame, 4096 empty IRQs need at least 385 ms without
 * a single RX or TX completion. A stuck level reaches the same bound
 * in ~205-410 ms at 50-100 us per IRQ, even with a slower MMIO path
 * stretching that time further. Never expire the count on a timer:
 * slow service can make a saturated CPU look like normal bus traffic.
 */
static bool qy8_rx_storm(struct qy8_can *priv, u8 isr, bool ready, bool tx_done)
{
	if ((isr & RX_ALT_IRQ) && !ready)
		priv->irq04_empty++;
	if (!(isr & RX_ALT_IRQ) || ready || tx_done) {
		priv->empty_run = 0;
		return false;
	}

	return ++priv->empty_run >= EMPTY_LIMIT;
}

static irqreturn_t qy8_irq(int irq, void *data)
{
	struct net_device *dev = data;
	struct qy8_can *priv = netdev_priv(dev);
	void __iomem *base = priv->base;
	bool ready = false, tx_done = false;
	u8 isr;
	u8 status[64];
	int i;

	spin_lock(&priv->lock);
	if (priv->irq_disabled) {
		spin_unlock(&priv->lock);
		return IRQ_HANDLED;
	}
	isr = readb(base + ISR);
	if (isr & STOP_IRQS)
		goto disable;
	if (!(isr & (RX_EVENTS | TX_IRQ))) {
		priv->empty_run = 0;
		spin_unlock(&priv->lock);
		return IRQ_NONE;
	}

	/* Snapshot before servicing either direction. ISR is never written. */
	for (i = 0; i < ARRAY_SIZE(status); i++) {
		status[i] = readb(base + MCTL(i));
		if (i < priv->count && (status[i] & READY))
			ready = true;
	}

	if ((isr & TX_IRQ) && (status[TX] & READY) &&
	    (readb(base + MCTL(TX)) & READY)) {
		/* Offset 0x03f is the last byte of mailbox 3. Both stock reads
		 * and writes were zero, even for combined RX/TX interrupts.
		 */
		readb(base + 0x03f);
		writeb(0, base + 0x03f);
		readb(base + 0x03f);
		writeb(0, base + 0x03f);
		writeb(0, base + MCTL(TX));
		tx_done = true;
		if (priv->pending) {
			priv->pending = false;
			dev->stats.tx_bytes += can_get_echo_skb(dev, 0, NULL);
			dev->stats.tx_packets++;
			netif_wake_queue(dev);
		}
	}

	if (qy8_rx_storm(priv, isr, ready, tx_done))
		goto disable;
	if (isr & RX_ALT_IRQ)
		qy8_irq_diag(dev, isr, false);
	spin_unlock(&priv->lock);

	/* CAN.dll dispatches both RX bits to the same registered mailboxes.
	 * An empty scan requires no controller acknowledgement.
	 */
	if (isr & RX_EVENTS) {
		for (i = 0; i < priv->count; i++)
			qy8_receive(dev, i, status[i]);
	}
	return IRQ_HANDLED;

disable:
	priv->irq_disabled = true;
	disable_irq_nosync(irq);
	qy8_irq_diag(dev, isr, true);
	netif_carrier_off(dev);
	if (priv->pending)
		dev->stats.tx_errors++;
	if (isr & STOP_IRQS)
		netdev_err(dev, "unexpected ISR %#x, cycle the interface\n", isr);
	else
		netdev_err(dev, "ISR %#x storm: %u consecutive empty IRQs, cycle the interface\n",
			   isr, priv->empty_run);
	spin_unlock(&priv->lock);
	return IRQ_HANDLED;
}

static netdev_tx_t qy8_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct qy8_can *priv = netdev_priv(dev);
	struct can_frame *cf = (struct can_frame *)skb->data;
	void __iomem *base = priv->base;
	void __iomem *mb = base + MB(TX);
	unsigned long flags;
	int i;

	if (can_dev_dropped_skb(dev, skb))
		return NETDEV_TX_OK;
	if (cf->can_id & ~CAN_SFF_MASK) {
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	spin_lock_irqsave(&priv->lock, flags);
	if (priv->irq_disabled) {
		spin_unlock_irqrestore(&priv->lock, flags);
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	netif_stop_queue(dev);
	writew(cf->can_id << 2, mb);
	for (i = 0; i < cf->len; i++)
		writeb(cf->data[i], mb + DATA + i);
	writew(cf->len, mb + DLC);
	if (can_put_echo_skb(skb, dev, 0, 0)) {
		dev->stats.tx_dropped++;
		netif_wake_queue(dev);
		spin_unlock_irqrestore(&priv->lock, flags);
		return NETDEV_TX_OK;
	}

	priv->pending = true;
	readb(base + MCTL(TX));
	writeb(TRMREQ, base + MCTL(TX));
	writel(readl(base + MIER1) | BIT(31), base + MIER1);
	writeb(readb(base + IER) | TX_IRQ, base + IER);
	spin_unlock_irqrestore(&priv->lock, flags);
	return NETDEV_TX_OK;
}

static int qy8_open(struct net_device *dev)
{
	struct qy8_can *priv = netdev_priv(dev);
	int err;

	priv->count = qy8_snapshot_ids(&rx_param, priv->ids);
	err = open_candev(dev);
	if (err)
		return err;
	err = qy8_start(dev);
	if (err)
		goto reset;
	err = request_irq(dev->irq, qy8_irq, 0, dev->name, dev);
	if (err)
		goto reset;

	priv->can.state = CAN_STATE_ERROR_ACTIVE;
	netif_start_queue(dev);
	return 0;

reset:
	qy8_mode(dev, RESET_MODE);
	close_candev(dev);
	return err;
}

static int qy8_stop(struct net_device *dev)
{
	struct qy8_can *priv = netdev_priv(dev);

	netif_tx_disable(dev);
	disable_irq(dev->irq);
	qy8_mode(dev, RESET_MODE);
	if (priv->irq_disabled)
		enable_irq(dev->irq);
	enable_irq(dev->irq);
	free_irq(dev->irq, dev);
	priv->irq_disabled = false;
	priv->empty_run = 0;
	if (priv->irq04)
		netdev_info(dev, "ISR totals 04=%u empty04=%u 08=%u 20=%u\n",
			    priv->irq04, priv->irq04_empty, priv->irq08, priv->irq20);
	netif_stop_queue(dev);
	priv->pending = false;
	priv->can.state = CAN_STATE_STOPPED;
	close_candev(dev);
	return 0;
}

static const struct net_device_ops qy8_ops = {
	.ndo_open = qy8_open,
	.ndo_stop = qy8_stop,
	.ndo_start_xmit = qy8_xmit,
};

static int qy8_probe(struct platform_device *pdev)
{
	struct device *parent = &pdev->dev;
	struct net_device *dev;
	struct qy8_can *priv;
	struct clk *clk;
	int err;

	clk = devm_clk_get_enabled(parent, NULL);
	if (IS_ERR(clk))
		return PTR_ERR(clk);

	dev = alloc_candev(sizeof(*priv), 1);
	if (!dev)
		return -ENOMEM;
	SET_NETDEV_DEV(dev, parent);
	priv = netdev_priv(dev);
	spin_lock_init(&priv->lock);
	priv->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(priv->base)) {
		err = PTR_ERR(priv->base);
		goto fail;
	}
	err = platform_get_irq(pdev, 0);
	if (err < 0)
		goto fail;
	dev->irq = err;
	dev->netdev_ops = &qy8_ops;
	dev->flags |= IFF_ECHO;
	priv->can.clock.freq = clk_get_rate(clk);
	dev_info(parent, "CAN DT clock=%u Hz\n", priv->can.clock.freq);
	if (!priv->can.clock.freq) {
		err = -EINVAL;
		goto fail;
	}
	/* BCR encodes the prescaler and both segments minus one. */
	priv->bitrate = priv->can.clock.freq /
		((FIELD_GET(GENMASK(17, 8), STOCK_BCR) + 1) *
		 (1 + FIELD_GET(GENMASK(23, 20), STOCK_BCR) + 1 +
		  FIELD_GET(GENMASK(2, 0), STOCK_BCR) + 1));
	priv->can.bitrate_const = &priv->bitrate;
	priv->can.bitrate_const_cnt = 1;
	priv->can.bittiming.bitrate = priv->bitrate;
	platform_set_drvdata(pdev, dev);
	err = register_candev(dev);
	if (!err)
		return 0;
fail:
	free_candev(dev);
	return err;
}

static void qy8_remove(struct platform_device *pdev)
{
	struct net_device *dev = platform_get_drvdata(pdev);

	unregister_candev(dev);
	free_candev(dev);
}

static const struct of_device_id qy8_match[] = {
	{ .compatible = "clarion,qy8-can" },
	{}
};
MODULE_DEVICE_TABLE(of, qy8_match);

static struct platform_driver qy8_driver = {
	.probe = qy8_probe,
	.remove_new = qy8_remove,
	.driver = {
		.name = "qy8_can",
		.of_match_table = qy8_match,
	},
};
module_platform_driver(qy8_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Clarion QY8 mailbox CAN controller");
