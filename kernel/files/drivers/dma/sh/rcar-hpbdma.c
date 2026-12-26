// SPDX-License-Identifier: GPL-2.0-only
/*
 * Renesas R-Car HPB-DMAC driver for R8A7778.
 *
 * Based on the upstream R-Car HPB-DMAC driver by Max Filippov and the
 * R8A7778 platform setup by Renesas and Cogent Embedded.
 *
 * Copyright (C) 2011-2013 Renesas Electronics Corporation
 * Copyright (C) 2013 Cogent Embedded, Inc.
 * Copyright (C) 2026 Oleksandr Palian
 */

#include <linux/dmaengine.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_dma.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/scatterlist.h>
#include <linux/shdma-base.h>
#include <linux/slab.h>

/* Per-channel registers. */
#define HPB_DMAE_DSAR0		0x00
#define HPB_DMAE_DDAR0		0x04
#define HPB_DMAE_DTCR0		0x08
#define HPB_DMAE_DSASR		0x18
#define HPB_DMAE_DDASR		0x1c
#define HPB_DMAE_DTCSR		0x20
#define HPB_DMAE_DPTR		0x24
#define HPB_DMAE_DCR		0x28
#define HPB_DMAE_DCMDR		0x2c
#define HPB_DMAE_DSTPR		0x30
#define HPB_DMAE_DSTSR		0x34
#define HPB_DMAE_CHAN(n)	((n) * 0x40)

/* Common registers. */
#define HPB_DMAE_DINTSR0	0x0c
#define HPB_DMAE_DINTCR0	0x14
#define HPB_DMAE_DINTMR0	0x1c

#define HPB_DMAE_DCMDR_DQSPD	BIT(6)
#define HPB_DMAE_DCMDR_DQEND	BIT(2)
#define HPB_DMAE_DCMDR_DMEN	BIT(0)
#define HPB_DMAE_DSTPR_DMSTP	BIT(0)
#define HPB_DMAE_DSTSR_DMSTS	BIT(0)
#define HPB_DMAE_DCR_DMDL	BIT(5)
#define HPB_DMAE_DCR_SMDL	BIT(13)

#define HPB_DMA_TCR_MAX		0x01000000
#define HPB_DMAE_SDHI0_CH	21
#define HPB_DMAE_SDHI0_TX_PORT	0x000c
#define HPB_DMAE_SDHI0_RX_PORT	0x0d00
#define HPB_DMAE_SDHI0_DMA_ADDR	0xffe4c030
/* WinCE's QY8 trace writes 0xd5d00030; hardware semantics are unknown. */
#define HPB_DMAE_SDHI0_MODULE_ADDR	0xd5d00030
#define HPB_DMAE_SDHI0_ASYNC_RESET	BIT(1)
#define HPB_DMAE_SDHI0_ASYNC_MULTI	BIT(1)

/* DCR values observed on the R8A7778 SDHI0 WinCE transfer path. */
#define HPB_DMAE_DCR_SDHI_TX_SINGLE	0x00000121
#define HPB_DMAE_DCR_SDHI_TX_MULTI	0x07800222
#define HPB_DMAE_DCR_SDHI_RX_SINGLE	0x00402101
#define HPB_DMAE_DCR_SDHI_RX_MULTI	0x07c02202

enum hpb_dmae_sdhi_request {
	HPB_DMAE_SDHI_TX,
	HPB_DMAE_SDHI_RX,
	HPB_DMAE_SDHI_REQUESTS,
};

struct hpb_dmae_request {
	unsigned int request_id;
	unsigned int dma_ch;
	dma_addr_t addr;
	dma_addr_t module_addr;
	u32 dptr;
	u32 async_reset;
	u32 async_mode_mask;
	u32 dcr_single;
	u32 dcr_multi;
};

struct hpb_dmae_of_data {
	const struct hpb_dmae_request *requests;
	unsigned int num_requests;
	unsigned int num_channels;
};

struct hpb_dmae_chan {
	struct shdma_chan shdma_chan;
	void __iomem *base;
	const struct hpb_dmae_request *request;
	dma_addr_t slave_addr;
	u32 transfer_dcr;
	int xmit_shift;
	bool irq_completed;
	bool irq_requested;
	bool setup_first;
	char dev_id[16];
};

struct hpb_dmae_regs {
	dma_addr_t sar;
	dma_addr_t dar;
	u32 tcr;
	u32 dcr;
};

struct hpb_desc {
	struct shdma_desc shdma_desc;
	struct hpb_dmae_regs hw;
	unsigned int plane_idx;
	bool preloaded;
};

typedef struct dma_async_tx_descriptor *(*hpb_prep_slave_sg_fn)(
	struct dma_chan *chan, struct scatterlist *sgl, unsigned int sg_len,
	enum dma_transfer_direction direction, unsigned long flags,
	void *context);

struct hpb_dmae_device {
	struct shdma_dev shdma_dev;
	spinlock_t reg_lock;
	spinlock_t arb_lock;
	const struct hpb_dmae_of_data *of_data;
	void __iomem *chan_reg;
	void __iomem *comm_reg;
	void __iomem *reset_reg;
	void __iomem *mode_reg;
	struct hpb_dmae_chan *active_chan;
	struct hpb_dmae_chan *reserved_chan;
	hpb_prep_slave_sg_fn prep_slave_sg;
	int irq;
};

static const struct hpb_dmae_request r8a7778_sdhi0_requests[] = {
	/* Address, DPTR, reset and async mode follow the R8A7778 setup. */
	{
		.request_id = HPB_DMAE_SDHI_TX,
		.dma_ch = HPB_DMAE_SDHI0_CH,
		.addr = HPB_DMAE_SDHI0_DMA_ADDR,
		.module_addr = HPB_DMAE_SDHI0_MODULE_ADDR,
		.dptr = HPB_DMAE_SDHI0_TX_PORT,
		.async_reset = HPB_DMAE_SDHI0_ASYNC_RESET,
		.async_mode_mask = BIT(1),
		.dcr_single = HPB_DMAE_DCR_SDHI_TX_SINGLE,
		.dcr_multi = HPB_DMAE_DCR_SDHI_TX_MULTI,
	},
	{
		.request_id = HPB_DMAE_SDHI_RX,
		.dma_ch = HPB_DMAE_SDHI0_CH,
		.addr = HPB_DMAE_SDHI0_DMA_ADDR,
		.module_addr = HPB_DMAE_SDHI0_MODULE_ADDR,
		.dptr = HPB_DMAE_SDHI0_RX_PORT,
		.async_reset = HPB_DMAE_SDHI0_ASYNC_RESET,
		.async_mode_mask = BIT(1),
		.dcr_single = HPB_DMAE_DCR_SDHI_RX_SINGLE,
		.dcr_multi = HPB_DMAE_DCR_SDHI_RX_MULTI,
	},
};

static const struct hpb_dmae_of_data r8a7778_hpb_dmae_data = {
	.requests = r8a7778_sdhi0_requests,
	.num_requests = ARRAY_SIZE(r8a7778_sdhi0_requests),
	.num_channels = ARRAY_SIZE(r8a7778_sdhi0_requests),
};

#define to_chan(schan) container_of(schan, struct hpb_dmae_chan, shdma_chan)
#define to_shdma_chan(dma_chan) container_of(dma_chan, struct shdma_chan, \
						     dma_chan)
#define to_desc(sdesc) container_of(sdesc, struct hpb_desc, shdma_desc)
#define to_dev(schan) container_of((schan)->dma_chan.device, \
				       struct hpb_dmae_device, shdma_dev.dma_dev)

static const struct hpb_dmae_request *
hpb_dmae_find_request(struct hpb_dmae_device *hpbdev, int request_id)
{
	unsigned int i;

	for (i = 0; i < hpbdev->of_data->num_requests; i++) {
		const struct hpb_dmae_request *request =
			&hpbdev->of_data->requests[i];

		if (request->request_id == request_id)
			return request;
	}

	return NULL;
}

static void hpb_dmae_async_reset(struct hpb_dmae_device *hpbdev, u32 data)
{
	unsigned long flags;
	u32 value;

	spin_lock_irqsave(&hpbdev->reg_lock, flags);
	value = ioread32(hpbdev->reset_reg) | data;
	iowrite32(value, hpbdev->reset_reg);
	/* Hardware readback semantics are unknown; keep the WinCE RMW pair. */
	value = ioread32(hpbdev->reset_reg);
	iowrite32(value & ~data, hpbdev->reset_reg);
	spin_unlock_irqrestore(&hpbdev->reg_lock, flags);
}

static void hpb_dmae_set_async_mode(struct hpb_dmae_device *hpbdev,
				    u32 mask, u32 data)
{
	unsigned long flags;
	u32 mode;

	spin_lock_irqsave(&hpbdev->reg_lock, flags);
	mode = ioread32(hpbdev->mode_reg);
	mode &= ~mask;
	mode |= data;
	iowrite32(mode, hpbdev->mode_reg);
	spin_unlock_irqrestore(&hpbdev->reg_lock, flags);
}

static void hpb_dmae_chan_write(struct hpb_dmae_chan *chan, u32 reg, u32 val)
{
	iowrite32(val, chan->base + reg);
}

static u32 hpb_dmae_chan_read(struct hpb_dmae_chan *chan, u32 reg)
{
	return ioread32(chan->base + reg);
}

static bool hpb_dmae_irq_status(struct hpb_dmae_device *hpbdev,
				unsigned int hw_ch)
{
	return ioread32(hpbdev->comm_reg + HPB_DMAE_DINTSR0) & BIT(hw_ch);
}

static void hpb_dmae_irq_clear(struct hpb_dmae_device *hpbdev,
			       unsigned int hw_ch)
{
	iowrite32(BIT(hw_ch), hpbdev->comm_reg + HPB_DMAE_DINTCR0);
}

static void hpb_dmae_irq_enable(struct hpb_dmae_device *hpbdev,
				unsigned int hw_ch)
{
	unsigned long flags;
	u32 value;

	spin_lock_irqsave(&hpbdev->reg_lock, flags);
	value = ioread32(hpbdev->comm_reg + HPB_DMAE_DINTMR0);
	iowrite32(value | BIT(hw_ch),
		  hpbdev->comm_reg + HPB_DMAE_DINTMR0);
	spin_unlock_irqrestore(&hpbdev->reg_lock, flags);
}

static void hpb_dmae_halt(struct shdma_chan *schan)
{
	struct hpb_dmae_chan *chan = to_chan(schan);
	struct hpb_dmae_device *hpbdev = to_dev(schan);
	unsigned long flags;

	spin_lock_irqsave(&hpbdev->arb_lock, flags);
	if (hpbdev->active_chan == chan) {
		hpb_dmae_chan_write(chan, HPB_DMAE_DCMDR,
				    HPB_DMAE_DCMDR_DQEND);
		hpb_dmae_chan_write(chan, HPB_DMAE_DSTPR,
				    HPB_DMAE_DSTPR_DMSTP);
		hpbdev->active_chan = NULL;
	}
	chan->irq_completed = false;
	if (hpbdev->reserved_chan == chan)
		hpbdev->reserved_chan = NULL;
	spin_unlock_irqrestore(&hpbdev->arb_lock, flags);
}

static bool hpb_dmae_channel_busy(struct shdma_chan *schan)
{
	struct hpb_dmae_chan *chan = to_chan(schan);
	struct hpb_dmae_device *hpbdev = to_dev(schan);
	unsigned long flags;
	bool busy;

	spin_lock_irqsave(&hpbdev->arb_lock, flags);
	busy = hpbdev->active_chan && hpbdev->active_chan != chan;
	spin_unlock_irqrestore(&hpbdev->arb_lock, flags);

	if (busy)
		return true;

	return hpb_dmae_chan_read(chan, HPB_DMAE_DSTSR) & HPB_DMAE_DSTSR_DMSTS;
}

static dma_addr_t hpb_dmae_slave_addr(struct shdma_chan *schan)
{
	return to_chan(schan)->slave_addr;
}

static int hpb_dmae_desc_setup(struct shdma_chan *schan,
			       struct shdma_desc *sdesc,
			       dma_addr_t src, dma_addr_t dst, size_t *len)
{
	struct hpb_dmae_chan *chan = to_chan(schan);
	struct hpb_desc *desc = to_desc(sdesc);

	if (*len > HPB_DMA_TCR_MAX)
		*len = HPB_DMA_TCR_MAX;

	desc->hw.sar = src;
	desc->hw.dar = dst;
	desc->hw.tcr = *len;
	desc->hw.dcr = chan->transfer_dcr;
	/* Keep the DMAengine slave address physical, but use WinCE's module-side
	 * SDHI address in the HPB descriptor as observed in the QY8 trace.
	 */
	if (desc->hw.dcr & HPB_DMAE_DCR_SMDL)
		desc->hw.sar = chan->request->module_addr;
	if (desc->hw.dcr & HPB_DMAE_DCR_DMDL)
		desc->hw.dar = chan->request->module_addr;
	desc->plane_idx = 0;
	desc->preloaded = chan->setup_first;
	if (desc->preloaded) {
		struct hpb_dmae_device *hpbdev = to_dev(schan);

		chan->setup_first = false;
		chan->xmit_shift =
			(desc->hw.dcr == HPB_DMAE_DCR_SDHI_TX_MULTI ||
			 desc->hw.dcr == HPB_DMAE_DCR_SDHI_RX_MULTI) ? 2 : 1;
		hpb_dmae_chan_write(chan, HPB_DMAE_DPTR, chan->request->dptr);
		hpb_dmae_chan_write(chan, HPB_DMAE_DSTPR,
				    HPB_DMAE_DSTPR_DMSTP);
		hpb_dmae_async_reset(hpbdev, chan->request->async_reset);
		hpb_dmae_chan_write(chan, HPB_DMAE_DSAR0, desc->hw.sar);
		hpb_dmae_chan_write(chan, HPB_DMAE_DDAR0, desc->hw.dar);
		hpb_dmae_chan_write(chan, HPB_DMAE_DTCR0,
				    desc->hw.tcr >> chan->xmit_shift);
		/* WinCE sets ASYNCMDR bit 1 for the multi-block DCRs only. */
		hpb_dmae_set_async_mode(hpbdev,
					chan->request->async_mode_mask,
					(desc->hw.dcr == chan->request->dcr_multi) ?
					HPB_DMAE_SDHI0_ASYNC_MULTI : 0);
		hpb_dmae_chan_write(chan, HPB_DMAE_DCR, desc->hw.dcr);
	}

	return 0;
}

static void hpb_dmae_start_xfer(struct shdma_chan *schan,
				struct shdma_desc *sdesc)
{
	struct hpb_dmae_chan *chan = to_chan(schan);
	struct hpb_dmae_device *hpbdev = to_dev(schan);
	struct hpb_desc *desc = to_desc(sdesc);
	unsigned long flags;

	dev_dbg(schan->dev,
		"start id=%d physical=ch%u DCR=%#x SAR=%pad DAR=%pad TCR=%u\n",
		schan->id, chan->request->dma_ch, desc->hw.dcr,
		&desc->hw.sar, &desc->hw.dar, desc->hw.tcr);
	spin_lock_irqsave(&hpbdev->arb_lock, flags);
	if (WARN_ON_ONCE((hpbdev->active_chan &&
			  hpbdev->active_chan != chan) ||
			 (hpbdev->reserved_chan != chan &&
			  hpbdev->active_chan != chan))) {
		spin_unlock_irqrestore(&hpbdev->arb_lock, flags);
		dev_err_ratelimited(schan->dev,
			"physical channel %u is already owned\n",
			chan->request->dma_ch);
		return;
	}
	chan->irq_completed = false;
	hpbdev->active_chan = chan;
	spin_unlock_irqrestore(&hpbdev->arb_lock, flags);

	if (!desc->preloaded) {
		hpb_dmae_chan_write(chan, HPB_DMAE_DPTR, chan->request->dptr);
		hpb_dmae_chan_write(chan, HPB_DMAE_DSTPR,
				    HPB_DMAE_DSTPR_DMSTP);
		hpb_dmae_async_reset(hpbdev, chan->request->async_reset);
		chan->xmit_shift =
			(desc->hw.dcr == HPB_DMAE_DCR_SDHI_TX_MULTI ||
			 desc->hw.dcr == HPB_DMAE_DCR_SDHI_RX_MULTI) ? 2 : 1;
		hpb_dmae_chan_write(chan, HPB_DMAE_DSAR0, desc->hw.sar);
		hpb_dmae_chan_write(chan, HPB_DMAE_DDAR0, desc->hw.dar);
		hpb_dmae_chan_write(chan, HPB_DMAE_DTCR0,
				    desc->hw.tcr >> chan->xmit_shift);
		hpb_dmae_set_async_mode(hpbdev,
					chan->request->async_mode_mask,
					(desc->hw.dcr == chan->request->dcr_multi) ?
					HPB_DMAE_SDHI0_ASYNC_MULTI : 0);
		hpb_dmae_chan_write(chan, HPB_DMAE_DCR, desc->hw.dcr);
	}
	hpb_dmae_chan_write(chan, HPB_DMAE_DCMDR, HPB_DMAE_DCMDR_DMEN);
}

static bool hpb_dmae_desc_completed(struct shdma_chan *schan,
				    struct shdma_desc *sdesc)
{
	struct hpb_dmae_chan *chan = to_chan(schan);
	struct hpb_dmae_device *hpbdev = to_dev(schan);
	unsigned long flags;
	bool completed;

	spin_lock_irqsave(&hpbdev->arb_lock, flags);
	completed = hpbdev->active_chan == chan && chan->irq_completed;
	if (completed) {
		chan->irq_completed = false;
		if (sdesc->chunks == 1 && list_is_last(&sdesc->node,
							      &schan->ld_queue)) {
			if (hpbdev->active_chan == chan)
				hpbdev->active_chan = NULL;
			if (hpbdev->reserved_chan == chan)
				hpbdev->reserved_chan = NULL;
		}
	}
	spin_unlock_irqrestore(&hpbdev->arb_lock, flags);

	return completed;
}

static bool hpb_dmae_chan_irq(struct shdma_chan *schan, int irq)
{
	struct hpb_dmae_chan *chan = to_chan(schan);
	struct hpb_dmae_device *hpbdev = to_dev(schan);
	unsigned long flags;
	bool completed = false;

	(void)irq;

	spin_lock_irqsave(&hpbdev->arb_lock, flags);
	if (hpbdev->active_chan == chan &&
	    hpb_dmae_irq_status(hpbdev, chan->request->dma_ch)) {
		hpb_dmae_irq_clear(hpbdev, chan->request->dma_ch);
		chan->irq_completed = true;
		completed = true;
	}
	spin_unlock_irqrestore(&hpbdev->arb_lock, flags);

	return completed;
}

static size_t hpb_dmae_get_partial(struct shdma_chan *schan,
				   struct shdma_desc *sdesc)
{
	struct hpb_desc *desc = to_desc(sdesc);
	struct hpb_dmae_chan *chan = to_chan(schan);
	u32 remaining = hpb_dmae_chan_read(chan, HPB_DMAE_DTCR0);

	return (desc->hw.tcr - (remaining << chan->xmit_shift));
}

static int hpb_dmae_set_slave(struct shdma_chan *schan, int request_id,
			      dma_addr_t slave_addr, bool try)
{
	struct hpb_dmae_chan *chan = to_chan(schan);
	struct hpb_dmae_device *hpbdev = to_dev(schan);
	const struct hpb_dmae_request *request;

	request = hpb_dmae_find_request(hpbdev, request_id);
	dev_dbg(schan->dev, "set_slave id=%d request=%d try=%d addr=%pad\n",
		schan->id, request_id, try, &slave_addr);
	if (!request || request_id != schan->id)
		return -ENODEV;

	/* shdma-base requires distinct logical slave IDs for the two aliases. */
	schan->slave_id = request_id;
	if (try)
		return 0;

	if (slave_addr && slave_addr != request->addr)
		return -EINVAL;

	chan->request = request;
	chan->slave_addr = request->addr;

	if (!chan->irq_requested) {
		int ret = shdma_request_irq(schan, hpbdev->irq, IRQF_SHARED,
					    chan->dev_id);

		if (ret < 0) {
			dev_dbg(schan->dev, "request=%d IRQ request failed: %d\n",
				request_id, ret);
			return ret;
		}
		chan->irq_requested = true;
	}

	hpb_dmae_irq_enable(hpbdev, request->dma_ch);
	dev_dbg(schan->dev, "request=%d mapped to physical ch%u\n",
		request_id, request->dma_ch);
	return 0;
}

static int hpb_dmae_setup_xfer(struct shdma_chan *schan, int request_id)
{
	(void)schan;
	(void)request_id;
	return 0;
}

static struct shdma_desc *hpb_dmae_embedded_desc(void *buf, int i)
{
	return &((struct hpb_desc *)buf)[i].shdma_desc;
}

static const struct shdma_ops hpb_dmae_ops = {
	.desc_completed = hpb_dmae_desc_completed,
	.halt_channel = hpb_dmae_halt,
	.channel_busy = hpb_dmae_channel_busy,
	.slave_addr = hpb_dmae_slave_addr,
	.desc_setup = hpb_dmae_desc_setup,
	.set_slave = hpb_dmae_set_slave,
	.setup_xfer = hpb_dmae_setup_xfer,
	.start_xfer = hpb_dmae_start_xfer,
	.embedded_desc = hpb_dmae_embedded_desc,
	.chan_irq = hpb_dmae_chan_irq,
	.get_partial = hpb_dmae_get_partial,
};

static struct dma_async_tx_descriptor *
hpb_dmae_prep_slave_sg(struct dma_chan *dma_chan, struct scatterlist *sgl,
		       unsigned int sg_len,
		       enum dma_transfer_direction direction,
		       unsigned long flags, void *context)
{
	struct hpb_dmae_chan *chan = to_chan(to_shdma_chan(dma_chan));
	struct hpb_dmae_device *hpbdev = to_dev(&chan->shdma_chan);
	struct scatterlist *sg;
	unsigned long irq_flags;
	size_t total_len = 0;
	unsigned int i;
	struct dma_async_tx_descriptor *desc;

	dev_dbg(chan->shdma_chan.dev, "prep id=%d direction=%d sg=%u\n",
		chan->shdma_chan.id, direction, sg_len);
	if (direction != DMA_MEM_TO_DEV && direction != DMA_DEV_TO_MEM) {
		dev_dbg(chan->shdma_chan.dev, "prep rejected unsupported direction\n");
		return NULL;
	}
	if ((chan->shdma_chan.id == HPB_DMAE_SDHI_TX &&
	     direction != DMA_MEM_TO_DEV) ||
	    (chan->shdma_chan.id == HPB_DMAE_SDHI_RX &&
	     direction != DMA_DEV_TO_MEM)) {
		dev_dbg(chan->shdma_chan.dev, "prep rejected channel direction mismatch\n");
		return NULL;
	}

	for_each_sg(sgl, sg, sg_len, i)
		total_len += sg_dma_len(sg);
	WARN_ON_ONCE(!total_len || total_len % 512);

	spin_lock_irqsave(&hpbdev->arb_lock, irq_flags);
	if (hpbdev->reserved_chan || hpbdev->active_chan) {
		dev_dbg(chan->shdma_chan.dev,
			"prep rejected reserved=%d active=%d DMSTS=%#x\n",
			hpbdev->reserved_chan ? hpbdev->reserved_chan->shdma_chan.id : -1,
			hpbdev->active_chan ? hpbdev->active_chan->shdma_chan.id : -1,
			hpb_dmae_chan_read(chan, HPB_DMAE_DSTSR));
		spin_unlock_irqrestore(&hpbdev->arb_lock, irq_flags);
		dev_err_ratelimited(chan->shdma_chan.dev,
			"SDHI0 physical channel %u is busy; rejecting request\n",
			HPB_DMAE_SDHI0_CH);
		return NULL;
	}

	hpbdev->reserved_chan = chan;
	chan->irq_completed = false;
	chan->setup_first = true;
	/* The SDHI client sends only 512-byte block requests to this provider. */
	chan->transfer_dcr = total_len > 512 ?
		chan->request->dcr_multi : chan->request->dcr_single;
	dev_dbg(chan->shdma_chan.dev,
		"prep accepted id=%d direction=%d bytes=%zu physical=ch%u DCR=%#x DMSTS=%#x\n",
		chan->shdma_chan.id, direction, total_len,
		chan->request->dma_ch, chan->transfer_dcr,
		hpb_dmae_chan_read(chan, HPB_DMAE_DSTSR));
	spin_unlock_irqrestore(&hpbdev->arb_lock, irq_flags);

	desc = hpbdev->prep_slave_sg(dma_chan, sgl, sg_len, direction,
				     flags, context);
	if (!desc) {
		dev_dbg(chan->shdma_chan.dev,
			"prep shdma returned NULL id=%d direction=%d bytes=%zu\n",
			chan->shdma_chan.id, direction, total_len);
		spin_lock_irqsave(&hpbdev->arb_lock, irq_flags);
		chan->setup_first = false;
		if (hpbdev->reserved_chan == chan &&
		    hpbdev->active_chan != chan)
			hpbdev->reserved_chan = NULL;
		spin_unlock_irqrestore(&hpbdev->arb_lock, irq_flags);
	} else {
		dev_dbg(chan->shdma_chan.dev, "prep descriptor accepted id=%d\n",
			chan->shdma_chan.id);
	}

	return desc;
}

static void hpb_dmae_halt_device(struct hpb_dmae_device *hpbdev)
{
	iowrite32(HPB_DMAE_DCMDR_DQSPD, hpbdev->chan_reg + HPB_DMAE_DCMDR);
}

static int hpb_dmae_chan_probe(struct hpb_dmae_device *hpbdev,
			       unsigned int id)
{
	struct hpb_dmae_chan *chan;
	struct shdma_chan *schan;

	chan = devm_kzalloc(hpbdev->shdma_dev.dma_dev.dev,
			    sizeof(*chan), GFP_KERNEL);
	if (!chan)
		return -ENOMEM;

	schan = &chan->shdma_chan;
	schan->max_xfer_len = HPB_DMA_TCR_MAX;
	shdma_chan_probe(&hpbdev->shdma_dev, schan, id);
	schan->hw_req = id;
	schan->real_slave_id = id;
	schan->slave_id = id;
	chan->base = hpbdev->chan_reg +
		HPB_DMAE_CHAN(hpbdev->of_data->requests[id].dma_ch);
	snprintf(chan->dev_id, sizeof(chan->dev_id), "hpb-dma.%u", id);

	return 0;
}

static int hpb_dmae_probe(struct platform_device *pdev)
{
	const struct hpb_dmae_of_data *of_data;
	struct hpb_dmae_device *hpbdev;
	struct dma_device *dma_dev;
	unsigned int i;
	int ret;

	dev_info(&pdev->dev, "probe started\n");
	of_data = device_get_match_data(&pdev->dev);
	if (!of_data || !of_data->num_channels)
		return dev_err_probe(&pdev->dev, -ENODEV,
				     "missing HPB device data\n");

	hpbdev = devm_kzalloc(&pdev->dev, sizeof(*hpbdev), GFP_KERNEL);
	if (!hpbdev)
		return dev_err_probe(&pdev->dev, -ENOMEM,
				     "cannot allocate HPB device\n");

	hpbdev->of_data = of_data;
	hpbdev->chan_reg = devm_platform_ioremap_resource_byname(pdev,
								 "channels");
	if (IS_ERR(hpbdev->chan_reg))
		return dev_err_probe(&pdev->dev, PTR_ERR(hpbdev->chan_reg),
				     "cannot map channels resource\n");
	hpbdev->comm_reg = devm_platform_ioremap_resource_byname(pdev,
								 "common");
	if (IS_ERR(hpbdev->comm_reg))
		return dev_err_probe(&pdev->dev, PTR_ERR(hpbdev->comm_reg),
				     "cannot map common resource\n");
	hpbdev->reset_reg = devm_platform_ioremap_resource_byname(pdev,
								 "async-reset");
	if (IS_ERR(hpbdev->reset_reg))
		return dev_err_probe(&pdev->dev, PTR_ERR(hpbdev->reset_reg),
				     "cannot map async-reset resource\n");
	hpbdev->mode_reg = devm_platform_ioremap_resource_byname(pdev,
								 "async-mode");
	if (IS_ERR(hpbdev->mode_reg))
		return dev_err_probe(&pdev->dev, PTR_ERR(hpbdev->mode_reg),
				     "cannot map async-mode resource\n");

	hpbdev->irq = platform_get_irq(pdev, 0);
	if (hpbdev->irq < 0)
		return dev_err_probe(&pdev->dev, hpbdev->irq,
				     "cannot get channel IRQ\n");

	spin_lock_init(&hpbdev->reg_lock);
	spin_lock_init(&hpbdev->arb_lock);

	pm_runtime_enable(&pdev->dev);
	ret = pm_runtime_get_sync(&pdev->dev);
	if (ret < 0) {
		dev_err(&pdev->dev, "runtime PM get failed: %d\n", ret);
		pm_runtime_put_noidle(&pdev->dev);
		pm_runtime_disable(&pdev->dev);
		return ret;
	}

	pm_runtime_put(&pdev->dev);

	dma_dev = &hpbdev->shdma_dev.dma_dev;
	dma_cap_set(DMA_SLAVE, dma_dev->cap_mask);
	dma_dev->src_addr_widths = BIT(DMA_SLAVE_BUSWIDTH_2_BYTES) |
		BIT(DMA_SLAVE_BUSWIDTH_4_BYTES);
	dma_dev->dst_addr_widths = BIT(DMA_SLAVE_BUSWIDTH_2_BYTES) |
		BIT(DMA_SLAVE_BUSWIDTH_4_BYTES);
	dma_dev->directions = BIT(DMA_MEM_TO_DEV) | BIT(DMA_DEV_TO_MEM);
	dma_dev->residue_granularity = DMA_RESIDUE_GRANULARITY_DESCRIPTOR;

	hpbdev->shdma_dev.ops = &hpb_dmae_ops;
	hpbdev->shdma_dev.desc_size = sizeof(struct hpb_desc);
	ret = shdma_init(&pdev->dev, &hpbdev->shdma_dev,
			 of_data->num_channels);
	if (ret < 0)
		goto err_pm;

	for (i = 0; i < of_data->num_channels; i++) {
		ret = hpb_dmae_chan_probe(hpbdev, i);
		if (ret < 0)
			goto err_channels;
	}

	hpbdev->prep_slave_sg = dma_dev->device_prep_slave_sg;
	dma_dev->device_prep_slave_sg = hpb_dmae_prep_slave_sg;
	platform_set_drvdata(pdev, hpbdev);

	ret = dma_async_device_register(dma_dev);
	if (ret < 0)
		goto err_channels;

	ret = of_dma_controller_register(pdev->dev.of_node,
					 of_dma_xlate_by_chan_id, dma_dev);
	if (ret < 0) {
		dma_async_device_unregister(dma_dev);
		goto err_channels;
	}

	dev_info(&pdev->dev,
		 "registered %u logical channels on physical ch%u\n",
		 of_data->num_channels, HPB_DMAE_SDHI0_CH);
	return 0;

err_channels:
	dev_err_probe(&pdev->dev, ret, "cannot register HPB DMA channels\n");
	shdma_cleanup(&hpbdev->shdma_dev);
err_pm:
	pm_runtime_disable(&pdev->dev);
	return ret;
}

static void hpb_dmae_remove(struct platform_device *pdev)
{
	struct hpb_dmae_device *hpbdev = platform_get_drvdata(pdev);
	struct shdma_chan *schan;
	int i;

	of_dma_controller_free(pdev->dev.of_node);
	dma_async_device_unregister(&hpbdev->shdma_dev.dma_dev);
	pm_runtime_disable(&pdev->dev);
	shdma_for_each_chan(schan, &hpbdev->shdma_dev, i)
		shdma_chan_remove(schan);
	shdma_cleanup(&hpbdev->shdma_dev);
}

static void hpb_dmae_shutdown(struct platform_device *pdev)
{
	struct hpb_dmae_device *hpbdev = platform_get_drvdata(pdev);

	hpb_dmae_halt_device(hpbdev);
}

static const struct of_device_id hpb_dmae_of_match[] = {
	{ .compatible = "renesas,rcar-hpb-dmac-r8a7778",
	  .data = &r8a7778_hpb_dmae_data },
	{ }
};
MODULE_DEVICE_TABLE(of, hpb_dmae_of_match);

static struct platform_driver hpb_dmae_driver = {
	.probe = hpb_dmae_probe,
	.remove_new = hpb_dmae_remove,
	.shutdown = hpb_dmae_shutdown,
	.driver = {
		.name = "rcar-hpb-dmac",
		.of_match_table = hpb_dmae_of_match,
	},
};
module_platform_driver(hpb_dmae_driver);

MODULE_AUTHOR("Max Filippov <max.filippov@cogentembedded.com>");
MODULE_DESCRIPTION("Renesas R-Car HPB-DMAC driver");
MODULE_LICENSE("GPL");
