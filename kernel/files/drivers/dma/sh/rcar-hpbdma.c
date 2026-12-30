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

#include "../dmaengine.h"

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
#define HPB_DMA_TCR_MAX		0x01000000
#define HPB_DMAE_SDHI0_CH	21
#define HPB_DMAE_SDHI0_TX_PORT	0x000c
#define HPB_DMAE_SDHI0_RX_PORT	0x0d00
#define HPB_DMAE_SDHI0_ADDR	0xffe4c030
/* WinCE SDHC.dll puts a runtime MmMapIoSpace VA in the HPB descriptor, while
 * other WinCE clients use the PA. Hardware semantics are unknown; the PA is
 * correct if this field is ignored, uses only low bits, or is translated.
 */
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
	struct dma_device serial;
	int serial_irq;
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
		.addr = HPB_DMAE_SDHI0_ADDR,
		.dptr = HPB_DMAE_SDHI0_TX_PORT,
		.async_reset = HPB_DMAE_SDHI0_ASYNC_RESET,
		.async_mode_mask = BIT(1),
		.dcr_single = HPB_DMAE_DCR_SDHI_TX_SINGLE,
		.dcr_multi = HPB_DMAE_DCR_SDHI_TX_MULTI,
	},
	{
		.request_id = HPB_DMAE_SDHI_RX,
		.dma_ch = HPB_DMAE_SDHI0_CH,
		.addr = HPB_DMAE_SDHI0_ADDR,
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
	unsigned long flags;

	spin_lock_irqsave(&hpbdev->reg_lock, flags);
	iowrite32(BIT(hw_ch), hpbdev->comm_reg + HPB_DMAE_DINTCR0);
	spin_unlock_irqrestore(&hpbdev->reg_lock, flags);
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

static void hpb_dmae_setup_desc(struct hpb_dmae_chan *chan,
				struct hpb_desc *desc)
{
	struct hpb_dmae_device *hpbdev = to_dev(&chan->shdma_chan);

	chan->xmit_shift =
		(desc->hw.dcr == HPB_DMAE_DCR_SDHI_TX_MULTI ||
		 desc->hw.dcr == HPB_DMAE_DCR_SDHI_RX_MULTI) ? 2 : 1;
	hpb_dmae_chan_write(chan, HPB_DMAE_DPTR, chan->request->dptr);
	hpb_dmae_chan_write(chan, HPB_DMAE_DSTPR, HPB_DMAE_DSTPR_DMSTP);
	hpb_dmae_async_reset(hpbdev, chan->request->async_reset);
	hpb_dmae_chan_write(chan, HPB_DMAE_DSAR0, desc->hw.sar);
	hpb_dmae_chan_write(chan, HPB_DMAE_DDAR0, desc->hw.dar);
	hpb_dmae_chan_write(chan, HPB_DMAE_DTCR0,
			    desc->hw.tcr >> chan->xmit_shift);
	/* WinCE sets ASYNCMDR bit 1 for the multi-block DCRs only. */
	hpb_dmae_set_async_mode(hpbdev, chan->request->async_mode_mask,
				(desc->hw.dcr == chan->request->dcr_multi) ?
				HPB_DMAE_SDHI0_ASYNC_MULTI : 0);
	hpb_dmae_chan_write(chan, HPB_DMAE_DCR, desc->hw.dcr);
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
	desc->plane_idx = 0;
	desc->preloaded = chan->setup_first;
	if (desc->preloaded) {
		chan->setup_first = false;
		hpb_dmae_setup_desc(chan, desc);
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

	if (!desc->preloaded)
		hpb_dmae_setup_desc(chan, desc);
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
	unsigned int i, j;

	for (i = 0; i < hpbdev->of_data->num_requests; i++) {
		const struct hpb_dmae_request *request =
			&hpbdev->of_data->requests[i];

		for (j = 0; j < i; j++) {
			if (hpbdev->of_data->requests[j].dma_ch == request->dma_ch)
				break;
		}
		if (j < i)
			continue;

		iowrite32(HPB_DMAE_DCMDR_DQSPD,
			  hpbdev->chan_reg + HPB_DMAE_CHAN(request->dma_ch) +
			  HPB_DMAE_DCMDR);
	}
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

/*
 * HSCIF uses independent physical channels. Keep the SDHI aliases and
 * shdma's whole-descriptor completion rules on their own DMA device.
 * Each serial channel accepts one outstanding descriptor.
 */
#define HSCIF_RX	16
#define HSCIF_TX	17
#define RX_PLANE	128
#define RX_RING		(2 * RX_PLANE)
#define DSTSR_NDP0	BIT(5)
#define DCMDR_DNXT	BIT(1)

struct hpb_serial {
	struct dma_chan chan;
	struct dma_async_tx_descriptor desc;
	struct hpb_dmae_device *hpb;
	void __iomem *base;
	struct tasklet_struct tasklet;
	unsigned int number;
	dma_addr_t addr;
	u32 length;
	u32 residue;
	bool submitted;
	bool running;
};

static struct hpb_serial *to_serial(struct dma_chan *chan)
{
	return container_of(chan, struct hpb_serial, chan);
}

static void serial_mask(struct hpb_serial *c, bool enable)
{
	void __iomem *reg = c->hpb->comm_reg + HPB_DMAE_DINTMR0;
	u32 mask;

	lockdep_assert_held(&c->hpb->reg_lock);
	mask = ioread32(reg);
	iowrite32(enable ? mask | BIT(c->number) : mask & ~BIT(c->number), reg);
}

static void serial_callback(struct tasklet_struct *t)
{
	struct hpb_serial *c = from_tasklet(c, t, tasklet);
	struct dmaengine_desc_callback cb;
	unsigned long flags;

	spin_lock_irqsave(&c->hpb->reg_lock, flags);
	if (!c->running) {
		spin_unlock_irqrestore(&c->hpb->reg_lock, flags);
		return;
	}
	dmaengine_desc_get_callback(&c->desc, &cb);
	if (c->number == HSCIF_TX) {
		dma_cookie_complete(&c->desc);
		c->running = false;
	}
	spin_unlock_irqrestore(&c->hpb->reg_lock, flags);
	dmaengine_desc_callback_invoke(&cb, NULL);
}

static irqreturn_t serial_irq(int irq, void *data)
{
	struct hpb_serial *c = data;
	struct hpb_dmae_device *hpb = c->hpb;
	unsigned long flags;
	u32 status, left;

	spin_lock_irqsave(&hpb->reg_lock, flags);
	if (!c->running || !hpb_dmae_irq_status(hpb, c->number)) {
		spin_unlock_irqrestore(&hpb->reg_lock, flags);
		return IRQ_NONE;
	}
	serial_mask(c, false);
	iowrite32(BIT(c->number), hpb->comm_reg + HPB_DMAE_DINTCR0);
	if (c->number == HSCIF_RX) {
		/* NDP identifies the NEXT plane. Sample both registers again
		 * if a full plane rolled over during the read. Idle IRQs leave
		 * the cursor inside the same plane.
		 */
		status = ioread32(c->base + HPB_DMAE_DSTSR);
		left = ioread32(c->base + HPB_DMAE_DTCSR);
		if ((status ^ ioread32(c->base + HPB_DMAE_DSTSR)) & DSTSR_NDP0) {
			status ^= DSTSR_NDP0;
			left = ioread32(c->base + HPB_DMAE_DTCSR);
		}
		c->residue = min_t(u32, left, RX_PLANE);
		if (!(status & DSTSR_NDP0))
			c->residue += RX_PLANE;
		iowrite32(DCMDR_DNXT, c->base + HPB_DMAE_DCMDR);
		serial_mask(c, true);
	} else {
		c->residue = 0;
	}
	tasklet_schedule(&c->tasklet);
	spin_unlock_irqrestore(&hpb->reg_lock, flags);
	return IRQ_HANDLED;
}

static dma_cookie_t serial_submit(struct dma_async_tx_descriptor *desc)
{
	struct hpb_serial *c = to_serial(desc->chan);
	unsigned long flags;
	dma_cookie_t cookie;

	spin_lock_irqsave(&c->hpb->reg_lock, flags);
	cookie = dma_cookie_assign(desc);
	c->submitted = true;
	spin_unlock_irqrestore(&c->hpb->reg_lock, flags);
	return cookie;
}

static struct dma_async_tx_descriptor *
serial_prepare(struct hpb_serial *c, dma_addr_t addr, size_t len,
	       unsigned long flags)
{
	if (READ_ONCE(c->submitted) || READ_ONCE(c->running) ||
	    !len || len > HPB_DMA_TCR_MAX ||
	    upper_32_bits(addr))
		return NULL;

	c->addr = addr;
	c->length = len;
	memset(&c->desc, 0, sizeof(c->desc));
	dma_async_tx_descriptor_init(&c->desc, &c->chan);
	c->desc.flags = flags;
	c->desc.tx_submit = serial_submit;
	return &c->desc;
}

static struct dma_async_tx_descriptor *
serial_cyclic(struct dma_chan *chan, dma_addr_t addr, size_t len, size_t period,
	      enum dma_transfer_direction dir, unsigned long flags)
{
	struct hpb_serial *c = to_serial(chan);

	if (c->number != HSCIF_RX || dir != DMA_DEV_TO_MEM ||
	    len != RX_RING || period != RX_PLANE)
		return NULL;
	return serial_prepare(c, addr, len, flags);
}

static struct dma_async_tx_descriptor *
serial_sg(struct dma_chan *chan, struct scatterlist *sg, unsigned int n,
	  enum dma_transfer_direction dir, unsigned long flags, void *ctx)
{
	struct hpb_serial *c = to_serial(chan);

	if (c->number != HSCIF_TX || dir != DMA_MEM_TO_DEV || n != 1)
		return NULL;
	return serial_prepare(c, sg_dma_address(sg), sg_dma_len(sg), flags);
}

static void serial_issue(struct dma_chan *chan)
{
	struct hpb_serial *c = to_serial(chan);
	unsigned long flags;
	void __iomem *base = c->base;
	int i;

	spin_lock_irqsave(&c->hpb->reg_lock, flags);
	if (!c->submitted)
		goto out;
	c->submitted = false;
	c->running = true;
	c->residue = c->length;
	serial_mask(c, false);
	iowrite32(BIT(c->number), c->hpb->comm_reg + HPB_DMAE_DINTCR0);
	if (c->number == HSCIF_RX) {
		for (i = 0; i < 2; i++) {
			void __iomem *plane = base + i * 12;

			iowrite32(0xffe48014, plane + HPB_DMAE_DSAR0);
			iowrite32(c->addr + i * RX_PLANE, plane + HPB_DMAE_DDAR0);
			iowrite32(RX_PLANE, plane + HPB_DMAE_DTCR0);
		}
	} else {
		iowrite32(c->addr, base + HPB_DMAE_DSAR0);
		iowrite32(0xffe4800c, base + HPB_DMAE_DDAR0);
		iowrite32(c->length, base + HPB_DMAE_DTCR0);
	}
	iowrite32(0, base + HPB_DMAE_DPTR);
	iowrite32(c->number == HSCIF_RX ? 0x52000 : 0x20, base + HPB_DMAE_DCR);
	/* The short TX can finish before DMEN returns. DINTSR latches
	 * completion even while the common interrupt mask is clear.
	 */
	dma_wmb();
	iowrite32(HPB_DMAE_DCMDR_DMEN, base + HPB_DMAE_DCMDR);
	serial_mask(c, true);
out:
	spin_unlock_irqrestore(&c->hpb->reg_lock, flags);
}

static enum dma_status serial_status(struct dma_chan *chan, dma_cookie_t cookie,
				     struct dma_tx_state *state)
{
	struct hpb_serial *c = to_serial(chan);
	enum dma_status status;
	unsigned long flags;

	spin_lock_irqsave(&c->hpb->reg_lock, flags);
	status = dma_cookie_status(chan, cookie, state);
	if (state && status == DMA_IN_PROGRESS)
		dma_set_residue(state, c->residue);
	spin_unlock_irqrestore(&c->hpb->reg_lock, flags);
	return status;
}

static int serial_terminate(struct dma_chan *chan)
{
	struct hpb_serial *c = to_serial(chan);
	unsigned long flags;

	spin_lock_irqsave(&c->hpb->reg_lock, flags);
	serial_mask(c, false);
	if (c->running) {
		iowrite32(HPB_DMAE_DCMDR_DQEND, c->base + HPB_DMAE_DCMDR);
		iowrite32(HPB_DMAE_DSTPR_DMSTP, c->base + HPB_DMAE_DSTPR);
	}
	iowrite32(BIT(c->number), c->hpb->comm_reg + HPB_DMAE_DINTCR0);
	c->running = false;
	c->submitted = false;
	spin_unlock_irqrestore(&c->hpb->reg_lock, flags);
	return 0;
}

static void serial_sync(struct dma_chan *chan)
{
	struct hpb_serial *c = to_serial(chan);

	synchronize_irq(c->hpb->serial_irq);
	tasklet_kill(&c->tasklet);
}

static void serial_free(struct dma_chan *chan)
{
	serial_terminate(chan);
	serial_sync(chan);
}

static struct dma_chan *hpb_xlate(struct of_phandle_args *spec, struct of_dma *ofdma)
{
	struct hpb_dmae_device *hpb = ofdma->of_dma_data;
	struct dma_chan *chan;

	if (spec->args_count != 1)
		return NULL;
	if (spec->args[0] < 2) {
		struct of_dma sdhi = { .of_dma_data = &hpb->shdma_dev.dma_dev };

		return of_dma_xlate_by_chan_id(spec, &sdhi);
	}
	list_for_each_entry(chan, &hpb->serial.channels, device_node)
		if (to_serial(chan)->number == spec->args[0])
			return dma_get_slave_channel(chan);
	return NULL;
}

static int hpb_serial_register(struct platform_device *pdev,
			       struct hpb_dmae_device *hpb)
{
	struct dma_device *d = &hpb->serial;
	int i, ret;

	INIT_LIST_HEAD(&d->channels);
	hpb->serial_irq = -ENXIO;
	if (of_property_match_string(pdev->dev.of_node, "interrupt-names",
				     "channel16-17") < 0)
		return 0;
	hpb->serial_irq = platform_get_irq_byname(pdev, "channel16-17");
	if (hpb->serial_irq < 0)
		return hpb->serial_irq;

	d->dev = &pdev->dev;
	dma_cap_set(DMA_SLAVE, d->cap_mask);
	dma_cap_set(DMA_CYCLIC, d->cap_mask);
	dma_cap_set(DMA_PRIVATE, d->cap_mask);
	d->src_addr_widths = BIT(DMA_SLAVE_BUSWIDTH_1_BYTE);
	d->dst_addr_widths = BIT(DMA_SLAVE_BUSWIDTH_1_BYTE);
	d->directions = BIT(DMA_MEM_TO_DEV) | BIT(DMA_DEV_TO_MEM);
	d->residue_granularity = DMA_RESIDUE_GRANULARITY_BURST;
	d->device_prep_slave_sg = serial_sg;
	d->device_prep_dma_cyclic = serial_cyclic;
	d->device_issue_pending = serial_issue;
	d->device_tx_status = serial_status;
	d->device_terminate_all = serial_terminate;
	d->device_synchronize = serial_sync;
	d->device_free_chan_resources = serial_free;
	for (i = HSCIF_RX; i <= HSCIF_TX; i++) {
		struct hpb_serial *c = devm_kzalloc(d->dev, sizeof(*c), GFP_KERNEL);

		if (!c)
			return -ENOMEM;
		c->number = i;
		c->base = hpb->chan_reg + HPB_DMAE_CHAN(i);
		c->hpb = hpb;
		c->chan.device = d;
		dma_cookie_init(&c->chan);
		tasklet_setup(&c->tasklet, serial_callback);
		list_add_tail(&c->chan.device_node, &d->channels);
		ret = devm_request_irq(d->dev, hpb->serial_irq, serial_irq,
				       IRQF_SHARED, "hpb-hscif", c);
		if (ret)
			return ret;
	}
	return dma_async_device_register(d);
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

	ret = hpb_serial_register(pdev, hpbdev);
	if (ret) {
		dma_async_device_unregister(dma_dev);
		goto err_channels;
	}
	ret = of_dma_controller_register(pdev->dev.of_node, hpb_xlate, hpbdev);
	if (ret < 0) {
		if (hpbdev->serial_irq >= 0)
			dma_async_device_unregister(&hpbdev->serial);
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
	if (hpbdev->serial_irq >= 0)
		dma_async_device_unregister(&hpbdev->serial);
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
