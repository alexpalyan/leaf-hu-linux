// SPDX-License-Identifier: GPL-2.0-only
/* Clarion QY8 sub-CPU CAN bridge over HSCIF0. */
#include <linux/bitmap.h>
#include <linux/can/dev.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dmaengine.h>
#include <linux/dma-mapping.h>
#include <linux/iopoll.h>
#include <linux/kfifo.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>

#include "qy8_rx_ids.h"

#define PLANE_SIZE	128
#define RING_SIZE	(2 * PLANE_SIZE)
#define BODY_MAX	160
#define WIRE_MAX	(2 * BODY_MAX + 5)
#define DLE		0x10
#define STX		0x02
#define ETX		0x03
#define ACK		0x06
#define NAK		0x15
#define HELLO		0x23
#define VERSION_MSG	0x24
#define NOTICE		0x41
#define CAN_SEND	0x51
#define CAN_STATUS	0x64
#define CAN_RECEIVE	0x65
#define RESPONSE_MS	500
#define HELLO_GAP_MS	40

static unsigned int hello_timeout_ms = 30000;
static unsigned int hello_period_ms = 1000;

static int set_hello_ms(const char *val, const struct kernel_param *kp)
{
	return param_set_uint_minmax(val, kp, 100, 300000);
}

static const struct kernel_param_ops hello_ms_ops = {
	.set = set_hello_ms,
	.get = param_get_uint,
};
module_param_cb(hello_timeout_ms, &hello_ms_ops, &hello_timeout_ms, 0644);
MODULE_PARM_DESC(hello_timeout_ms, "Total HELLO timeout in ms on next up (100..300000)");
module_param_cb(hello_period_ms, &hello_ms_ops, &hello_period_ms, 0644);
MODULE_PARM_DESC(hello_period_ms, "HELLO pair start interval in ms on next up (100..300000)");

#define SCFCR_MCE	BIT(3)

static ushort scfcr = SCFCR_MCE;

static int set_scfcr(const char *val, const struct kernel_param *kp)
{
	u16 value;
	int ret;

	ret = kstrtou16(val, 0, &value);
	if (ret)
		return ret;
	if (value != 0 && value != SCFCR_MCE)
		return -EINVAL;

	WRITE_ONCE(*(ushort *)kp->arg, value);
	return 0;
}

static const struct kernel_param_ops scfcr_ops = {
	.set = set_scfcr,
	.get = param_get_ushort,
};
module_param_cb(scfcr, &scfcr_ops, &scfcr, 0644);
MODULE_PARM_DESC(scfcr, "HSCIF0 FIFO control on next open: 8 (stock MCE) or 0 (no MCE)");

static ushort rx_ids[60] = {
	0x002, 0x180, 0x1f9, 0x260, 0x280, 0x284, 0x285, 0x286,
	0x2de, 0x354, 0x355, 0x421, 0x481, 0x50a, 0x50d, 0x510,
	0x54a, 0x54b, 0x551, 0x57a, 0x580, 0x5a9, 0x5b0, 0x5b3,
	0x5bc, 0x5c2, 0x5c5, 0x5e3, 0x5ea, 0x5ed, 0x5f1, 0x5f9,
	0x60d, 0x625,
};
static unsigned int nr_ids = 34;
static struct kparam_array rx_param = {
	.max = ARRAY_SIZE(rx_ids),
	.num = &nr_ids,
	.ops = &param_ops_ushort,
	.elemsize = sizeof(rx_ids[0]),
	.elem = rx_ids,
};
module_param_cb(rx_ids, &qy8_rx_ops, &rx_param, 0644);
MODULE_PARM_DESC(rx_ids, "Sub-CPU standard CAN receive IDs");

/* Last stock registration per ID. Most use an all-ones eight-byte mask. */
struct notice {
	u16 id;
	u8 tag;
	u8 monitor;
	u8 option;
	u8 tail[2];
	bool zero_mask;
};

static const struct notice notices[] = {
	{ 0x260, '3', '1', 0, { 5, 3 } },
	{ 0x280, '0', '1' },
	{ 0x286, '0', '1' },
	{ 0x355, '0', '1' },
	{ 0x481, '1', '1' },
	{ 0x50a, '1', '1' },
	{ 0x50d, '3', '1', 0, { 2, 15 } },
	{ 0x510, '0', '1' },
	{ 0x54a, '0', '1' },
	{ 0x54b, '0', '1' },
	{ 0x57a, '0', '1' },
	{ 0x5a9, '0', '1' },
	{ 0x5b3, '1', '1' },
	{ 0x5bc, '2', '1' },
	{ 0x5c2, '0', '1', .zero_mask = true },
	{ 0x5c5, '2', '1', 1, { 2, 0x96 } },
	{ 0x5e3, '0', '1' },
	{ 0x5ea, '2', '1', 5, .zero_mask = true },
	{ 0x5ed, '0', '1', .zero_mask = true },
	{ 0x5f1, '0', '1', .zero_mask = true },
	{ 0x5f9, '0', '1' },
	{ 0x625, '1', '1' },
	{ 0x72e, '0', '0', .zero_mask = true },
	{ 0x747, '0', '0' },
};

struct scpu {
	struct can_priv can;
	u16 ids[ARRAY_SIZE(rx_ids)];
	unsigned int count;
	struct net_device *dev;
	struct clk *clk;
	void __iomem *regs;
	u16 open_scfcr;
	const char *step;
	u8 command;
	u8 prefix[32];
	unsigned int startup_bytes;
	bool starting;
	bool link_stopped;
	unsigned int timeout_ms;
	unsigned int period_ms;
	bool dumped;
	struct dma_chan *rx, *tx;
	dma_addr_t rx_dma, tx_dma;
	u8 *ring, *wire;
	dma_cookie_t cookie;
	unsigned int cursor;
	DECLARE_KFIFO(fifo, u8, 2048);
	struct completion sent;
	wait_queue_head_t wait;
	struct task_struct *thread;
	struct can_frame pending;
	DECLARE_BITMAP(registered, CAN_SFF_MASK + 1);
	bool queued;
	bool stopping;
	enum { IDLE, ESCAPE, BODY, QUOTED, CHECKSUM } state;
	u8 body[BODY_MAX];
	unsigned int len;
	u8 bcc;
	bool oversized;
	u64 status_count;
};

/* Read the provider's DT windows only on failure, before termination.
 * DCMDR is a command port. DSTSR reports channel activity without a write.
 */
static void dump_dma(struct scpu *p)
{
	struct device_node *np = p->rx->device->dev->of_node;
	void __iomem *channels, *common;
	int ch;

	if (!of_device_is_compatible(np, "renesas,rcar-hpb-dmac-r8a7778")) {
		netdev_err(p->dev, "unknown DMA provider, skipping register dump\n");
		return;
	}
	channels = of_iomap(np, 0);
	common = of_iomap(np, 1);
	if (channels) {
		for (ch = 16; ch <= 17; ch++) {
			void __iomem *b = channels + ch * 0x40;

			netdev_err(p->dev, "HPB ch%d DSAR0=%08x DDAR0=%08x DTCR0=%08x DCR=%08x DTCSR=%08x DSTSR=%08x\n",
				   ch, readl(b), readl(b + 4), readl(b + 8),
				   readl(b + 0x28), readl(b + 0x20), readl(b + 0x34));
		}
		iounmap(channels);
	} else {
		netdev_err(p->dev, "HPB channel window unavailable\n");
	}
	if (common) {
		netdev_err(p->dev, "HPB DINTSR0=%08x DINTMR0=%08x\n",
			   readl(common + 0x0c), readl(common + 0x1c));
		iounmap(common);
	} else {
		netdev_err(p->dev, "HPB common window unavailable\n");
	}
}

static void startup_error(struct scpu *p, int err)
{
	void __iomem *b = p->regs;
	unsigned int bytes = smp_load_acquire(&p->startup_bytes);

	netdev_err(p->dev, "startup step=%s cmd=%02x err=%d RX bytes=%u first=%*ph\n",
		   p->step, p->command, err, bytes,
		   (int)min_t(unsigned int, bytes, sizeof(p->prefix)), p->prefix);
	p->dumped = true;
	dump_dma(p);
	/* No FIFO data access. The stock write at +0x50 has no known read semantics. */
	netdev_err(p->dev, "HSCIF0 SCSPTR=%04x requested SCFCR=%04x\n",
		   readw(b + 0x20), p->open_scfcr);
	netdev_err(p->dev, "HSCIF0 SCSMR=%04x SCBRR=%02x SCSCR=%04x SCFSR=%04x SCFCR=%04x SCFDR=%04x SCLSR=%04x\n",
		   readw(b), readb(b + 4), readw(b + 8), readw(b + 0x10),
		   readw(b + 0x18), readw(b + 0x1c), readw(b + 0x24));
	netdev_err(p->dev, "HSSRR=%04x SCDL=%04x SCCKS=%04x HSRTRGR=%04x HSTTRGR=%04x\n",
		   readw(b + 0x40), readw(b + 0x30), readw(b + 0x34),
		   readw(b + 0x54), readw(b + 0x58));
}

static void rx_ready(void *arg)
{
	struct scpu *p = arg;
	struct dma_tx_state state;
	unsigned int end;

	if (dmaengine_tx_status(p->rx, p->cookie, &state) != DMA_IN_PROGRESS ||
	    state.residue > RING_SIZE)
		return;

	/* A full plane and the next idle event may share one IRQ. */
	end = (RING_SIZE - state.residue) % RING_SIZE;
	dma_rmb();
	while (p->cursor != end) {
		u8 byte = p->ring[p->cursor];

		if (READ_ONCE(p->starting)) {
			unsigned int n = p->startup_bytes;

			if (n < sizeof(p->prefix))
				p->prefix[n] = byte;
			smp_store_release(&p->startup_bytes, n + 1);
		}
		if (!kfifo_put(&p->fifo, byte))
			p->dev->stats.rx_over_errors++;
		p->cursor = (p->cursor + 1) % RING_SIZE;
	}
	wake_up(&p->wait);
}

static void tx_done(void *arg)
{
	complete(arg);
}

/* One protocol owner serializes application frames and transport ACKs. */
static int send_wire(struct scpu *p, unsigned int len)
{
	struct dma_async_tx_descriptor *desc;
	dma_cookie_t cookie;

	reinit_completion(&p->sent);
	desc = dmaengine_prep_slave_single(p->tx, p->tx_dma, len, DMA_MEM_TO_DEV,
					   DMA_PREP_INTERRUPT | DMA_CTRL_ACK);
	if (!desc)
		return -EIO;
	desc->callback = tx_done;
	desc->callback_param = &p->sent;
	cookie = dmaengine_submit(desc);
	if (dma_submit_error(cookie))
		return cookie;
	dma_async_issue_pending(p->tx);
	if (!wait_for_completion_timeout(&p->sent, msecs_to_jiffies(100))) {
		/* Preserve the stalled channel state before the existing abort. */
		if (p->starting)
			startup_error(p, -ETIMEDOUT);
		dmaengine_terminate_sync(p->tx);
		return -ETIMEDOUT;
	}
	return 0;
}

static int send_body(struct scpu *p, const u8 *body, unsigned int len)
{
	u8 *out = p->wire;
	u8 bcc = DLE ^ ETX;
	unsigned int i;

	if (len > BODY_MAX)
		return -EMSGSIZE;
	*out++ = DLE;
	*out++ = STX;
	for (i = 0; i < len; i++) {
		*out++ = body[i];
		if (body[i] == DLE)
			*out++ = DLE;
		else
			bcc ^= body[i];
	}
	*out++ = DLE;
	*out++ = ETX;
	*out++ = bcc;
	return send_wire(p, out - p->wire);
}

static void receive_can(struct scpu *p)
{
	struct net_device *dev = p->dev;
	const u8 *b = p->body;
	struct can_frame *cf;
	struct sk_buff *skb;
	u16 id;

	if (p->len < 5 || b[3] != 1 || b[4] > CAN_MAX_DLEN ||
	    p->len != 5 + b[4] || b[1] > 7) {
		dev->stats.rx_length_errors++;
		return;
	}
	id = b[1] << 8 | b[2];
	if (!test_bit(id, p->registered))
		return;
	skb = alloc_can_skb(dev, &cf);
	if (!skb) {
		dev->stats.rx_dropped++;
		return;
	}
	cf->can_id = id;
	cf->len = b[4];
	memcpy(cf->data, b + 5, cf->len);
	dev->stats.rx_packets++;
	dev->stats.rx_bytes += cf->len;
	netif_rx(skb);
}

/* Return a message code, transport control byte, zero or a link error. */
static int consume(struct scpu *p, u8 byte)
{
	bool good;
	int ret;

	switch (p->state) {
	case IDLE:
		if (byte == DLE)
			p->state = ESCAPE;
		return 0;
	case ESCAPE:
		if (byte == STX) {
			p->len = 0;
			p->oversized = false;
			p->bcc = 0;
			p->state = BODY;
			return 0;
		}
		if (byte != DLE)
			p->state = IDLE;
		return (byte == ACK || byte == NAK) ? byte : 0;
	case BODY:
		p->bcc ^= byte;
		if (byte == DLE) {
			p->state = QUOTED;
			return 0;
		}
		break;
	case QUOTED:
		p->bcc ^= byte;
		if (byte == ETX) {
			p->state = CHECKSUM;
			return 0;
		}
		if (byte != DLE) {
			p->state = byte == STX ? BODY : IDLE;
			p->len = 0;
			p->oversized = false;
			p->bcc = 0;
			p->dev->stats.rx_frame_errors++;
			return 0;
		}
		p->state = BODY;
		break;
	case CHECKSUM:
		p->state = IDLE;
		good = byte == p->bcc && p->len && !p->oversized;
		p->wire[0] = DLE;
		p->wire[1] = good ? ACK : NAK;
		if (p->starting)
			p->step = good ? "ACK TX DMA" : "NAK TX DMA";
		ret = send_wire(p, 2);
		if (ret)
			return ret;
		if (!good) {
			if (p->oversized)
				p->dev->stats.rx_length_errors++;
			else
				p->dev->stats.rx_crc_errors++;
			return 0;
		}
		if (p->body[0] == CAN_RECEIVE)
			receive_can(p);
		else if (p->body[0] == CAN_STATUS)
			p->status_count++;
		return p->body[0];
	}

	if (p->len == BODY_MAX) {
		/* Drain through BCC before replying, even for oversized input. */
		p->oversized = true;
	} else {
		p->body[p->len++] = byte;
	}
	return 0;
}

static bool matches(struct scpu *p, const u8 *req)
{
	u8 *b = p->body;

	switch (req[0]) {
	case HELLO:
		return b[0] == VERSION_MSG && p->len > 1;
	case NOTICE:
		return p->len == 8 && b[0] == NOTICE && !memcmp(b + 1, req + 1, 4) &&
		       !b[5] && !memcmp(b + 6, req + 5, 2);
	case CAN_SEND:
		return p->len == 3 && !memcmp(b, req, 3);
	default:
		return false;
	}
}

/* -ETIME ends a receive window. A TX DMA timeout from consume() is fatal. */
static int next_event(struct scpu *p, unsigned long deadline)
{
	u8 byte;
	int ret;

	for (;;) {
		long remaining = deadline - jiffies;

		if (READ_ONCE(p->stopping))
			return -ESHUTDOWN;
		if (remaining <= 0)
			return -ETIME;
		if (!kfifo_get(&p->fifo, &byte)) {
			wait_event_timeout(p->wait, !kfifo_is_empty(&p->fifo) ||
					   READ_ONCE(p->stopping), remaining);
			continue;
		}
		ret = consume(p, byte);
		if (ret == NAK) {
			if (p->starting)
				p->step = "NAK";
			return -EBADMSG;
		}
		return ret;
	}
}

/*
 * Keep parsing during the long gap: a late version belongs to this open.
 * HELLO has no sequence field, so the attempt number is the last one sent.
 */
static int hello(struct scpu *p)
{
	const u8 msg[] = { HELLO };
	unsigned long period = msecs_to_jiffies(p->period_ms);
	unsigned long deadline = jiffies + msecs_to_jiffies(p->timeout_ms);
	unsigned long pair_start = 0, next = jiffies;
	unsigned int attempt = 0;
	bool acked = false, replied = false;
	int ret;

	p->command = HELLO;
	while (!acked || !replied) {
		unsigned long now = jiffies;

		if (READ_ONCE(p->stopping))
			return -ESHUTDOWN;
		if (time_after_eq(now, deadline)) {
			p->step = acked ? "reply" : "ACK";
			netdev_err(p->dev, "HELLO timeout attempts=%u boot_ms=%lld ACK=%d version=%d\n",
				   attempt, ktime_to_ms(ktime_get_boottime()), acked, replied);
			return -ETIMEDOUT;
		}
		if (!replied && time_after_eq(now, next) &&
		    (!attempt || kfifo_is_empty(&p->fifo))) {
			if (!(attempt & 1))
				pair_start = now;
			attempt++;
			netdev_info(p->dev, "HELLO attempt=%u boot_ms=%lld\n",
				    attempt, ktime_to_ms(ktime_get_boottime()));
			p->step = "TX DMA";
			ret = send_body(p, msg, sizeof(msg));
			if (ret)
				return ret;
			next = (attempt & 1) ? jiffies + msecs_to_jiffies(HELLO_GAP_MS) :
					     pair_start + period;
			continue;
		}

		/*
		 * Drain already queued bytes before retransmission, even if
		 * the retry timer fired while the worker was asleep.
		 */
		if (!replied && time_after(next, now) && time_before(next, deadline))
			ret = next_event(p, next);
		else
			ret = next_event(p, deadline);
		if (ret == -ETIME)
			continue;
		if (ret < 0)
			return ret;
		if (ret == ACK && !acked) {
			acked = true;
			netdev_info(p->dev, "HELLO ACK attempt=%u boot_ms=%lld\n",
				    attempt, ktime_to_ms(ktime_get_boottime()));
		} else if (!replied && ret == VERSION_MSG && matches(p, msg)) {
			replied = true;
			netdev_info(p->dev, "HELLO reply=24 attempt=%u boot_ms=%lld\n",
				    attempt, ktime_to_ms(ktime_get_boottime()));
		}
	}
	return 0;
}

/* Process incoming traffic even while a request is awaiting its reply. */
static int request(struct scpu *p, const u8 *req, size_t len, bool need_reply)
{
	unsigned long deadline;
	bool acked = false, replied = !need_reply;
	int ret;

	if (p->starting) {
		p->command = req[0];
		p->step = "TX DMA";
	}
	if (READ_ONCE(p->stopping))
		return -ESHUTDOWN;
	ret = send_body(p, req, len);
	if (ret)
		return ret;

	deadline = jiffies + msecs_to_jiffies(RESPONSE_MS);
	while (!acked || !replied) {
		ret = next_event(p, deadline);
		if (ret == -ETIME) {
			if (p->starting)
				p->step = acked ? "reply" : "ACK";
			return -ETIMEDOUT;
		}
		if (ret < 0)
			return ret;
		if (ret == ACK)
			acked = true;
		else if (ret && matches(p, req))
			replied = true;
	}
	return 0;
}

static int register_id(struct scpu *p, u16 id)
{
	/* Inferred for IDs absent from the observed startup. */
	struct notice fallback = { id, '0', '1' };
	const struct notice *n = &fallback;
	u8 body[17] = { NOTICE };
	int i;

	for (i = 0; i < ARRAY_SIZE(notices); i++)
		if (notices[i].id == id) {
			n = &notices[i];
			break;
		}
	body[1] = n->tag;
	body[2] = n->monitor;
	body[4] = n->option;
	body[5] = id >> 8;
	body[6] = id;
	if (!n->zero_mask)
		memset(body + 7, 0xff, 8);
	memcpy(body + 15, n->tail, 2);
	return request(p, body, sizeof(body), true);
}

static int handshake(struct scpu *p)
{
	const u8 ready[] = { 0x25 };
	const u8 monitor[] = { 0x61, 3 };
	int i, ret;

	ret = hello(p);
	if (ret)
		return ret;
	ret = request(p, ready, sizeof(ready), false);
	if (ret)
		return ret;
	ret = request(p, monitor, sizeof(monitor), false);
	if (ret)
		return ret;
	for (i = 0; i < p->count; i++) {
		ret = register_id(p, p->ids[i]);
		if (ret) {
			netdev_err(p->dev, "registration %03x failed: %d\n", p->ids[i], ret);
			return ret;
		}
	}
	return 0;
}

static void stop_link(struct scpu *p)
{
	/* ndo_stop joins the worker before cleaning up an aborted start. */
	if (p->link_stopped)
		return;
	p->link_stopped = true;
	writew(0, p->regs + 0x08);
	dmaengine_terminate_sync(p->rx);
	dmaengine_terminate_sync(p->tx);
}

static int protocol_thread(void *data)
{
	struct scpu *p = data;
	struct net_device *dev = p->dev;
	u8 byte;
	int ret;

	/*
	 * ndo_open holds RTNL. Wait here so a concurrent down can cancel
	 * startup. Keep the queue stopped until all registrations succeed.
	 */
	ret = handshake(p);
	if (ret) {
		if (!READ_ONCE(p->stopping)) {
			if (!p->dumped)
				startup_error(p, ret);
			netdev_err(dev, "sub-CPU startup failed: %d\n", ret);
		}
		WRITE_ONCE(p->starting, false);
		stop_link(p);
		netif_dormant_off(dev);
		wait_event(p->wait, kthread_should_stop());
		return 0;
	}

	WRITE_ONCE(p->starting, false);
	if (!READ_ONCE(p->stopping)) {
		p->can.state = CAN_STATE_ERROR_ACTIVE;
		netif_carrier_on(dev);
		netif_start_queue(dev);
		netif_dormant_off(dev);
		netdev_info(dev, "sub-CPU ready boot_ms=%lld\n",
			    ktime_to_ms(ktime_get_boottime()));
	}

	while (!kthread_should_stop()) {
		if (smp_load_acquire(&p->queued)) {
			struct can_frame *cf = &p->pending;
			unsigned int len;
			u8 msg[13] = { CAN_SEND, '0', 0, cf->can_id >> 8, cf->can_id };

			memcpy(msg + 5, cf->data, cf->len);
			ret = request(p, msg, 5 + cf->len, true);
			smp_store_release(&p->queued, false);
			if (ret) {
				can_free_echo_skb(dev, 0, NULL);
				dev->stats.tx_errors++;
				break;
			}
			len = can_get_echo_skb(dev, 0, NULL);
			dev->stats.tx_bytes += len;
			dev->stats.tx_packets++;
			netif_wake_queue(dev);
		} else if (kfifo_get(&p->fifo, &byte)) {
			ret = consume(p, byte);
			if (ret < 0)
				break;
		} else {
			wait_event(p->wait, kthread_should_stop() ||
				   READ_ONCE(p->queued) || !kfifo_is_empty(&p->fifo));
		}
	}
	/* A late 51 reply is indistinguishable from the next TX reply. */
	if (ret < 0) {
		netif_carrier_off(dev);
		netif_tx_disable(dev);
		p->can.state = CAN_STATE_STOPPED;
		if (!READ_ONCE(p->stopping))
			netdev_err(dev, "link failed (%d), cycle interface to reconnect\n", ret);
		wait_event(p->wait, kthread_should_stop());
	}
	return 0;
}

static int scpu_open(struct net_device *dev)
{
	struct scpu *p = netdev_priv(dev);
	struct dma_async_tx_descriptor *desc;
	void __iomem *base = p->regs;
	u16 status;
	int i, ret;

	netdev_info(dev, "HSCIF0 DT reference clock=%lu Hz\n", clk_get_rate(p->clk));
	kernel_param_lock(THIS_MODULE);
	p->timeout_ms = hello_timeout_ms;
	p->period_ms = hello_period_ms;
	p->open_scfcr = READ_ONCE(scfcr);
	kernel_param_unlock(THIS_MODULE);
	p->dumped = false;
	p->startup_bytes = 0;
	p->command = 0;
	p->step = "TEND";
	WRITE_ONCE(p->starting, true);
	p->count = qy8_snapshot_ids(&rx_param, p->ids);
	bitmap_zero(p->registered, CAN_SFF_MASK + 1);
	for (i = 0; i < p->count; i++)
		set_bit(p->ids[i], p->registered);

	kfifo_reset(&p->fifo);
	p->state = IDLE;
	p->cursor = 0;
	p->queued = false;
	WRITE_ONCE(p->stopping, false);
	readw(base + 0x20);
	ret = readw_poll_timeout(base + 0x10, status, status & BIT(6), 10, 100000);
	if (ret) {
		startup_error(p, ret);
		WRITE_ONCE(p->starting, false);
		return ret;
	}
	/*
	 * serial_scif.dll (0xefa48870..0xefa48930) waits after SetBaudRate,
	 * releases both FIFO resets with MCE set, then arms RX before TE/RE.
	 */
	p->link_stopped = false;
	writew(0, base + 0x08);
	writew(6, base + 0x18);
	readw(base + 0x10);
	writew(0, base + 0x10);
	readw(base + 0x24);
	writew(0, base + 0x24);
	writew(0x800f, base + 0x40);
	writew(0, base + 0x34);
	writew(0x30, base + 0x30);
	usleep_range(105000, 106000);
	writew(0x64, base + 0x50);
	writew(0x40, base + 0x54);
	writew(0, base + 0x58);
	writew(p->open_scfcr, base + 0x18);

	p->step = "RX DMA prepare";
	desc = dmaengine_prep_dma_cyclic(p->rx, p->rx_dma, RING_SIZE, PLANE_SIZE,
					 DMA_DEV_TO_MEM, DMA_CTRL_ACK | DMA_PREP_INTERRUPT);
	if (!desc) {
		ret = -EIO;
		goto fail;
	}
	desc->callback = rx_ready;
	desc->callback_param = p;
	p->step = "RX DMA submit";
	p->cookie = dmaengine_submit(desc);
	ret = dma_submit_error(p->cookie);
	if (ret)
		goto fail;
	dma_async_issue_pending(p->rx);
	writew(0x2e, base + 0x08);
	writew(0x3e, base + 0x08);

	p->step = "protocol thread";
	p->command = 0;
	p->thread = kthread_create(protocol_thread, p, "qy8-scpu");
	if (IS_ERR(p->thread)) {
		ret = PTR_ERR(p->thread);
		goto fail;
	}
	/* Opening accepts the request; carrier signals protocol readiness. */
	netif_carrier_off(dev);
	netif_stop_queue(dev);
	netif_dormant_on(dev);
	wake_up_process(p->thread);
	return 0;
fail:
	if (!p->dumped)
		startup_error(p, ret);
	WRITE_ONCE(p->starting, false);
	stop_link(p);
	netdev_err(dev, "sub-CPU startup failed: %d\n", ret);
	return ret;
}

static int scpu_stop(struct net_device *dev)
{
	struct scpu *p = netdev_priv(dev);

	WRITE_ONCE(p->stopping, true);
	kthread_stop(p->thread);
	WRITE_ONCE(p->starting, false);
	netif_tx_disable(dev);
	stop_link(p);
	netif_carrier_off(dev);
	netif_dormant_off(dev);
	p->can.state = CAN_STATE_STOPPED;
	close_candev(dev);
	return 0;
}

static netdev_tx_t scpu_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct scpu *p = netdev_priv(dev);
	struct can_frame *cf = (struct can_frame *)skb->data;

	if (can_dev_dropped_skb(dev, skb))
		return NETDEV_TX_OK;
	if (!netif_carrier_ok(dev) || (cf->can_id & ~CAN_SFF_MASK)) {
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	netif_stop_queue(dev);
	p->pending = *cf;
	if (can_put_echo_skb(skb, dev, 0, 0)) {
		netif_wake_queue(dev);
		return NETDEV_TX_OK;
	}
	smp_store_release(&p->queued, true);
	wake_up(&p->wait);
	return NETDEV_TX_OK;
}

static const struct net_device_ops scpu_ops = {
	.ndo_open = scpu_open,
	.ndo_stop = scpu_stop,
	.ndo_start_xmit = scpu_xmit,
};

static void release_dma(void *data)
{
	dma_release_channel(data);
}

static int scpu_probe(struct platform_device *pdev)
{
	struct device *parent = &pdev->dev;
	struct net_device *dev;
	struct scpu *p;
	int ret;

	dev = alloc_candev(sizeof(*p), 1);
	if (!dev)
		return -ENOMEM;
	SET_NETDEV_DEV(dev, parent);
	p = netdev_priv(dev);
	p->dev = dev;
	p->clk = devm_clk_get_optional(parent, NULL);
	if (IS_ERR(p->clk)) {
		ret = PTR_ERR(p->clk);
		goto fail;
	}
	init_completion(&p->sent);
	init_waitqueue_head(&p->wait);
	INIT_KFIFO(p->fifo);
	p->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(p->regs)) {
		ret = PTR_ERR(p->regs);
		goto fail;
	}
	p->rx = dma_request_chan(parent, "rx");
	if (IS_ERR(p->rx)) {
		ret = PTR_ERR(p->rx);
		goto fail;
	}
	ret = devm_add_action_or_reset(parent, release_dma, p->rx);
	if (ret)
		goto fail;
	p->tx = dma_request_chan(parent, "tx");
	if (IS_ERR(p->tx)) {
		ret = PTR_ERR(p->tx);
		goto fail;
	}
	ret = devm_add_action_or_reset(parent, release_dma, p->tx);
	if (ret)
		goto fail;
	ret = dma_set_mask_and_coherent(parent, DMA_BIT_MASK(32));
	if (ret)
		goto fail;
	p->ring = dmam_alloc_coherent(parent, RING_SIZE, &p->rx_dma, GFP_KERNEL);
	p->wire = dmam_alloc_coherent(parent, WIRE_MAX, &p->tx_dma, GFP_KERNEL);
	if (!p->ring || !p->wire) {
		ret = -ENOMEM;
		goto fail;
	}
	strscpy(dev->name, "can1", IFNAMSIZ);
	dev->netdev_ops = &scpu_ops;
	dev->flags |= IFF_ECHO;
	platform_set_drvdata(pdev, dev);
	ret = register_candev(dev);
	if (!ret)
		return 0;
fail:
	free_candev(dev);
	return dev_err_probe(parent, ret, "cannot initialize sub-CPU CAN\n");
}

static void scpu_remove(struct platform_device *pdev)
{
	struct net_device *dev = platform_get_drvdata(pdev);

	unregister_candev(dev);
	free_candev(dev);
}

static const struct of_device_id scpu_match[] = {
	{ .compatible = "clarion,qy8-scpu-can" },
	{}
};
MODULE_DEVICE_TABLE(of, scpu_match);

static struct platform_driver scpu_driver = {
	.probe = scpu_probe,
	.remove_new = scpu_remove,
	.driver = {
		.name = "qy8-scpu-can",
		.of_match_table = scpu_match,
	},
};
module_platform_driver(scpu_driver);

MODULE_DESCRIPTION("Clarion QY8 sub-CPU SocketCAN bridge");
MODULE_LICENSE("GPL");
