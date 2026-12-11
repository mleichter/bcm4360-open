// SPDX-License-Identifier: GPL-2.0-only
/*
 * mac80211 glue, monitor mode only (spec: rx.md). Frames are received by
 * interrupt and handed to mac80211 with their FCS; nothing is transmitted.
 */
#include <linux/crc32.h>
#include <linux/etherdevice.h>
#include <linux/interrupt.h>
#include <linux/unaligned.h>
#include <net/mac80211.h>

#include "bcm4360.h"

#define PCI_INT_MASK		0x94	/* rx.md "Host interrupt routing" */
#define PCI_INT_MASK_CORE(i)	BIT(8 + (i))

static struct bcm4360_dev *hw_dev(struct ieee80211_hw *hw)
{
	return *(struct bcm4360_dev **)hw->priv;
}

/* --- bands --- */

#define CHAN2G(c) { .band = NL80211_BAND_2GHZ, .hw_value = (c), \
		    .center_freq = (c) == 14 ? 2484 : 2407 + 5 * (c) }
#define CHAN5G(c) { .band = NL80211_BAND_5GHZ, .hw_value = (c), \
		    .center_freq = 5000 + 5 * (c) }

static const struct ieee80211_channel chans_2g[] = {
	CHAN2G(1), CHAN2G(2), CHAN2G(3), CHAN2G(4), CHAN2G(5), CHAN2G(6),
	CHAN2G(7), CHAN2G(8), CHAN2G(9), CHAN2G(10), CHAN2G(11), CHAN2G(12),
	CHAN2G(13), CHAN2G(14),
};

static const struct ieee80211_channel chans_5g[] = {
	CHAN5G(36), CHAN5G(40), CHAN5G(44), CHAN5G(48), CHAN5G(52), CHAN5G(56),
	CHAN5G(60), CHAN5G(64), CHAN5G(100), CHAN5G(104), CHAN5G(108),
	CHAN5G(112), CHAN5G(116), CHAN5G(120), CHAN5G(124), CHAN5G(128),
	CHAN5G(132), CHAN5G(136), CHAN5G(140), CHAN5G(144), CHAN5G(149),
	CHAN5G(153), CHAN5G(157), CHAN5G(161), CHAN5G(165),
};

/* 2.4 GHz: CCK 0-3, then OFDM; 5 GHz uses the OFDM part only */
static const struct ieee80211_rate rates[] = {
	{ .bitrate = 10 }, { .bitrate = 20 }, { .bitrate = 55 },
	{ .bitrate = 110 }, { .bitrate = 60 }, { .bitrate = 90 },
	{ .bitrate = 120 }, { .bitrate = 180 }, { .bitrate = 240 },
	{ .bitrate = 360 }, { .bitrate = 480 }, { .bitrate = 540 },
};

/*
 * Rate from the PLCP header in front of the frame (IEEE 802.11): CCK
 * SIGNAL byte in units of 100 kbit/s, or the OFDM SIGNAL rate code. HT and
 * VHT frames start with a legacy 6 Mbit/s SIGNAL and are reported as such.
 */
static int plcp_rate_idx(const u8 *plcp, bool g5)
{
	static const u8 ofdm[8] = { 0xb, 0xf, 0xa, 0xe, 0x9, 0xd, 0x8, 0xc };
	static const u8 cck[4] = { 0x0a, 0x14, 0x37, 0x6e };
	int i;

	if (!g5)
		for (i = 0; i < 4; i++)
			if (plcp[0] == cck[i])
				return i;
	for (i = 0; i < 8; i++)
		if ((plcp[0] & 0xf) == ofdm[i])
			return g5 ? i : 4 + i;
	return 0;
}

/* --- receive --- */

static void rx_deliver(struct bcm4360_dev *dev, const u8 *buf, void *ctx)
{
	struct ieee80211_rx_status *st;
	u16 cs = get_unaligned_le16(buf + 0x16);
	u16 st1 = get_unaligned_le16(buf + 0x10);
	bool g5 = (cs & 0xc000) == 0xc000;
	int ch = cs & 0xff, sig = S8_MIN, i;
	const u8 *f, *plcp;
	struct sk_buff *skb;
	unsigned int len;

	if (!bcm4360_rx_frame(buf, &f, &len))
		return;
	plcp = f - BCM4360_RX_PLCP_LEN;

	skb = dev_alloc_skb(len);
	if (!skb)
		return;
	skb_put_data(skb, f, len);

	st = IEEE80211_SKB_RXCB(skb);
	memset(st, 0, sizeof(*st));
	/* chanspec.md: 40 MHz holds the centre channel; control by sideband */
	if ((cs & 0x3800) == 0x1800)
		ch += (cs & 0x0700) ? 2 : -2;
	st->band = g5 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	st->freq = ieee80211_channel_to_frequency(ch, st->band);
	st->rate_idx = plcp_rate_idx(plcp, g5);
	/* rx.md: bytes 0x09-0x0b, signal per receive core in dBm */
	for (i = 0x09; i <= 0x0b; i++)
		if (buf[i] && (s8)buf[i] > sig)
			sig = (s8)buf[i];
	if (sig == S8_MIN)
		st->flag |= RX_FLAG_NO_SIGNAL_VAL;
	else
		st->signal = sig;
	if ((st1 & BIT(0)) ||
	    ~crc32_le(~0, f, len - 4) != get_unaligned_le32(f + len - 4))
		st->flag |= RX_FLAG_FAILED_FCS_CRC;

	ieee80211_rx_ni(dev->hw, skb);
}

static irqreturn_t bcm4360_isr(int irq, void *data)
{
	struct bcm4360_dev *dev = data;
	u32 r;

	if (!READ_ONCE(dev->irq_on))
		return IRQ_NONE;
	r = d11_read32(dev, D11_IRQ_REASON);
	if (r == ~0U || !(r & IRQ_DMA))
		return IRQ_NONE;
	d11_write32(dev, D11_IRQ_MASK, 0);	/* as wl: masked while handled */
	return IRQ_WAKE_THREAD;
}

static irqreturn_t bcm4360_isr_thread(int irq, void *data)
{
	struct bcm4360_dev *dev = data;
	int n, budget = 8;

	d11_write32(dev, D11_IRQ_REASON, IRQ_DMA);
	d11_write32(dev, D11_FIFO0_INTSTAT, FIFO_INT_RX);
	do {
		n = bcm4360_rx_poll(dev, rx_deliver, NULL);
	} while (n > 0 && --budget);
	if (n < 0)
		dev_err_ratelimited(&dev->pdev->dev, "rx: ring position out of range\n");
	if (READ_ONCE(dev->irq_on))
		d11_write32(dev, D11_IRQ_MASK, IRQ_DMA);
	return IRQ_HANDLED;
}

/* --- mac80211 ops --- */

static void bcm4360_op_tx(struct ieee80211_hw *hw,
			  struct ieee80211_tx_control *control,
			  struct sk_buff *skb)
{
	ieee80211_free_txskb(hw, skb);	/* transmitting is not implemented */
}

static int bcm4360_op_start(struct ieee80211_hw *hw)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	int err;

	err = bcm4360_rx_ring_start(dev);
	if (err)
		return err;
	d11_write32(dev, D11_FIFO0_INTMASK, FIFO_INT_RX);
	d11_write32(dev, D11_IRQ_REASON, IRQ_DMA);
	WRITE_ONCE(dev->irq_on, true);
	d11_write32(dev, D11_IRQ_MASK, IRQ_DMA);
	bcm4360_mac_enable(dev);
	dev->started = true;
	return 0;
}

static void bcm4360_op_stop(struct ieee80211_hw *hw, bool suspend)
{
	struct bcm4360_dev *dev = hw_dev(hw);

	dev->started = false;
	WRITE_ONCE(dev->irq_on, false);
	d11_write32(dev, D11_IRQ_MASK, 0);
	synchronize_irq(dev->pdev->irq);
	bcm4360_mac_suspend(dev);
}

static int bcm4360_op_add_interface(struct ieee80211_hw *hw,
				    struct ieee80211_vif *vif)
{
	return vif->type == NL80211_IFTYPE_MONITOR ? 0 : -EOPNOTSUPP;
}

static void bcm4360_op_remove_interface(struct ieee80211_hw *hw,
					struct ieee80211_vif *vif)
{
}

/* chanspec.md: 20 MHz, or 40 MHz by centre channel and sideband */
static u16 chandef_to_chanspec(struct bcm4360_dev *dev,
			       const struct cfg80211_chan_def *def)
{
	const struct ieee80211_channel *c = def->chan;
	u16 band = c->band == NL80211_BAND_5GHZ ? 0xc000 : 0;
	int ctl = ieee80211_frequency_to_channel(c->center_freq);

	if (def->width == NL80211_CHAN_WIDTH_40) {
		int centre = ieee80211_frequency_to_channel(def->center_freq1);

		return band | 0x1800 | (ctl > centre ? 0x0100 : 0) | centre;
	}
	if (def->width != NL80211_CHAN_WIDTH_20_NOHT &&
	    def->width != NL80211_CHAN_WIDTH_20)
		dev_warn_once(&dev->pdev->dev,
			      "only 20 and 40 MHz supported; using 20 MHz\n");
	return band | 0x1000 | ctl;
}

static int bcm4360_op_config(struct ieee80211_hw *hw, int radio_idx,
			     u32 changed)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	u16 cs;
	int err;

	if (!(changed & IEEE80211_CONF_CHANGE_CHANNEL))
		return 0;
	cs = chandef_to_chanspec(dev, &hw->conf.chandef);
	if (cs == dev->chanspec)
		return 0;
	if (dev->started)
		bcm4360_mac_suspend(dev);
	err = bcm4360_set_channel(dev, cs);
	if (err)
		dev_err(&dev->pdev->dev, "channel %04x: error %d\n", cs, err);
	if (dev->started)
		bcm4360_mac_enable(dev);
	return err;
}

static void bcm4360_op_configure_filter(struct ieee80211_hw *hw,
					unsigned int changed_flags,
					unsigned int *total_flags, u64 multicast)
{
	/* always promiscuous with control frames (rx.md) */
	*total_flags &= FIF_ALLMULTI | FIF_FCSFAIL | FIF_CONTROL |
			FIF_OTHER_BSS | FIF_BCN_PRBRESP_PROMISC;
}

static const struct ieee80211_ops bcm4360_ops = {
	.tx			= bcm4360_op_tx,
	.wake_tx_queue		= ieee80211_handle_wake_tx_queue,
	.start			= bcm4360_op_start,
	.stop			= bcm4360_op_stop,
	.add_interface		= bcm4360_op_add_interface,
	.remove_interface	= bcm4360_op_remove_interface,
	.config			= bcm4360_op_config,
	.configure_filter	= bcm4360_op_configure_filter,
	.add_chanctx		= ieee80211_emulate_add_chanctx,
	.remove_chanctx		= ieee80211_emulate_remove_chanctx,
	.change_chanctx		= ieee80211_emulate_change_chanctx,
	.switch_vif_chanctx	= ieee80211_emulate_switch_vif_chanctx,
};

/* --- registration --- */

int bcm4360_mac80211_register(struct bcm4360_dev *dev)
{
	struct device *d = &dev->pdev->dev;
	struct ieee80211_supported_band *b2, *b5;
	struct ieee80211_hw *hw;
	unsigned int core = dev->d11 - dev->cores;
	u32 m0, m1;
	u8 addr[ETH_ALEN];
	int err;

	hw = ieee80211_alloc_hw(sizeof(dev), &bcm4360_ops);
	if (!hw)
		return -ENOMEM;
	*(struct bcm4360_dev **)hw->priv = dev;
	SET_IEEE80211_DEV(hw, d);

	b2 = devm_kzalloc(d, sizeof(*b2), GFP_KERNEL);
	b5 = devm_kzalloc(d, sizeof(*b5), GFP_KERNEL);
	if (!b2 || !b5) {
		err = -ENOMEM;
		goto free;
	}
	b2->band = NL80211_BAND_2GHZ;
	b2->channels = devm_kmemdup(d, chans_2g, sizeof(chans_2g), GFP_KERNEL);
	b2->n_channels = ARRAY_SIZE(chans_2g);
	b2->bitrates = devm_kmemdup(d, rates, sizeof(rates), GFP_KERNEL);
	b2->n_bitrates = ARRAY_SIZE(rates);
	b5->band = NL80211_BAND_5GHZ;
	b5->channels = devm_kmemdup(d, chans_5g, sizeof(chans_5g), GFP_KERNEL);
	b5->n_channels = ARRAY_SIZE(chans_5g);
	b5->bitrates = b2->bitrates ? b2->bitrates + 4 : NULL;
	b5->n_bitrates = ARRAY_SIZE(rates) - 4;
	if (!b2->channels || !b2->bitrates || !b5->channels) {
		err = -ENOMEM;
		goto free;
	}
	hw->wiphy->bands[NL80211_BAND_2GHZ] = b2;
	hw->wiphy->bands[NL80211_BAND_5GHZ] = b5;
	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_MONITOR);
	ieee80211_hw_set(hw, RX_INCLUDES_FCS);
	ieee80211_hw_set(hw, SIGNAL_DBM);
	/* the station address location in the SPROM is not specified yet */
	eth_random_addr(addr);
	SET_IEEE80211_PERM_ADDR(hw, addr);

	/* rx.md "Host interrupt routing": D11 core bit in PCI config 0x94 */
	pci_read_config_dword(dev->pdev, PCI_INT_MASK, &m0);
	pci_write_config_dword(dev->pdev, PCI_INT_MASK,
			       m0 | PCI_INT_MASK_CORE(core));
	pci_read_config_dword(dev->pdev, PCI_INT_MASK, &m1);
	dev_info(d, "pci int mask %08x -> %08x (d11 core %u), irq %d\n",
		 m0, m1, core, dev->pdev->irq);
	err = devm_request_threaded_irq(d, dev->pdev->irq, bcm4360_isr,
					bcm4360_isr_thread, IRQF_SHARED,
					KBUILD_MODNAME, dev);
	if (err)
		goto free;

	dev->hw = hw;
	err = ieee80211_register_hw(hw);
	if (err) {
		dev->hw = NULL;
		devm_free_irq(d, dev->pdev->irq, dev);
		goto free;
	}
	dev_info(d, "registered %s (monitor mode only)\n", wiphy_name(hw->wiphy));
	return 0;
free:
	ieee80211_free_hw(hw);
	return err;
}

void bcm4360_mac80211_unregister(struct bcm4360_dev *dev)
{
	if (!dev->hw)
		return;
	ieee80211_unregister_hw(dev->hw);
	devm_free_irq(&dev->pdev->dev, dev->pdev->irq, dev);
	ieee80211_free_hw(dev->hw);
	dev->hw = NULL;
}
