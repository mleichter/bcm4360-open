// SPDX-License-Identifier: GPL-2.0-only
/*
 * Receive path (spec: rx.md): RX ring management shared by the polling
 * test (stage 15) and the interrupt-driven mac80211 path (mac80211.c).
 * The test logs only statistics and RX headers: no addresses or frame
 * bodies.
 */
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/jiffies.h>
#include <linux/unaligned.h>

#include "bcm4360.h"

#define RX_HDR_LOG	8		/* headers logged in full (test) */
#define RX_HDR_LEN	24		/* bytes of RX header the hardware writes */

#define RXDESC_EOT	BIT(28)

#define DMA_RXSTAT0	0x10		/* status 0, relative to the engine */
#define  RXSTAT0_CURR	0x1fff
#define  RXSTAT0_STATE	0xf0000000

/* --- ring --- */

static void rx_desc_set(struct bcm4360_dev *dev, unsigned int i)
{
	__le32 *d = (__le32 *)dev->rx.cpu + 4 * i;

	memset(dev->rxbuf[i], 0, 4);
	d[0] = cpu_to_le32(i == BCM4360_RX_BUFS - 1 ? RXDESC_EOT : 0);
	d[1] = cpu_to_le32(BCM4360_RX_BUF_SIZE & 0x7fff);
	d[2] = cpu_to_le32(lower_32_bits(dev->rxbuf_dma[i]));
	d[3] = cpu_to_le32(DMA_ADDR_HI_PCIE);
}

static void rx_post_upto(struct bcm4360_dev *dev, unsigned int slot)
{
	wmb();	/* descriptors and zeroed buffers before the pointer */
	d11_write32(dev, D11_DMA_RX + DMA_RXPTR,
		    lower_32_bits(dev->rx.dma) + 16 * slot);
}

/*
 * rx.md: (re)start the RX engine at the first descriptor and post all but
 * one buffer. The MAC must not be enabled.
 */
int bcm4360_rx_ring_start(struct bcm4360_dev *dev)
{
	unsigned int i;

	for (i = 0; i < BCM4360_RX_BUFS; i++) {
		if (!dev->rxbuf[i]) {
			dev->rxbuf[i] = dmam_alloc_coherent(&dev->pdev->dev,
							    BCM4360_RX_BUF_SIZE,
							    &dev->rxbuf_dma[i],
							    GFP_KERNEL);
			if (!dev->rxbuf[i])
				return -ENOMEM;
		}
		rx_desc_set(dev, i);
	}

	/* disable, wait until the engine reports "disabled", re-enable */
	d11_write32(dev, D11_DMA_RX + DMA_CTL, 0);
	for (i = 0; i < 1000; i++) {
		if (!(d11_read32(dev, D11_DMA_RX + DMA_RXSTAT0) & RXSTAT0_STATE))
			break;
		udelay(10);
	}
	d11_write32(dev, D11_DMA_RX + DMA_ADDR_LO, lower_32_bits(dev->rx.dma));
	d11_write32(dev, D11_DMA_RX + DMA_ADDR_HI, DMA_ADDR_HI_PCIE);
	d11_write32(dev, D11_DMA_RX + DMA_CTL, DMA_RX_CTL_ON);

	dev->rx_rd = 0;
	dev->rx_wr = BCM4360_RX_BUFS - 1;
	rx_post_upto(dev, dev->rx_wr);
	return 0;
}

/*
 * Hand every filled buffer to @cb, then post it again. Returns the number
 * of buffers processed, or -EIO if the hardware position is implausible.
 */
int bcm4360_rx_poll(struct bcm4360_dev *dev,
		    void (*cb)(struct bcm4360_dev *dev, const u8 *buf, void *ctx),
		    void *ctx)
{
	u32 st = d11_read32(dev, D11_DMA_RX + DMA_RXSTAT0);
	unsigned int cur = ((st & RXSTAT0_CURR) -
			    (lower_32_bits(dev->rx.dma) & RXSTAT0_CURR)) / 16;
	int n = 0;

	if (cur >= BCM4360_RX_BUFS)
		return -EIO;
	if (cur == dev->rx_rd)
		return 0;
	rmb();	/* buffer contents after the status read */
	while (dev->rx_rd != cur) {
		cb(dev, dev->rxbuf[dev->rx_rd], ctx);
		dev->rx_rd = (dev->rx_rd + 1) % BCM4360_RX_BUFS;
		/* free slots run from rx_wr to rx_rd - 1: post rx_wr */
		rx_desc_set(dev, dev->rx_wr);
		dev->rx_wr = (dev->rx_wr + 1) % BCM4360_RX_BUFS;
		n++;
	}
	rx_post_upto(dev, dev->rx_wr);
	return n;
}

/*
 * rx.md "Buffer contents": locate the 802.11 frame (including its FCS).
 * Returns false for buffers that do not hold one complete frame.
 */
bool bcm4360_rx_frame(const u8 *buf, const u8 **frame, unsigned int *len)
{
	u16 n = get_unaligned_le16(buf);
	unsigned int pad = get_unaligned_le16(buf + 0x10) & BIT(2) ? 2 : 0;

	if (BCM4360_RX_OFFSET + n > BCM4360_RX_BUF_SIZE ||
	    n < pad + BCM4360_RX_PLCP_LEN + 10 + 4)
		return false;
	*frame = buf + BCM4360_RX_OFFSET + pad + BCM4360_RX_PLCP_LEN;
	*len = n - pad - BCM4360_RX_PLCP_LEN;
	return true;
}

/* --- MAC enable / suspend (rx.md "MAC control bits") --- */

void bcm4360_mac_enable(struct bcm4360_dev *dev)
{
	u32 f = dev->hw ? dev->rx_filter : MACCTL_PROMISC;

	bcm4360_macctl_mod(dev, MACCTL_PROMISC | MACCTL_BCN_ALL | MACCTL_ENABLED,
			   f | MACCTL_ENABLED);
	d11_write32(dev, D11_IRQ_REASON, IRQ_MAC_SUSPENDED);
	d11_read32(dev, D11_IRQ_REASON);
}

int bcm4360_mac_suspend(struct bcm4360_dev *dev)
{
	unsigned int i;

	bcm4360_macctl_mod(dev, MACCTL_ENABLED, 0);
	for (i = 0; i < 2000; i++) {
		if (d11_read32(dev, D11_IRQ_REASON) & IRQ_MAC_SUSPENDED)
			return 0;
		udelay(10);
	}
	dev_warn(&dev->pdev->dev, "MAC did not suspend (irq reason %08x)\n",
		 d11_read32(dev, D11_IRQ_REASON));
	return -ETIMEDOUT;
}

/* --- stage 15: polling test --- */

struct rx_stats {
	unsigned int frames, multi, fcs_ok, fcs_bad, st1_bad, pad, phy_drop;
	unsigned int mgmt, ctrl, data, beacon, probe_resp, probe_req;
	u16 chanspec[4];
	unsigned int nchan;
};

static void rx_account(struct bcm4360_dev *dev, const u8 *buf, void *ctx)
{
	struct rx_stats *s = ctx;
	u16 phy0 = get_unaligned_le16(buf + 0x04);
	u16 st1 = get_unaligned_le16(buf + 0x10);
	u16 cs = get_unaligned_le16(buf + 0x16);
	const u8 *f;
	unsigned int len, i;
	u16 fc;

	s->frames++;
	if (s->frames <= RX_HDR_LOG)
		dev_info(&dev->pdev->dev, "rx hdr %u: %*ph\n", s->frames,
			 RX_HDR_LEN, buf);
	if (st1 & BIT(2))
		s->pad++;
	if (st1 & BIT(0))
		s->st1_bad++;
	if (phy0 & 0x0310)
		s->phy_drop++;
	for (i = 0; i < s->nchan && s->chanspec[i] != cs; i++)
		;
	if (i == s->nchan && i < ARRAY_SIZE(s->chanspec))
		s->chanspec[s->nchan++] = cs;

	if (!bcm4360_rx_frame(buf, &f, &len)) {
		s->multi++;
		return;
	}
	if ((~crc32_le(~0, f, len - 4)) == get_unaligned_le32(f + len - 4))
		s->fcs_ok++;
	else
		s->fcs_bad++;

	fc = get_unaligned_le16(f);
	switch ((fc >> 2) & 3) {
	case 0:
		s->mgmt++;
		if ((fc & 0xf0) == 0x80)
			s->beacon++;
		else if ((fc & 0xf0) == 0x50)
			s->probe_resp++;
		else if ((fc & 0xf0) == 0x40)
			s->probe_req++;
		break;
	case 1:
		s->ctrl++;
		break;
	case 2:
		s->data++;
		break;
	}
}

/* rx.md: post buffers, enable the MAC, poll for @ms milliseconds */
int bcm4360_rx_test(struct bcm4360_dev *dev, unsigned int ms)
{
	struct rx_stats s = {};
	unsigned long end;
	unsigned int polls = 0;
	int err;

	err = bcm4360_rx_ring_start(dev);
	if (err)
		return err;
	bcm4360_mac_enable(dev);
	dev_info(&dev->pdev->dev, "rx: %u buffers posted, macctl %08x, rx status %08x\n",
		 BCM4360_RX_BUFS - 1, d11_read32(dev, D11_MACCTL),
		 d11_read32(dev, D11_DMA_RX + DMA_RXSTAT0));

	end = jiffies + msecs_to_jiffies(ms);
	while (time_before(jiffies, end)) {
		if (bcm4360_rx_poll(dev, rx_account, &s) < 0) {
			dev_err(&dev->pdev->dev, "rx: status %08x out of range\n",
				d11_read32(dev, D11_DMA_RX + DMA_RXSTAT0));
			break;
		}
		polls++;
		usleep_range(2000, 4000);
	}
	bcm4360_mac_suspend(dev);

	dev_info(&dev->pdev->dev,
		 "rx: %u ms, %u polls, %u frames (%u too long), FCS ok %u/%u, rxstatus1 bit0 %u, pad %u, phy drop bits %u\n",
		 ms, polls, s.frames, s.multi, s.fcs_ok, s.fcs_ok + s.fcs_bad,
		 s.st1_bad, s.pad, s.phy_drop);
	dev_info(&dev->pdev->dev,
		 "rx: mgmt %u (beacon %u, probe resp %u, probe req %u), ctrl %u, data %u; chanspecs %04x %04x %04x %04x; status %08x\n",
		 s.mgmt, s.beacon, s.probe_resp, s.probe_req, s.ctrl, s.data,
		 s.chanspec[0], s.chanspec[1], s.chanspec[2], s.chanspec[3],
		 d11_read32(dev, D11_DMA_RX + DMA_RXSTAT0));
	return 0;
}
