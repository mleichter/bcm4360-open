// SPDX-License-Identifier: GPL-2.0-only
/*
 * mac80211 glue, monitor mode only (spec: rx.md, tx.md). Frames are
 * received by interrupt and handed to mac80211 with their FCS. Injected
 * frames are transmitted only with tx=1, at a fixed low TX gain.
 */
#include <linux/crc32.h>
#include <linux/etherdevice.h>
#include <linux/interrupt.h>
#include <linux/unaligned.h>
#include <net/mac80211.h>

#include "bcm4360.h"

static bool tx = true;
module_param(tx, bool, 0444);
MODULE_PARM_DESC(tx, "allow transmitting (stage 16; default on; off: frames are dropped, monitor only)");

static int txidx = 127;
module_param(txidx, int, 0644);
MODULE_PARM_DESC(txidx, "fixed TX gain index 20-127, higher = lower power (applied at interface up; wl starts its power control at 20)");

static int txrate;
module_param(txrate, int, 0644);
MODULE_PARM_DESC(txrate, "TX rate in 500 kbit/s units (2,4,11,22 CCK 2.4 GHz only; 12-108 OFDM); 0 = 1 Mbit/s on 2.4 GHz, 6 Mbit/s on 5 GHz");

static int txcore = 1;
module_param(txcore, int, 0644);
MODULE_PARM_DESC(txcore, "mask of transmit cores, 1-7 (default 1 = core 0)");

static bool txpc = true;
module_param(txpc, bool, 0644);
MODULE_PARM_DESC(txpc, "hardware TX power control instead of the fixed gain index txidx (default on; applied at interface up)");

static int txent = 2;
module_param(txent, int, 0644);
MODULE_PARM_DESC(txent, "rate entries for acknowledged data frames: 2 = wl's rate-selected form (default; entry 1 repeats entry 0), 1 = fixed-rate form");

static int txpwr = 48;
module_param(txpwr, int, 0644);
MODULE_PARM_DESC(txpwr, "TX power control: cap of the per-core target in 0.25 dBm (default 48 = 12 dBm, wl's 2.4 GHz value)");

static bool ht = true;
module_param(ht, bool, 0444);
MODULE_PARM_DESC(ht, "Advertise and use HT (default on; transmit MCS 0-7 one stream, receive see htrx)");

static bool rxba = true;
module_param(rxba, bool, 0644);
MODULE_PARM_DESC(rxba, "With ht=1: accept receive block-ack sessions (A-MPDU from the peer)");

static bool ht40 = true;
module_param(ht40, bool, 0444);
MODULE_PARM_DESC(ht40, "With ht=1: 40 MHz channels (receive and single-stream transmit; default on)");

static int htrx = 3;
module_param(htrx, int, 0444);
MODULE_PARM_DESC(htrx, "With ht=1: HT receive streams advertised (1-3, default 3; transmit stays one stream)");

static bool txba = true;
module_param(txba, bool, 0644);
MODULE_PARM_DESC(txba, "With ht=1: start transmit block-ack sessions and send A-MPDUs");

static bool rxdbg;
module_param(rxdbg, bool, 0444);
MODULE_PARM_DESC(rxdbg, "Debug: keep control frames, count aggregation clues in received frames");

static bool itssi = true;
module_param(itssi, bool, 0644);
MODULE_PARM_DESC(itssi, "TX power control: measure the idle TSSI per channel set (default on; off = reset value 0x25c)");

static bool ampdu_rts = true;
module_param(ampdu_rts, bool, 0644);
MODULE_PARM_DESC(ampdu_rts, "Protect every HT aggregate with RTS/CTS like wl (ampdu.md; default on)");

static uint cal = 3;
module_param(cal, uint, 0644);
MODULE_PARM_DESC(cal, "Calibrate at association (cal.md; 20/40 MHz only): 1 = TX IQ/LO, 2 = RX IQ, 3 = both; debug: +4 clear the RX IQ result again, +8 log what the TX passes changed, +16 restore the TX O/P slots and LO tables afterwards, +32 with 16 also the live TX coefficients, +64 with 16 only the live LO words (default 3; 0 = off)");

#define BCM4360_IRQS		(IRQ_DMA | IRQ_TXSTATUS)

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
 * SIGNAL byte in units of 100 kbit/s, or the OFDM SIGNAL rate code (HT
 * frames: see rx_deliver(); VHT frames are not decoded yet).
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

/* control channel of a 20 or 40 MHz chanspec (chanspec.md) */
static int chanspec_ctl(u16 cs)
{
	int ch = cs & 0xff;

	if ((cs & 0x3800) == 0x1800)
		ch += (cs & 0x0700) ? 2 : -2;
	return ch;
}

/*
 * Debug (station.md "Beacon timing"): for beacons of the joined network,
 * the beacon's timestamp minus the TSF register when handled, and minus
 * RX header field 0x14 (16 bits; a receive timestamp? to be checked).
 */
static void bcn_check(struct bcm4360_dev *dev, const u8 *buf, const u8 *f,
		      unsigned int len)
{
	const struct ieee80211_mgmt *m = (const void *)f;
	struct ieee80211_vif *vif = dev->sta_vif;
	unsigned int n;
	u64 ts, tsf;
	s64 d;

	if (!vif || !vif->cfg.assoc || len < 24 + 12 + 4 ||
	    !ieee80211_is_beacon(m->frame_control) ||
	    !ether_addr_equal(m->bssid, vif->bss_conf.bssid))
		return;
	ts = le64_to_cpu(m->u.beacon.timestamp);
	tsf = bcm4360_tsf_read(dev);
	d = (s64)(ts - tsf);
	n = ++dev->bcn_seen;
	if (n == 1 || d < dev->bcn_dmin)
		dev->bcn_dmin = d;
	if (n == 1 || d > dev->bcn_dmax)
		dev->bcn_dmax = d;
	if (n <= 3 || n == 10 || n == 100 || n % 1000 == 0)
		dev_info(&dev->pdev->dev,
			 "beacon %u: timestamp - TSF %lld us, low 16 bits - hdr[0x14] %d\n",
			 n, d, (s16)((u16)ts - get_unaligned_le16(buf + 0x14)));
}

/*
 * debug: read back every PHY (0x000-0xfff) and radio (0x000-0x8ff) register
 * at disassociation, 16 per line, to compare with wl's state rebuilt from a trace
 */
static bool regdump;
module_param(regdump, bool, 0644);
MODULE_PARM_DESC(regdump, "Debug: log all PHY and radio register values at disassociation (still on the BSS channel)");

static void reg_dump(struct bcm4360_dev *dev)
{
	static const struct { const char *name; u16 n; bool radio; } sp[] = {
		{ "phy", 0x1000, false }, { "radio", 0x900, true },
	};
	char b[16 * 5 + 1];
	int s, a, k;

	for (s = 0; s < ARRAY_SIZE(sp); s++) {
		for (a = 0; a < sp[s].n; a += 16) {
			for (k = 0; k < 16; k++)
				snprintf(b + 5 * k, 6, " %04x",
					 sp[s].radio ? bcm4360_radio_read(dev, a + k) :
						       bcm4360_phy_read(dev, a + k));
			dev_info(&dev->pdev->dev, "regdump %s %03x:%s\n",
				 sp[s].name, a, b);
			if ((a / 16) % 16 == 15)
				msleep(20);	/* journald drops bursts (wt_dump) */
		}
	}
}

/* debug (rxdbg): clues whether the peer sends A-MPDUs (ampdu.md) */
static void rx_debug(struct bcm4360_dev *dev, const u8 *buf, const u8 *f,
		     unsigned int len, int ft, const u8 *plcp, bool head)
{
	u16 fc = get_unaligned_le16(f), t = get_unaligned_le16(buf + 0x14);
	u16 st1 = get_unaligned_le16(buf + 0x10), st2 = get_unaligned_le16(buf + 0x12);
	u16 p0 = get_unaligned_le16(buf + 0x04);
	int i;

	if (ieee80211_is_back_req(cpu_to_le16(fc)))
		dev->rxd.bar++;
	if (ieee80211_is_back(cpu_to_le16(fc)))
		dev->rxd.ba++;
	if (ft != 2 || !ieee80211_is_data(cpu_to_le16(fc)))
		return;
	if (fc & IEEE80211_FCTL_RETRY)
		dev->rxd.retry++;
	/*
	 * retried MPDU already received = the peer missed our (block) ack;
	 * not received = we missed the first transmission
	 */
	if (ieee80211_is_data_qos(cpu_to_le16(fc)) &&
	    len >= (ieee80211_has_a4(cpu_to_le16(fc)) ? 32 : 26)) {
		unsigned int hl = ieee80211_has_a4(cpu_to_le16(fc)) ? 30 : 24;
		u16 sn = get_unaligned_le16(f + 22) >> 4;
		u8 tid = f[hl] & 7;
		unsigned long *seen = dev->rxd.seen[tid];
		bool had = test_bit(sn, seen);
		u8 mcs = plcp[0] & 31;

		if (fc & IEEE80211_FCTL_RETRY) {
			if (had) {
				dev->rxd.retry_dup++;
			} else {
				dev->rxd.retry_new++;
				dev->rxd.mcs_new[mcs]++;
			}
		} else if (!had) {
			dev->rxd.mcs_first[mcs]++;
		} else {
			dev->rxd.dup_noretry++;
		}
		set_bit(sn, seen);
		clear_bit((sn + 2048) & 4095, seen);	/* forget the far half */

		/*
		 * position in the aggregate: a new one starts with an HT-SIG
		 * (or, if we lost that subframe, with a new RX time); sequence
		 * gaps inside it are subframes we missed
		 */
		if (head || !dev->rxd.ht_data || t != dev->rxd.last_t) {
			dev->rxd.aggs++;
			if (!head)
				dev->rxd.head_lost++;
			dev->rxd.pos = 0;
			dev->rxd.have_sn = false;
		} else {
			u16 gap = (sn - dev->rxd.last_sn) & 4095;

			/* gaps only between first sends (retries come first, out of order) */
			if (!(fc & IEEE80211_FCTL_RETRY) && dev->rxd.have_sn &&
			    gap >= 1 && gap <= 32) {
				for (i = 1; i < gap; i++)
					dev->rxd.pos_miss[min(dev->rxd.pos + i, 15)]++;
				dev->rxd.pos += gap;
			} else {
				dev->rxd.pos++;
			}
		}
		dev->rxd.pos_got[min_t(u16, dev->rxd.pos, 15)]++;
		if (!(fc & IEEE80211_FCTL_RETRY)) {
			dev->rxd.last_sn = sn;
			dev->rxd.have_sn = true;
		}
	}
	if (dev->rxd.ht_data++ && t == dev->rxd.last_t)
		dev->rxd.same_t++;
	dev->rxd.last_t = t;
	for (i = 0; i < ARRAY_SIZE(dev->rxd.h); i++) {
		typeof(dev->rxd.h[0]) *h = &dev->rxd.h[i];

		if (h->n && (h->st1 != st1 || h->st2 != st2 || h->p0 != p0))
			continue;
		h->st1 = st1;
		h->st2 = st2;
		h->p0 = p0;
		h->n++;
		break;
	}
}

static void rx_debug_log(struct bcm4360_dev *dev)
{
	int i;

	if (!rxdbg)
		return;
	dev_info(&dev->pdev->dev, "rxdbg: HT data %u (retry bit %u), same rx time as previous %u, BAR %u, BA %u\n",
		 dev->rxd.ht_data, dev->rxd.retry, dev->rxd.same_t, dev->rxd.bar, dev->rxd.ba);
	dev_info(&dev->pdev->dev, "rxdbg: retried MPDUs already received %u (peer missed our ack), new %u (we missed the first); repeats without retry bit %u\n",
		 dev->rxd.retry_dup, dev->rxd.retry_new, dev->rxd.dup_noretry);
	for (i = 0; i < 32; i++)
		if (dev->rxd.mcs_first[i] || dev->rxd.mcs_new[i])
			dev_info(&dev->pdev->dev, "rxdbg: MCS %d: first sends received %u, retries we had missed %u\n",
				 i, dev->rxd.mcs_first[i], dev->rxd.mcs_new[i]);
	{
		char b[400];
		int n = 0;

		for (i = 0; i < 16; i++)
			if (dev->rxd.pos_got[i] || dev->rxd.pos_miss[i])
				n += scnprintf(b + n, sizeof(b) - n, " %d%s:%u/%u", i,
					       i == 15 ? "+" : "", dev->rxd.pos_got[i],
					       dev->rxd.pos_miss[i]);
		dev_info(&dev->pdev->dev, "rxdbg: aggregates %u (HT-SIG subframe lost %u); by position received/missed (gaps only):%s\n",
			 dev->rxd.aggs, dev->rxd.head_lost, n ? b : " none");
	}
	for (i = 0; i < ARRAY_SIZE(dev->rxd.h) && dev->rxd.h[i].n; i++)
		dev_info(&dev->pdev->dev, "rxdbg: phy0 %04x st1 %04x st2 %04x: %u\n",
			 dev->rxd.h[i].p0, dev->rxd.h[i].st1, dev->rxd.h[i].st2,
			 dev->rxd.h[i].n);
	memset(&dev->rxd, 0, sizeof(dev->rxd));
}

static void rx_deliver(struct bcm4360_dev *dev, const u8 *buf, void *ctx)
{
	struct ieee80211_rx_status *st;
	u16 cs = get_unaligned_le16(buf + 0x16);
	u16 st1 = get_unaligned_le16(buf + 0x10);
	bool g5 = (cs & 0xc000) == 0xc000;
	int ch = chanspec_ctl(cs), sig = S8_MIN, i, ft;
	bool head = false;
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
	st->band = g5 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	st->freq = ieee80211_channel_to_frequency(ch, st->band);
	ft = get_unaligned_le16(buf + 0x04) & 3;	/* rx.md "Rate and signal" */
	dev->rx_ft[ft]++;
	if (ft == 2) {
		/* rx.md: later A-MPDU subframes carry a zeroed HT-SIG */
		head = plcp[0] | plcp[1] | plcp[2];
		if (head)
			memcpy(dev->rx_htsig, plcp, sizeof(dev->rx_htsig));
		plcp = dev->rx_htsig;
	}
	if (rxdbg)
		rx_debug(dev, buf, f, len, ft, plcp, head);
	if (ft == 2) {		/* HT-SIG */
		st->encoding = RX_ENC_HT;
		st->rate_idx = plcp[0] & 0x7f;
		dev->rx_mcs[st->rate_idx & 31]++;
		if (plcp[0] & 0x80) {
			st->bw = RATE_INFO_BW_40;
			dev->rx_ht40++;
		}
		if (plcp[3] & 0x80)
			st->enc_flags |= RX_ENC_FLAG_SHORT_GI;
		if (plcp[3] & 0x40)
			st->enc_flags |= RX_ENC_FLAG_LDPC;
		st->enc_flags |= ((plcp[3] >> 4) & 3) << RX_ENC_FLAG_STBC_SHIFT;
	} else {
		st->rate_idx = plcp_rate_idx(plcp, g5);
	}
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
	if ((st->flag & RX_FLAG_FAILED_FCS_CRC) && ft == 2)
		dev->rx_bad++;

	bcn_check(dev, buf, f, len);
	ieee80211_rx_ni(dev->hw, skb);
}

static irqreturn_t bcm4360_isr(int irq, void *data)
{
	struct bcm4360_dev *dev = data;
	u32 r;

	if (!READ_ONCE(dev->irq_on))
		return IRQ_NONE;
	r = d11_read32(dev, D11_IRQ_REASON);
	if (r == ~0U || !(r & BCM4360_IRQS))
		return IRQ_NONE;
	d11_write32(dev, D11_IRQ_MASK, 0);	/* as wl: masked while handled */
	return IRQ_WAKE_THREAD;
}

/* --- transmit (tx.md) --- */

/*
 * txpower.md "Target": cap of the per-core target from the module
 * parameter and the channel's regulatory limit, split over the cores.
 */
static void tpc_cap_update(struct bcm4360_dev *dev)
{
	static const u8 split_q[4] = { 0, 0, 12, 19 };	/* 4 * 10 log10(n) */
	int n = hweight8(clamp(READ_ONCE(txcore), 1, 7));
	int cap = clamp(READ_ONCE(txpwr), 4, 80);
	int reg = dev->hw->conf.power_level;
	const struct ieee80211_channel *c = dev->hw->conf.chandef.chan;
	bool g5 = c && c->band == NL80211_BAND_5GHZ;

	/* EIRP limit minus the band's antenna gain (srom.md) */
	if (reg > 0)
		cap = min(cap, 4 * reg - dev->srom.antgain[g5] - split_q[n]);
	dev->tpc_cap = max(cap, 4);
}

static void tx_done(struct bcm4360_dev *dev, void *cookie,
		    const struct bcm4360_txs *s)
{
	struct sk_buff *skb = cookie;
	struct ieee80211_tx_info *info;

	if (!skb)
		return;
	info = IEEE80211_SKB_CB(skb);
	ieee80211_tx_info_clear_status(info);
	if (s) {
		dev->txs_since_cs++;
		/* tx.md "TX status": transmissions per rate entry */
		if (info->status.rates[1].idx >= 0 && s->count[1]) {
			info->status.rates[0].count = s->count[0];
			info->status.rates[1].count = s->count[1];
			if (IEEE80211_TX_MAX_RATES > 2)
				info->status.rates[2].idx = -1;
		} else {
			info->status.rates[0].count = max_t(int, s->attempts, 1);
			info->status.rates[1].idx = -1;
		}
		if (s->acked && !(info->flags & IEEE80211_TX_CTL_NO_ACK))
			info->flags |= IEEE80211_TX_STAT_ACK;
		if (!s->acked && !(info->flags & IEEE80211_TX_CTL_NO_ACK) &&
		    skb->len >= 24 && dev->lost_logged < 20 &&
		    (ieee80211_is_data(((struct ieee80211_hdr *)skb->data)->frame_control) ||
		     ieee80211_is_back_req(((struct ieee80211_hdr *)skb->data)->frame_control))) {
			struct ieee80211_hdr *h = (void *)skb->data;

			dev->lost_logged++;
			dev_info(&dev->pdev->dev,
				 "tx lost: fc %04x seq %u tid %d len %u ctl-ampdu %d ampdu %d n %u bar %d supr %u w0 %08x w2 %08x\n",
				 le16_to_cpu(h->frame_control),
				 le16_to_cpu(h->seq_ctrl) >> 4,
				 ieee80211_is_data_qos(h->frame_control) ? ieee80211_get_tid(h) : -1,
				 skb->len, !!(info->flags & IEEE80211_TX_CTL_AMPDU),
				 s->ampdu, s->ampdu_len, s->bar, s->supr, s->w0, s->w2);
		}
		/*
		 * ampdu.md "Status": rate control takes the aggregate's
		 * result from its first MPDU. For the last unacknowledged
		 * MPDU mac80211 sends a block-ack request with the sequence
		 * number after it, which moves the peer's window on.
		 */
		if (s->ampdu && s->ampdu_len) {
			info->flags |= IEEE80211_TX_STAT_AMPDU;
			info->status.ampdu_len = s->ampdu_len;
			info->status.ampdu_ack_len = s->ampdu_ack;
		}
		if (s->ampdu && s->bar) {
			info->flags |= IEEE80211_TX_STAT_AMPDU_NO_BACK;
			dev->bar_sent++;
		}
	}
	ieee80211_tx_status_irqsafe(dev->hw, skb);
}

/*
 * Transmitting follows the kernel's regulatory flags for the current
 * channel: never on a disabled channel; on channels that require radar
 * detection or forbid initiating radiation only with a station
 * interface, for which mac80211 transmits only after hearing the
 * network (no injection from a monitor interface there).
 */
static bool tx_channel_ok(struct bcm4360_dev *dev)
{
	const struct ieee80211_channel *c = dev->hw->conf.chandef.chan;

	if (!c || (c->flags & IEEE80211_CHAN_DISABLED))
		return false;
	if (c->flags & (IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR))
		return dev->sta_vif != NULL;
	return true;
}

/*
 * Rate code (bcm4360_tx_queue()) of retry-chain entry @i: legacy rate in
 * 500 kbit/s or BCM4360_RATE_HT | MCS; -1 at the end of the chain, 0 for
 * an entry that cannot be sent (other HT rates, VHT, CCK on 5 GHz).
 */
static int chain_rate(struct ieee80211_hw *hw, struct ieee80211_tx_info *info,
		      int i, bool g5)
{
	struct ieee80211_tx_rate *tr = &info->control.rates[i];
	struct ieee80211_supported_band *sb;
	int r;

	if (tr->idx < 0 || !tr->count)
		return -1;
	if (tr->flags & IEEE80211_TX_RC_MCS)
		return tr->idx < 8 && !(tr->flags & IEEE80211_TX_RC_SHORT_GI) ?
		       BCM4360_RATE_HT | tr->idx |
		       (tr->flags & IEEE80211_TX_RC_40_MHZ_WIDTH ?
			BCM4360_RATE_HT40 : 0) : 0;
	if (tr->flags & IEEE80211_TX_RC_VHT_MCS)
		return 0;
	sb = hw->wiphy->bands[info->band];
	if (!sb || tr->idx >= sb->n_bitrates)
		return 0;
	r = sb->bitrates[tr->idx].bitrate / 5;
	return g5 && r < 12 ? 0 : r;
}

/*
 * tx.md "HT rates", duration field: SIFS + a 14-byte ACK at the highest
 * basic rate not above the MCS's reference rate (6 Mbit/s if none).
 * mac80211 leaves the field 0 for HT rates.
 */
static u16 ht_duration(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		       enum nl80211_band band, u8 mcs, unsigned int resp_len)
{
	static const u8 ref[8] = { 12, 24, 36, 48, 72, 96, 108, 108 };
	struct ieee80211_supported_band *sb = hw->wiphy->bands[band];
	struct ieee80211_rate *best = NULL;
	u32 basic = vif ? vif->bss_conf.basic_rates : 0;
	int i;

	for (i = 0; i < sb->n_bitrates; i++) {
		struct ieee80211_rate *r = &sb->bitrates[i];

		if (!(basic & BIT(i)) || r->bitrate / 5 > ref[mcs & 7])
			continue;
		if (!best || r->bitrate > best->bitrate)
			best = r;
	}
	if (!best)	/* 6 Mbit/s */
		for (i = 0; i < sb->n_bitrates; i++)
			if (sb->bitrates[i].bitrate == 60)
				best = &sb->bitrates[i];
	/* includes SIFS and the FCS: 10 for the ACK, 28 for a block ack */
	return le16_to_cpu(ieee80211_generic_frame_duration(hw, vif, band,
							    resp_len, best));
}

static void bcm4360_op_tx(struct ieee80211_hw *hw,
			  struct ieee80211_tx_control *control,
			  struct sk_buff *skb)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	struct ieee80211_hdr *h = (void *)skb->data;
	bool g5 = (dev->chanspec & 0xc000) == 0xc000;
	unsigned int fifo;
	bool ack;
	u8 rates[2];
	unsigned int nent, prot = 0;
	const struct bcm4360_txba *ba = NULL;
	u8 tid = 0;
	u16 dur = 0;
	int err, i;

	if (!tx || !dev->started || !tx_channel_ok(dev) ||
	    skb->len < 10) {
		dev_info_once(&dev->pdev->dev,
			      "dropping frames: transmit disabled (tx=0) or channel not allowed\n");
		ieee80211_free_txskb(hw, skb);
		return;
	}
	fifo = ieee80211_is_data(h->frame_control) ? BCM4360_TX_FIFO_DATA
						    : BCM4360_TX_FIFO_MGMT;
	/*
	 * Control frames go out without waiting for an acknowledgement,
	 * except a block-ack request with the normal ack policy (802.11
	 * BAR control bit 0 clear), which the peer acknowledges; mac80211
	 * sends it again for as long as it sees no acknowledgement.
	 */
	ack = !(info->flags & IEEE80211_TX_CTL_NO_ACK) &&
	      !is_multicast_ether_addr(h->addr1) &&
	      (!ieee80211_is_ctl(h->frame_control) ||
	       (ieee80211_is_back_req(h->frame_control) &&
		skb->len >= sizeof(struct ieee80211_bar) &&
		!(le16_to_cpu(((struct ieee80211_bar *)h)->control) &
		  BIT(0))));	/* BAR Ack Policy: 1 = no acknowledgement */

	/*
	 * Rates: the module parameter if set (one fixed entry), else
	 * mac80211's retry chain for acknowledged data frames (up to two
	 * entries, tx.md "TX header" 0x04), else its first rate; the lowest
	 * mandatory rate if none is usable.
	 */
	nent = 0;
	rates[0] = READ_ONCE(txrate);
	if (!rates[0]) {
		unsigned int want = ack && ieee80211_is_data(h->frame_control) ?
				    clamp(READ_ONCE(txent), 1, 2) : 1;
		int r;

		/* entry e = chain entry e, so that tx_done() can report */
		while (nent < want &&
		       (r = chain_rate(hw, info, nent, g5)) > 0)
			rates[nent++] = r;
	}
	/* the status reports the chain entries the header follows */
	for (i = nent; i < IEEE80211_TX_MAX_RATES; i++)
		info->control.rates[i].idx = -1;
	if (!nent) {
		if (!rates[0])
			rates[0] = g5 ? 12 : 2;
		nent = 1;
		info->control.rates[0].count = 1;
	}
	/* wl's rate-selected form always has two entries */
	if (!READ_ONCE(txrate) && nent == 1 && ack &&
	    ieee80211_is_data(h->frame_control) && READ_ONCE(txent) >= 2)
		rates[nent++] = rates[0];
	/*
	 * Protection (tx.md "Entry flags"): mac80211 marks the chain's rates
	 * for RTS/CTS (frame longer than the RTS threshold) or CTS-to-self
	 * (ERP protection); one protection rate for both entries.
	 */
	if (ack && !READ_ONCE(txrate)) {
		u16 f = info->control.rates[0].flags;
		struct ieee80211_rate *pr;

		if (f & (IEEE80211_TX_RC_USE_RTS_CTS |
			 IEEE80211_TX_RC_USE_CTS_PROTECT)) {
			pr = ieee80211_get_rts_cts_rate(hw, info);
			if (pr)
				prot = (pr->bitrate / 5) |
				       (f & IEEE80211_TX_RC_USE_RTS_CTS ? 0 :
					BCM4360_PROT_CTS_SELF);
		}
	}
	/*
	 * ampdu.md "Marking a frame": QoS data of a session at an HT rate;
	 * otherwise sent alone, and rate control is told so.
	 */
	if (info->flags & IEEE80211_TX_CTL_AMPDU) {
		if (ack && (rates[0] & BCM4360_RATE_HT) &&
		    ieee80211_is_data_qos(h->frame_control)) {
			tid = ieee80211_get_tid(h);
			ba = &dev->txba[tid];
		} else {
			info->flags &= ~IEEE80211_TX_CTL_AMPDU;
		}
	}
	/*
	 * ampdu.md "Marking a frame" / "Status": wl protects every
	 * aggregate at an HT rate with RTS/CTS, so that a collision costs
	 * the RTS and not the whole aggregate (the microcode cannot
	 * recover MPDUs a block ack keeps missing).
	 */
	if (ba && READ_ONCE(ampdu_rts) &&
	    (!(prot & BCM4360_PROT_RATE) || (prot & BCM4360_PROT_CTS_SELF))) {
		struct ieee80211_rate *pr = ieee80211_get_rts_cts_rate(hw, info);

		prot = pr ? pr->bitrate / 5 : g5 ? 12 : 2;
	}
	if (ack && (rates[0] & BCM4360_RATE_HT))
		dur = ht_duration(hw, info->control.vif, info->band, rates[0],
				  ba ? 28 : 10);
	spin_lock_bh(&dev->tx_lock);
	dev->tx_cores = clamp(READ_ONCE(txcore), 1, 7);
	if (ba && !ba->win) {	/* session ended meanwhile */
		ba = NULL;
		info->flags &= ~IEEE80211_TX_CTL_AMPDU;
	}
	err = bcm4360_tx_queue(dev, fifo, skb, skb->data, skb->len, rates,
			       nent, ack, prot, dur, ba, tid);
	if (!err && bcm4360_tx_full(dev, fifo))
		ieee80211_stop_queues(hw);
	spin_unlock_bh(&dev->tx_lock);
	if (err) {
		dev_warn_ratelimited(&dev->pdev->dev, "tx: error %d\n", err);
		ieee80211_free_txskb(hw, skb);
	}
}

/*
 * mac80211 TXQs: take a frame only while both rings a frame can go to
 * have a free slot, so that nothing is dropped for lack of room (a
 * stopped queue does not stop frames mac80211 already hands over); a
 * TXQ left with frames stays scheduled and tx_resume() goes on with it
 * when a TX status frees slots.
 */
static bool tx_room(struct bcm4360_dev *dev)
{
	bool room;

	spin_lock_bh(&dev->tx_lock);
	room = !bcm4360_tx_full(dev, BCM4360_TX_FIFO_DATA) &&
	       !bcm4360_tx_full(dev, BCM4360_TX_FIFO_MGMT);
	spin_unlock_bh(&dev->tx_lock);
	return room;
}

static void tx_schedule(struct ieee80211_hw *hw, u8 ac)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	struct ieee80211_txq *txq;
	struct sk_buff *skb;
	bool blocked = false;

	spin_lock_bh(&dev->sched_lock);
	ieee80211_txq_schedule_start(hw, ac);
	while (!blocked && (txq = ieee80211_next_txq(hw, ac))) {
		struct ieee80211_tx_control control = { .sta = txq->sta };

		for (;;) {
			if (!tx_room(dev)) {
				blocked = true;
				break;
			}
			skb = ieee80211_tx_dequeue(hw, txq);
			if (!skb)
				break;
			bcm4360_op_tx(hw, &control, skb);
		}
		ieee80211_return_txq(hw, txq, false);
	}
	ieee80211_txq_schedule_end(hw, ac);
	if (blocked) {
		WRITE_ONCE(dev->txq_blocked, true);
		dev->txq_waits++;
	}
	spin_unlock_bh(&dev->sched_lock);
}

static void bcm4360_op_wake_tx_queue(struct ieee80211_hw *hw,
				     struct ieee80211_txq *txq)
{
	tx_schedule(hw, txq->ac);
}

/* after a TX status: go on with the TXQs that waited for room */
static void tx_resume(struct bcm4360_dev *dev)
{
	u8 ac;

	if (!READ_ONCE(dev->txq_blocked) || !tx_room(dev))
		return;
	WRITE_ONCE(dev->txq_blocked, false);
	for (ac = 0; ac < IEEE80211_NUM_ACS; ac++)
		tx_schedule(dev->hw, ac);
}

static irqreturn_t bcm4360_isr_thread(int irq, void *data)
{
	struct bcm4360_dev *dev = data;
	int n, budget = 8;
	unsigned int f;
	bool full;
	u32 r;

	r = d11_read32(dev, D11_IRQ_REASON) & BCM4360_IRQS;
	d11_write32(dev, D11_IRQ_REASON, r);
	if (r & IRQ_DMA) {
		u32 fs = d11_read32(dev, D11_FIFO0_INTSTAT);
		unsigned int b;

		/* debug: every status bit besides "received" (rx.md) */
		for (b = 0; b < 32; b++)
			if ((fs & ~FIFO_INT_RX) & BIT(b))
				dev->fifo_bits[b]++;
		d11_write32(dev, D11_FIFO0_INTSTAT, fs & ~FIFO_INT_RX ? fs : FIFO_INT_RX);
		do {
			n = bcm4360_rx_poll(dev, rx_deliver, NULL);
			if (n > dev->rx_batch_max)
				dev->rx_batch_max = n;
		} while (n > 0 && --budget);
		if (n < 0)
			dev_err_ratelimited(&dev->pdev->dev, "rx: ring position out of range\n");
	}
	if (r & IRQ_TXSTATUS) {
		spin_lock_bh(&dev->tx_lock);
		bcm4360_tx_status(dev, tx_done);
		full = false;
		for (f = 0; f < BCM4360_TX_RINGS; f++)
			full |= bcm4360_tx_full(dev, f);
		spin_unlock_bh(&dev->tx_lock);
		if (!full)	/* stopped in op_tx when a ring filled up */
			ieee80211_wake_queues(dev->hw);
		tx_resume(dev);
	}
	if (READ_ONCE(dev->irq_on))
		d11_write32(dev, D11_IRQ_MASK, BCM4360_IRQS);
	return IRQ_HANDLED;
}

/*
 * debug: the MAC's 64 16-bit counters at shared memory byte 0xe0; polled
 * every 500 ms so that they cannot wrap unseen, logged at stop.
 */
#define MACSTAT_SHM	0xe0

static void macstat_poll(struct bcm4360_dev *dev, bool init)
{
	int i;

	for (i = 0; i < 64; i++) {
		u16 v = bcm4360_shm_read16(dev, SHM_SHARED, MACSTAT_SHM + 2 * i);

		if (!init)
			dev->mst.acc[i] += (u16)(v - dev->mst.last[i]);
		dev->mst.last[i] = v;
	}
}

static bool persec;
module_param(persec, bool, 0644);
MODULE_PARM_DESC(persec, "Debug: log receive/transmit activity once per second while associated");

/* debug (persec): one line per second, deltas since the previous line */
#define PS_D(cur, prev)	((cur) >= (prev) ? (cur) - (prev) : (cur))	/* counter reset */
static void persec_log(struct bcm4360_dev *dev)
{
	static const u8 idx[] = { 0, 21, 23, 24, 25, 27, 31, 33, 59 };
	char b[200];
	int i, o = 0;

	for (i = 0; i < ARRAY_SIZE(idx); i++) {
		o += scnprintf(b + o, sizeof(b) - o, " %u:%u", idx[i],
			       PS_D(dev->mst.acc[idx[i]], dev->mst.ps_acc[idx[i]]));
	}
	dev_info(&dev->pdev->dev,
		 "persec: rx ofdm %u ht %u retry %u, tx status %u, mac%s\n",
		 PS_D(dev->rx_ft[1], dev->mst.ps_ft[1]), PS_D(dev->rx_ft[2], dev->mst.ps_ft[2]),
		 PS_D(dev->rxd.retry, dev->mst.ps_retry),
		 PS_D(dev->txs_since_cs, dev->mst.ps_txs), b);
	memcpy(dev->mst.ps_acc, dev->mst.acc, sizeof(dev->mst.acc));
	memcpy(dev->mst.ps_ft, dev->rx_ft, sizeof(dev->rx_ft));
	dev->mst.ps_txs = dev->txs_since_cs;
	dev->mst.ps_retry = dev->rxd.retry;
}

static void macstat_work(struct wiphy *wiphy, struct wiphy_work *w)
{
	struct bcm4360_dev *dev = container_of(w, struct bcm4360_dev,
					       mst.work.work);

	if (!dev->started)
		return;
	macstat_poll(dev, false);
	if (persec && dev->sta_vif && (++dev->mst.ps_tick & 1))
		persec_log(dev);
	wiphy_delayed_work_queue(wiphy, &dev->mst.work, HZ / 2);
}

static void macstat_log(struct bcm4360_dev *dev)
{
	char b[512];
	int i, o = 0;

	for (i = 0; i < 32; i++)
		if (dev->fifo_bits[i])
			o += scnprintf(b + o, sizeof(b) - o, " bit%d:%u", i,
				       dev->fifo_bits[i]);
	dev_info(&dev->pdev->dev, "rx fifo status bits besides received:%s; largest batch %u of %u slots\n",
		 o ? b : " none", dev->rx_batch_max, BCM4360_RX_BUFS);
	memset(dev->fifo_bits, 0, sizeof(dev->fifo_bits));
	dev->rx_batch_max = 0;
	o = 0;

	for (i = 0; i < 64; i++)
		if (dev->mst.acc[i])
			o += scnprintf(b + o, sizeof(b) - o, " %d:%u", i,
				       dev->mst.acc[i]);
	dev_info(&dev->pdev->dev, "mac counters (index:delta):%s\n", o ? b : " none");
	memset(dev->mst.acc, 0, sizeof(dev->mst.acc));
	memset(dev->mst.ps_acc, 0, sizeof(dev->mst.ps_acc));
}

/* --- mac80211 ops --- */

static int bcm4360_op_start(struct ieee80211_hw *hw)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	int err;

	err = bcm4360_rx_ring_start(dev);
	if (!err)
		err = bcm4360_tx_ring_start(dev, BCM4360_TX_FIFO_DATA);
	if (!err)
		err = bcm4360_tx_ring_start(dev, BCM4360_TX_FIFO_MGMT);
	if (err)
		return err;
	if (tx && txpc) {
		dev->tx_fixed = false;
		dev->tpc = true;
		dev->itssi = itssi;
		tpc_cap_update(dev);
		bcm4360_txpwr_setup(dev);
		bcm4360_txpwr_enable(dev);
		dev_info(&dev->pdev->dev, "transmit enabled, hardware power control, target cap %d qdBm\n",
			 dev->tpc_cap);
		bcm4360_txpwr_log(dev, "at start");
	} else if (tx) {
		u8 idx = clamp(txidx, 20, 127);

		bcm4360_tx_power_fixed(dev, idx);
		dev_info(&dev->pdev->dev, "transmit enabled, fixed TX gain index %u\n", idx);
	}
	spin_lock_bh(&dev->tx_lock);
	bcm4360_tx_status(dev, tx_done);	/* drop stale entries */
	spin_unlock_bh(&dev->tx_lock);
	d11_write32(dev, D11_FIFO0_INTMASK, FIFO_INT_RX);
	d11_write32(dev, D11_IRQ_REASON, BCM4360_IRQS);
	WRITE_ONCE(dev->irq_on, true);
	d11_write32(dev, D11_IRQ_MASK, BCM4360_IRQS);
	bcm4360_mac_enable(dev);
	dev->started = true;
	macstat_poll(dev, true);
	memset(dev->mst.acc, 0, sizeof(dev->mst.acc));
	wiphy_delayed_work_init(&dev->mst.work, macstat_work);
	wiphy_delayed_work_queue(hw->wiphy, &dev->mst.work, HZ / 2);
	return 0;
}

static void bcm4360_op_stop(struct ieee80211_hw *hw, bool suspend)
{
	struct bcm4360_dev *dev = hw_dev(hw);

	wiphy_delayed_work_cancel(hw->wiphy, &dev->mst.work);
	if (dev->started) {
		macstat_poll(dev, false);
		macstat_log(dev);
	}
	if (tx) {
		dev_info(&dev->pdev->dev, "stop: %u tx status since the last channel change\n",
			 dev->txs_since_cs);
		dev->txs_since_cs = 0;
		bcm4360_txpwr_log(dev, "at stop");
		bcm4360_txs_hist_log(dev);
		/* debug: CRS min power, per-core deltas, desense (physet) */
		dev_info(&dev->pdev->dev, "stop: phy[0x324/0x910/0xb10/0x299/0x3c1] %04x/%04x/%04x/%04x/%04x\n",
			 bcm4360_phy_read(dev, 0x324), bcm4360_phy_read(dev, 0x910),
			 bcm4360_phy_read(dev, 0xb10), bcm4360_phy_read(dev, 0x299),
			 bcm4360_phy_read(dev, 0x3c1));
		dev_info(&dev->pdev->dev, "rx frames CCK/OFDM/HT/VHT: %u/%u/%u/%u\n",
			 dev->rx_ft[0], dev->rx_ft[1], dev->rx_ft[2], dev->rx_ft[3]);
		memset(dev->rx_ft, 0, sizeof(dev->rx_ft));
		{
			char b[256];
			int k, o = 0;

			for (k = 0; k < 32; k++)
				if (dev->rx_mcs[k])
					o += scnprintf(b + o, sizeof(b) - o, " %d:%u",
						       k, dev->rx_mcs[k]);
			if (o)
				dev_info(&dev->pdev->dev, "rx HT by MCS (A-MPDU subframes counted at the first one's MCS):%s; 40 MHz %u, bad FCS %u\n",
					 b, dev->rx_ht40, dev->rx_bad);
			memset(dev->rx_mcs, 0, sizeof(dev->rx_mcs));
			dev->rx_ht40 = dev->rx_bad = 0;
		}
		rx_debug_log(dev);
	}
	dev->started = false;
	WRITE_ONCE(dev->irq_on, false);
	d11_write32(dev, D11_IRQ_MASK, 0);
	synchronize_irq(dev->pdev->irq);
	bcm4360_mac_suspend(dev);
	spin_lock_bh(&dev->tx_lock);
	bcm4360_tx_flush(dev, tx_done);
	spin_unlock_bh(&dev->tx_lock);
	ieee80211_wake_queues(hw);
}

static int bcm4360_op_add_interface(struct ieee80211_hw *hw,
				    struct ieee80211_vif *vif)
{
	struct bcm4360_dev *dev = hw_dev(hw);

	if (vif->type == NL80211_IFTYPE_MONITOR)
		return 0;
	if (vif->type != NL80211_IFTYPE_STATION || dev->sta_vif)
		return -EOPNOTSUPP;
	dev->sta_vif = vif;
	bcm4360_set_own_addr(dev, vif->addr);
	bcm4360_set_bssid(dev, (const u8[ETH_ALEN]){}, vif->addr);
	return 0;
}

static void bcm4360_op_remove_interface(struct ieee80211_hw *hw,
					struct ieee80211_vif *vif)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	static const u8 zero[ETH_ALEN];

	if (vif != dev->sta_vif)
		return;
	bcm4360_set_bssid(dev, zero, zero);
	bcm4360_set_peer(dev, zero);
	bcm4360_set_own_addr(dev, zero);
	dev->sta_vif = NULL;
	spin_lock_bh(&dev->tx_lock);
	memset(dev->txba, 0, sizeof(dev->txba));
	spin_unlock_bh(&dev->tx_lock);
}

/*
 * tx.md "Response rates" from the network's basic rates (the mandatory ones
 * when not associated), "Slot time" from its ERP setting.
 */
static void bss_rates_slot(struct bcm4360_dev *dev, struct ieee80211_vif *vif,
			   struct ieee80211_bss_conf *info)
{
	static const u16 rr[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240,
				   360, 480, 540 };	/* 100 kbit/s */
	bool g5 = (dev->chanspec & 0xc000) == 0xc000;
	struct ieee80211_supported_band *sb =
		dev->hw->wiphy->bands[g5 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ];
	u16 basic = 0;
	int i, j;

	if (vif->cfg.assoc && sb)
		for (i = 0; i < sb->n_bitrates; i++)
			for (j = 0; j < 12; j++)
				if ((info->basic_rates & BIT(i)) &&
				    sb->bitrates[i].bitrate == rr[j])
					basic |= BIT(j);
	if (!basic)
		basic = BCM4360_RR_MANDATORY;
	if (dev->started)
		bcm4360_mac_suspend(dev);
	bcm4360_set_resp_rates(dev, g5, basic);
	dev->short_slot = vif->cfg.assoc && info->use_short_slot;
	bcm4360_set_slot(dev, g5, dev->short_slot);
	if (dev->started)
		bcm4360_mac_enable(dev);
	dev_info(&dev->pdev->dev, "response rates: basic %03x, slot %s\n",
		 basic, dev->short_slot || g5 ? "short" : "long");
}

static void bcm4360_op_bss_info_changed(struct ieee80211_hw *hw,
					struct ieee80211_vif *vif,
					struct ieee80211_bss_conf *info,
					u64 changed)
{
	struct bcm4360_dev *dev = hw_dev(hw);

	if (vif != dev->sta_vif)
		return;
	if (changed & BSS_CHANGED_BSSID) {
		bcm4360_set_bssid(dev, info->bssid ?: (const u8[ETH_ALEN]){},
				  vif->addr);
		/* station.md AMT entry 0: the peer (ampdu.md "Receive") */
		bcm4360_set_peer(dev, info->bssid ?: (const u8[ETH_ALEN]){});
		/* station.md "Beacon timing": at join */
		if (info->bssid && !is_zero_ether_addr(info->bssid))
			bcm4360_set_pretbtt(dev, 0x400);
	}
	if (changed & (BSS_CHANGED_BASIC_RATES | BSS_CHANGED_ERP_SLOT |
		       BSS_CHANGED_ASSOC))
		bss_rates_slot(dev, vif, info);
	if (!(changed & BSS_CHANGED_ASSOC))
		return;
	if (vif->cfg.assoc) {
		u64 before = bcm4360_tsf_read(dev);

		/* station.md "Beacon timing": at association */
		if (info->sync_tsf)
			bcm4360_tsf_adopt(dev, info->sync_tsf, info->beacon_int);
		if (info->dtim_period)
			bcm4360_set_dtim(dev, info->dtim_period);
		/* cal.md: the proprietary driver calibrates while joining */
		if (READ_ONCE(cal) & (BCM4360_CAL_TX | BCM4360_CAL_RX))
			bcm4360_calibrate(dev, READ_ONCE(cal));
		dev->bcn_seen = 0;
		dev_info(&dev->pdev->dev,
			 "associated: beacon interval %u TU, DTIM period %u, TSF %s (moved by %lld s)\n",
			 info->beacon_int, info->dtim_period,
			 info->sync_tsf ? "adopted" : "not adopted: no timestamp",
			 div_s64((s64)(info->sync_tsf - before), 1000000));
	} else {
		dev_info(&dev->pdev->dev,
			 "disassociated; %u own beacons, timestamp - TSF %lld..%lld us\n",
			 dev->bcn_seen, dev->bcn_dmin, dev->bcn_dmax);
		/* still on the BSS channel: mac80211 changes it afterwards */
		if (READ_ONCE(regdump))
			reg_dump(dev);
	}
}

/*
 * ampdu.md "Receive": accepting a session needs nothing from the hardware
 * (the microcode sends the block acks; mac80211 reorders). "Transmit":
 * the microcode aggregates marked frames; nothing to set up either.
 */
static int bcm4360_op_ampdu_action(struct ieee80211_hw *hw,
				   struct ieee80211_vif *vif,
				   struct ieee80211_ampdu_params *params)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	struct ieee80211_sta *sta = params->sta;
	struct bcm4360_txba *ba = &dev->txba[params->tid];
	const struct ieee80211_sta_ht_cap *hc = &sta->deflink.ht_cap;

	switch (params->action) {
	case IEEE80211_AMPDU_TX_START:
		if (!READ_ONCE(txba))
			return -EOPNOTSUPP;
		return IEEE80211_AMPDU_TX_START_IMMEDIATE;
	case IEEE80211_AMPDU_TX_OPERATIONAL:
		/* ampdu.md "Marking a frame": wl's limits for this MAC */
		spin_lock_bh(&dev->tx_lock);
		ba->win = clamp_t(u16, params->buf_size, 1, 64);
		ba->max = min_t(u8, ba->win, hc->mcs.rx_mask[2] ? 64 :
					     hc->mcs.rx_mask[1] ? 48 : 32);
		ba->density = max_t(u8, hc->ampdu_density, 5);
		spin_unlock_bh(&dev->tx_lock);
		dev_info(&dev->pdev->dev, "tx block ack session started, tid %u, window %u, max %u, density %u\n",
			 params->tid, ba->win, ba->max, ba->density);
		return 0;
	case IEEE80211_AMPDU_TX_STOP_CONT:
	case IEEE80211_AMPDU_TX_STOP_FLUSH:
	case IEEE80211_AMPDU_TX_STOP_FLUSH_CONT:
		spin_lock_bh(&dev->tx_lock);
		ba->win = 0;
		spin_unlock_bh(&dev->tx_lock);
		dev_info(&dev->pdev->dev, "tx block ack session stopped, tid %u\n",
			 params->tid);
		if (params->action == IEEE80211_AMPDU_TX_STOP_CONT)
			ieee80211_stop_tx_ba_cb_irqsafe(vif, sta->addr,
							params->tid);
		return 0;
	case IEEE80211_AMPDU_RX_START:
		if (!READ_ONCE(rxba))
			return -EOPNOTSUPP;
		fallthrough;
	case IEEE80211_AMPDU_RX_STOP:
		dev_info(&dev->pdev->dev, "rx block ack session %s, tid %u, window %u\n",
			 params->action == IEEE80211_AMPDU_RX_START ? "started" : "stopped",
			 params->tid, params->buf_size);
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

/*
 * tx.md "EDCA parameters". mac80211 queue numbers are VO, VI, BE, BK; the
 * hardware's queues BK, BE, VI, VO.
 */
static int bcm4360_op_conf_tx(struct ieee80211_hw *hw,
			      struct ieee80211_vif *vif,
			      unsigned int link_id, u16 queue,
			      const struct ieee80211_tx_queue_params *p)
{
	struct bcm4360_dev *dev = hw_dev(hw);

	if (queue > 3)
		return -EINVAL;
	if (dev->started)
		bcm4360_mac_suspend(dev);
	bcm4360_set_edca(dev, 3 - queue, p->txop * 32, p->cw_min, p->cw_max,
			 p->aifs);
	if (dev->started)
		bcm4360_mac_enable(dev);
	return 0;
}

static u64 bcm4360_op_get_tsf(struct ieee80211_hw *hw,
			      struct ieee80211_vif *vif)
{
	return bcm4360_tsf_read(hw_dev(hw));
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

/* debug: register writes of runtime changes from 5 GHz to this chanspec */
static int wtcs;
module_param(wtcs, int, 0444);
MODULE_PARM_DESC(wtcs, "Debug: log the register writes of the first 3 changes from 5 GHz to this chanspec (e.g. 4102 = 0x1006)");
static unsigned int wt_done;

static int bcm4360_op_config(struct ieee80211_hw *hw, int radio_idx,
			     u32 changed)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	u16 cs, from;
	bool trace;
	int err;

	if (!(changed & IEEE80211_CONF_CHANGE_CHANNEL))
		return 0;
	cs = chandef_to_chanspec(dev, &hw->conf.chandef);
	if (cs == dev->chanspec)
		return 0;
	if (dev->started)
		bcm4360_mac_suspend(dev);
	if (dev->tpc) {
		tpc_cap_update(dev);
		dev->itssi = READ_ONCE(itssi);
	}
	/* debug (txpower.md "Readback"): state before the channel set */
	if (dev->tpc && dev->txs_since_cs) {
		dev_info(&dev->pdev->dev, "channel change after %u tx status\n",
			 dev->txs_since_cs);
		bcm4360_txpwr_log(dev, "before channel change");
		dev->txs_since_cs = 0;
	}
	from = dev->chanspec;
	trace = wtcs && cs == wtcs && (from & 0xc000) && wt_done < 3;
	if (trace)
		bcm4360_wt_start(dev);
	err = bcm4360_set_channel(dev, cs);
	if (err)
		dev_err(&dev->pdev->dev, "channel %04x: error %d\n", cs, err);
	if (trace) {
		char what[40];

		snprintf(what, sizeof(what), "runtime %04x -> %04x #%u",
			 from, cs, ++wt_done);
		bcm4360_wt_dump(dev, what);
	}
	if (dev->started)
		bcm4360_mac_enable(dev);
	return err;
}

static void bcm4360_op_configure_filter(struct ieee80211_hw *hw,
					unsigned int changed_flags,
					unsigned int *total_flags, u64 multicast)
{
	struct bcm4360_dev *dev = hw_dev(hw);
	u32 f = 0;

	/* station.md "Filters"; multicast is always accepted */
	*total_flags &= FIF_ALLMULTI | FIF_CONTROL | FIF_OTHER_BSS |
			FIF_BCN_PRBRESP_PROMISC;
	if (*total_flags & FIF_OTHER_BSS)
		f |= MACCTL_PROMISC_ONLY;
	if ((*total_flags & FIF_CONTROL) || rxdbg)
		f |= MACCTL_KEEP_CTL;
	if (*total_flags & FIF_BCN_PRBRESP_PROMISC)
		f |= MACCTL_BCN_ALL;
	dev->rx_filter = f;
	bcm4360_macctl_mod(dev, MACCTL_PROMISC | MACCTL_BCN_ALL, f);
}

static const struct ieee80211_ops bcm4360_ops = {
	.tx			= bcm4360_op_tx,
	.wake_tx_queue		= bcm4360_op_wake_tx_queue,
	.start			= bcm4360_op_start,
	.stop			= bcm4360_op_stop,
	.add_interface		= bcm4360_op_add_interface,
	.remove_interface	= bcm4360_op_remove_interface,
	.config			= bcm4360_op_config,
	.configure_filter	= bcm4360_op_configure_filter,
	.bss_info_changed	= bcm4360_op_bss_info_changed,
	.get_tsf		= bcm4360_op_get_tsf,
	.conf_tx		= bcm4360_op_conf_tx,
	.ampdu_action		= bcm4360_op_ampdu_action,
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
	if (ht) {	/* tx.md "HT rates": MCS 0-7, 20 MHz, no short GI */
		struct ieee80211_sta_ht_cap hc = {
			.ht_supported = true,
			/* ampdu.md "Receive": wl's values */
			.ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K,
			.ampdu_density = IEEE80211_HT_MPDU_DENSITY_4,
			.mcs.rx_mask = { 0xff },
			.mcs.tx_params = IEEE80211_HT_MCS_TX_DEFINED,
		};
		int n = clamp(htrx, 1, 3);

		/* test: more receive streams, transmit one (TX_RX_DIFF) */
		if (n > 1) {
			memset(hc.mcs.rx_mask, 0xff, n);
			hc.mcs.tx_params |= IEEE80211_HT_MCS_TX_RX_DIFF;
		}
		if (ht40)
			hc.cap |= IEEE80211_HT_CAP_SUP_WIDTH_20_40;

		b2->ht_cap = hc;
		b5->ht_cap = hc;
	}
	hw->wiphy->bands[NL80211_BAND_2GHZ] = b2;
	hw->wiphy->bands[NL80211_BAND_5GHZ] = b5;
	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_MONITOR) |
				     BIT(NL80211_IFTYPE_STATION);
	/* mac80211 requires one queue per access category for HT; the
	 * driver stops and wakes them together */
	hw->queues = IEEE80211_NUM_ACS;
	hw->max_rates = 2;
	hw->max_rate_tries = 7;
	if (ht)
		ieee80211_hw_set(hw, AMPDU_AGGREGATION);	/* receive side only */
	hw->max_rx_aggregation_subframes = 64;
	ieee80211_hw_set(hw, REPORTS_TX_ACK_STATUS);
	ieee80211_hw_set(hw, RX_INCLUDES_FCS);
	ieee80211_hw_set(hw, SIGNAL_DBM);
	/* station.md "Station address"; random if the SPROM has none */
	ether_addr_copy(addr, dev->srom.macaddr);
	if (!is_valid_ether_addr(addr)) {
		dev_warn(d, "no valid address in the SPROM, using a random one\n");
		eth_random_addr(addr);
	}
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
	dev_info(d, "registered %s (monitor, station)\n", wiphy_name(hw->wiphy));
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
