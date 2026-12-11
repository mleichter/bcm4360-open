// SPDX-License-Identifier: GPL-2.0-only
/*
 * Receive path test (spec: rx.md). Posts buffers into the RX ring, enables
 * the MAC in promiscuous mode and polls the RX DMA status for a while.
 * Only statistics and RX headers are logged: no addresses or frame bodies.
 */
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/jiffies.h>
#include <linux/unaligned.h>

#include "bcm4360.h"

#define RX_BUFS		64		/* ring slots used; EOT on the last */
#define RX_BUF_SIZE	4096
#define RX_OFFSET	40		/* bits 1-7 of DMA_RX_CTL_ON */
#define RX_HDR_LOG	8		/* headers logged in full */
#define RX_HDR_LEN	24		/* bytes of RX header the hardware writes */
#define RX_PLCP_LEN	6

#define RXDESC_EOT	BIT(28)

#define DMA_RXSTAT0	0x10		/* status 0, relative to the engine */
#define  RXSTAT0_CURR	0x1fff

#define MACCTL_ENABLED	0x00000001
#define MACCTL_PROMISC	0x01400000	/* promiscuous + keep control frames */

struct rx_stats {
	unsigned int frames, multi, fcs_ok, fcs_bad, st1_bad, pad, phy_drop;
	unsigned int mgmt, ctrl, data, beacon, probe_resp, probe_req;
	u16 chanspec[4];
	unsigned int nchan;
};

static void rx_desc_set(struct bcm4360_dev *dev, unsigned int i)
{
	__le32 *d = (__le32 *)dev->rx.cpu + 4 * i;

	memset(dev->rxbuf[i], 0, 4);
	d[0] = cpu_to_le32(i == RX_BUFS - 1 ? RXDESC_EOT : 0);
	d[1] = cpu_to_le32(RX_BUF_SIZE & 0x7fff);
	d[2] = cpu_to_le32(lower_32_bits(dev->rxbuf_dma[i]));
	d[3] = cpu_to_le32(DMA_ADDR_HI_PCIE);
}

static void rx_post_upto(struct bcm4360_dev *dev, unsigned int slot)
{
	wmb();	/* descriptors and zeroed buffers before the pointer */
	d11_write32(dev, D11_DMA_RX + DMA_RXPTR,
		    lower_32_bits(dev->rx.dma) + 16 * slot);
}

static void rx_account(struct bcm4360_dev *dev, struct rx_stats *s,
		       const u8 *buf)
{
	u16 n = get_unaligned_le16(buf);
	u16 phy0 = get_unaligned_le16(buf + 0x04);
	u16 st1 = get_unaligned_le16(buf + 0x10);
	u16 cs = get_unaligned_le16(buf + 0x16);
	unsigned int pad = st1 & BIT(2) ? 2 : 0, len, i;
	const u8 *f = buf + RX_OFFSET + pad + RX_PLCP_LEN;
	u16 fc;

	s->frames++;
	if (RX_OFFSET + n > RX_BUF_SIZE) {
		s->multi++;
		return;
	}
	if (s->frames <= RX_HDR_LOG)
		dev_info(&dev->pdev->dev, "rx hdr %u: %*ph\n", s->frames,
			 RX_HDR_LEN, buf);
	if (pad)
		s->pad++;
	if (st1 & BIT(0))
		s->st1_bad++;
	if (phy0 & 0x0310)
		s->phy_drop++;
	for (i = 0; i < s->nchan && s->chanspec[i] != cs; i++)
		;
	if (i == s->nchan && i < ARRAY_SIZE(s->chanspec))
		s->chanspec[s->nchan++] = cs;

	if (n < pad + RX_PLCP_LEN + 10 + 4)
		return;
	len = n - pad - RX_PLCP_LEN;		/* 802.11 frame incl. FCS */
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
	unsigned int rd = 0, wr = RX_BUFS - 1, i, polls = 0;
	u32 st;

	BUILD_BUG_ON(ARRAY_SIZE(dev->rxbuf) != RX_BUFS);
	for (i = 0; i < RX_BUFS; i++) {
		if (!dev->rxbuf[i]) {
			dev->rxbuf[i] = dmam_alloc_coherent(&dev->pdev->dev,
							    RX_BUF_SIZE,
							    &dev->rxbuf_dma[i],
							    GFP_KERNEL);
			if (!dev->rxbuf[i])
				return -ENOMEM;
		}
		rx_desc_set(dev, i);
	}
	/* hardware starts at slot 0 (bring-up set the pointer to the base) */
	rx_post_upto(dev, wr);

	bcm4360_macctl_mod(dev, MACCTL_PROMISC | MACCTL_ENABLED,
			   MACCTL_PROMISC | MACCTL_ENABLED);
	d11_write32(dev, D11_IRQ_REASON, IRQ_MAC_SUSPENDED);
	d11_read32(dev, D11_IRQ_REASON);
	dev_info(&dev->pdev->dev, "rx: %u buffers posted, macctl %08x, rx status %08x\n",
		 RX_BUFS - 1, d11_read32(dev, D11_MACCTL),
		 d11_read32(dev, D11_DMA_RX + DMA_RXSTAT0));

	end = jiffies + msecs_to_jiffies(ms);
	while (time_before(jiffies, end)) {
		unsigned int cur;

		st = d11_read32(dev, D11_DMA_RX + DMA_RXSTAT0);
		cur = ((st & RXSTAT0_CURR) -
		       (lower_32_bits(dev->rx.dma) & RXSTAT0_CURR)) / 16;
		if (cur >= RX_BUFS) {
			dev_err(&dev->pdev->dev, "rx: status %08x out of range\n", st);
			break;
		}
		if (cur != rd) {
			rmb();
			while (rd != cur) {
				rx_account(dev, &s, dev->rxbuf[rd]);
				rd = (rd + 1) % RX_BUFS;
				/* free slots run from wr to rd - 1: post wr */
				rx_desc_set(dev, wr);
				wr = (wr + 1) % RX_BUFS;
				rx_post_upto(dev, wr);
			}
		}
		polls++;
		usleep_range(2000, 4000);
	}

	/* suspend the MAC again; the core is reset on unload */
	bcm4360_macctl_mod(dev, MACCTL_PROMISC | MACCTL_ENABLED, 0);
	st = d11_read32(dev, D11_DMA_RX + DMA_RXSTAT0);

	dev_info(&dev->pdev->dev,
		 "rx: %u ms, %u polls, %u frames (%u too long), FCS ok %u/%u, rxstatus1 bit0 %u, pad %u, phy drop bits %u\n",
		 ms, polls, s.frames, s.multi, s.fcs_ok, s.fcs_ok + s.fcs_bad,
		 s.st1_bad, s.pad, s.phy_drop);
	dev_info(&dev->pdev->dev,
		 "rx: mgmt %u (beacon %u, probe resp %u, probe req %u), ctrl %u, data %u; chanspecs %04x %04x %04x %04x; status %08x\n",
		 s.mgmt, s.beacon, s.probe_resp, s.probe_req, s.ctrl, s.data,
		 s.chanspec[0], s.chanspec[1], s.chanspec[2], s.chanspec[3], st);
	return 0;
}
