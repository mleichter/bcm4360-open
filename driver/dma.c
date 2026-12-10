// SPDX-License-Identifier: GPL-2.0-only
/*
 * DMA engines (spec: bring-up.md phase 8c).
 *
 * Bring-up stage: the rings are allocated and the engines enabled, but no
 * receive buffer is posted and no frame is queued. The RX pointer is set to
 * the start of the ring, which leaves the ring empty, so the hardware has
 * nothing to write to.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>

#include "bcm4360.h"

static int bcm4360_ring_alloc(struct bcm4360_dev *dev, struct bcm4360_ring *r)
{
	/*
	 * Coherent allocations are aligned to their size rounded up to a page
	 * order, so 8 KiB rings get the 8 KiB alignment seen in the trace.
	 */
	r->cpu = dmam_alloc_coherent(&dev->pdev->dev, BCM4360_RING_BYTES,
				     &r->dma, GFP_KERNEL);
	if (!r->cpu)
		return -ENOMEM;
	if (r->dma & (BCM4360_RING_BYTES - 1)) {
		dev_err(&dev->pdev->dev, "ring at %pad not 8 KiB aligned\n", &r->dma);
		return -EINVAL;
	}
	return 0;
}

int bcm4360_dma_init(struct bcm4360_dev *dev)
{
	int i, err;

	/* Ring addresses are programmed as 32-bit low word plus flag word. */
	err = dma_set_mask_and_coherent(&dev->pdev->dev, DMA_BIT_MASK(32));
	if (err)
		return err;
	for (i = 0; i < BCM4360_TX_RINGS; i++) {
		err = bcm4360_ring_alloc(dev, &dev->tx[i]);
		if (err)
			return err;
	}
	err = bcm4360_ring_alloc(dev, &dev->rx);
	if (err)
		return err;

	pci_set_master(dev->pdev);
	dev->state = BCM4360_DMA_ON;

	for (i = 0; i < BCM4360_TX_RINGS; i++) {
		u16 e = D11_DMA_TX(i);

		d11_write32(dev, e + DMA_CTL, DMA_TX_CTL_INIT);
		d11_write32(dev, e + DMA_ADDR_LO, lower_32_bits(dev->tx[i].dma));
		d11_write32(dev, e + DMA_ADDR_HI, DMA_ADDR_HI_PCIE);
		d11_write32(dev, e + DMA_CTL, DMA_TX_CTL_ON);
	}
	d11_write32(dev, D11_DMA_RX + DMA_ADDR_LO, lower_32_bits(dev->rx.dma));
	d11_write32(dev, D11_DMA_RX + DMA_ADDR_HI, DMA_ADDR_HI_PCIE);
	d11_write32(dev, D11_DMA_RX + DMA_CTL, DMA_RX_CTL_ON);
	d11_write32(dev, D11_DMA_RX + DMA_RXPTR, lower_32_bits(dev->rx.dma));

	for (i = 0; i < BCM4360_TX_RINGS; i++)
		dev_info(&dev->pdev->dev, "dma tx%d: ctl %08x ring %08x/%08x\n", i,
			 d11_read32(dev, D11_DMA_TX(i) + DMA_CTL),
			 d11_read32(dev, D11_DMA_TX(i) + DMA_ADDR_LO),
			 d11_read32(dev, D11_DMA_TX(i) + DMA_ADDR_HI));
	dev_info(&dev->pdev->dev, "dma rx: ctl %08x ring %08x/%08x ptr %08x\n",
		 d11_read32(dev, D11_DMA_RX + DMA_CTL),
		 d11_read32(dev, D11_DMA_RX + DMA_ADDR_LO),
		 d11_read32(dev, D11_DMA_RX + DMA_ADDR_HI),
		 d11_read32(dev, D11_DMA_RX + DMA_RXPTR));
	return 0;
}

/* Disable all engines; the rings are freed by devres after remove. */
void bcm4360_dma_stop(struct bcm4360_dev *dev)
{
	int i;

	for (i = 0; i < BCM4360_TX_RINGS; i++)
		d11_write32(dev, D11_DMA_TX(i) + DMA_CTL, 0);
	d11_write32(dev, D11_DMA_RX + DMA_CTL, 0);
	udelay(100);
	pci_clear_master(dev->pdev);
	dev->state = BCM4360_PSM_RUNNING;
}
