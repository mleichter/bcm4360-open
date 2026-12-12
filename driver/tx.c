// SPDX-License-Identifier: GPL-2.0-only
/*
 * Transmit path (spec: tx.md): TX rings, TX header and PLCP construction,
 * TX status. One buffer and one descriptor per frame; the frame is copied
 * behind the offload header and the TX header into a preallocated
 * coherent buffer.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/ieee80211.h>
#include <linux/unaligned.h>

#include "bcm4360.h"

#define TOE_LEN		4	/* tx.md "Offload header" */
#define TX_PREFIX	(TOE_LEN + BCM4360_TXH_LEN)

#define TXD_SOF		BIT(31)
#define TXD_EOF		BIT(30)
#define TXD_IOC		BIT(29)
#define TXD_EOT		BIT(28)

#define DMA_TXPTR	0x04
#define DMA_STAT0	0x10
#define  DMA_STAT0_STATE 0xf0000000

/* tx.md "TX header" */
#define TXH_MACCTL	0x02
#define  TXH_AMPDU	BIT(6)
#define  TXH_EXPECT_ACK	BIT(7)
#define  TXH_HW_SEQ	BIT(11)
#define  TXH_FIRST_FRAG	BIT(14)
#define TXH_FIXED	0x04
#define TXH_CHANSPEC	0x06
#define TXH_HDRLEN	0x08
#define TXH_FRAMELEN	0x0a
#define TXH_FRAMEID	0x0c
#define TXH_SEQ		0x0e
#define TXH_RATE0	0x14
#define TXH_RATE_LEN	20
#define TXH_AMPDU_MAX	0x66	/* ampdu.md "Marking a frame" */
#define TXH_AMPDU_DENS	0x68
#define TXH_AMPDU_WIN	0x6a
#define TOE_EPOCH	BIT(1)	/* offload header byte 2 */
#define  TXR_CTL0	0x00
#define  TXR_CTL1	0x02
#define  TXR_CTL2	0x04
#define  TXR_PLCP	0x06
#define  TXR_RATE	0x0e
#define  TXR_FLAGS	0x10
#define   TXR_PROT_OFDM	BIT(0)
#define   TXR_RTS	BIT(2)
#define   TXR_CTS_SELF	BIT(3)
#define   TXR_LAST	BIT(5)
#define   TXR_PROT_SIG(s) (((s) & 0xf) << 8)

#define TXC0_CCK	0
#define TXC0_OFDM	1
#define TXC0_HT		2
#define TXC0_ONE	BIT(2)
#define TXC0_CORES(m)	((m) << 6)

static const u8 cck_rates[] = { 2, 4, 11, 22 };
static const u8 ofdm_rates[] = { 12, 18, 24, 36, 48, 72, 96, 108 };
static const u8 ofdm_code[] = { 0xb, 0xf, 0xa, 0xe, 0x9, 0xd, 0x8, 0xc };
/* tx.md "HT rates": MCS 0-7, 20 MHz, long GI, in 500 kbit/s */
static const u8 ht20_rate[] = { 13, 26, 39, 52, 78, 104, 117, 130 };
static const u16 ht40_rate[] = { 27, 54, 81, 108, 162, 216, 243, 270 };
#define TXC0_BW40	(1 << 14)

static int rate_index(const u8 *t, int n, u8 rate)
{
	int i;

	for (i = 0; i < n; i++)
		if (t[i] == rate)
			return i;
	return -1;
}

/* tx.md "PLCP header"; rate in 500 kbit/s, len including FCS */
static int build_plcp(u8 *p, u8 rate, unsigned int len)
{
	int i;

	memset(p, 0, 6);
	if (rate & BCM4360_RATE_HT) {	/* HT-SIG */
		p[0] = (rate & 7) | (rate & BCM4360_RATE_HT40 ? 0x80 : 0);
		p[1] = len;
		p[2] = len >> 8;
		p[3] = 0x07;
		return 0;
	}
	i = rate_index(ofdm_rates, ARRAY_SIZE(ofdm_rates), rate);
	if (i >= 0) {
		u32 v = ofdm_code[i] | (len & 0xfff) << 5;

		p[0] = v;
		p[1] = v >> 8;
		p[2] = v >> 16;
		return 0;
	}
	if (rate_index(cck_rates, ARRAY_SIZE(cck_rates), rate) >= 0) {
		unsigned int us;
		u8 svc = 0x04;

		switch (rate) {
		case 2:
			us = 8 * len;
			break;
		case 4:
			us = 4 * len;
			break;
		case 11:
			us = DIV_ROUND_UP(16 * len, 11);
			break;
		default:
			us = DIV_ROUND_UP(8 * len, 11);
			if (us * 11 - 8 * len >= 8)
				svc |= 0x80;
			break;
		}
		p[0] = rate * 5;
		p[1] = svc;
		p[2] = us;
		p[3] = us >> 8;
		return 0;
	}
	return -EINVAL;
}

/* tx.md: 802.11 MAC header length as wl puts it at TX header 0x08 */
static u8 mac_hdr_len(u16 fc)
{
	switch (fc & IEEE80211_FCTL_FTYPE) {
	case IEEE80211_FTYPE_CTL:
		return 16;
	case IEEE80211_FTYPE_DATA:
		return ((fc & (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS)) ==
			(IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS) ? 30 : 24) +
		       (fc & IEEE80211_STYPE_QOS_DATA ? 2 : 0);
	default:
		return 24;
	}
}

/*
 * tx.md "Entry flags" for protection @prot (BCM4360_PROT_*): the
 * protection frame's kind, modulation and PLCP SIGNAL value.
 */
static u16 prot_flags(unsigned int prot)
{
	u8 rate = prot & BCM4360_PROT_RATE;
	int i = rate_index(ofdm_rates, ARRAY_SIZE(ofdm_rates), rate);
	u16 f;

	if (!rate)
		return 0;
	f = prot & BCM4360_PROT_CTS_SELF ? TXR_CTS_SELF : TXR_RTS;
	if (i >= 0)
		return f | TXR_PROT_OFDM | TXR_PROT_SIG(ofdm_code[i]);
	return f | TXR_PROT_SIG(rate * 5);	/* CCK: rate in 100 kbit/s */
}

/* tx.md "Rate entry" and "PHY TX control words": one 20 MHz entry */
static int build_rate_entry(struct bcm4360_dev *dev, u8 *r, u8 rate,
			    unsigned int len, unsigned int prot)
{
	bool cck = rate_index(cck_rates, ARRAY_SIZE(cck_rates), rate) >= 0;
	int idx = cck ? rate_index(cck_rates, ARRAY_SIZE(cck_rates), rate)
		      : rate_index(ofdm_rates, ARRAY_SIZE(ofdm_rates), rate);

	if (build_plcp(r + TXR_PLCP, rate, len))
		return -EINVAL;
	if (rate & BCM4360_RATE_HT) {
		bool w40 = rate & BCM4360_RATE_HT40;

		/* tx.md "Control 1": sideband >> log2(frame width / 20) */
		put_unaligned_le16(TXC0_HT | TXC0_ONE | (w40 ? TXC0_BW40 : 0) |
				   TXC0_CORES(dev->tx_cores ?: 1), r + TXR_CTL0);
		put_unaligned_le16(((dev->chanspec >> 8) & 7) >> w40, r + TXR_CTL1);
		put_unaligned_le16(rate & 7, r + TXR_CTL2);
		put_unaligned_le16(w40 ? ht40_rate[rate & 7] : ht20_rate[rate & 7],
				   r + TXR_RATE);
		put_unaligned_le16(prot_flags(prot), r + TXR_FLAGS);
		return 0;
	}
	put_unaligned_le16((cck ? TXC0_CCK : TXC0_OFDM) | TXC0_ONE |
			   TXC0_CORES(dev->tx_cores ?: 1), r + TXR_CTL0);
	put_unaligned_le16((dev->chanspec >> 8) & 7, r + TXR_CTL1);
	put_unaligned_le16(idx, r + TXR_CTL2);
	put_unaligned_le16(rate, r + TXR_RATE);
	put_unaligned_le16(prot_flags(prot), r + TXR_FLAGS);
	return 0;
}

/*
 * @rates: @nent rates in 500 kbit/s, tried in order. One entry gives the
 * fixed-rate form, two wl's rate-selected form (tx.md "TX header" 0x04).
 * @prot: protection for every entry (BCM4360_PROT_*), 0 for none.
 */
static int build_txh(struct bcm4360_dev *dev, u8 *h, const u8 *frame,
		     unsigned int len, unsigned int fifo, unsigned int slot,
		     const u8 *rates, unsigned int nent, bool ack,
		     unsigned int prot)
{
	u16 fc = get_unaligned_le16(frame);
	u16 macctl = TXH_FIRST_FRAG;
	unsigned int e;

	memset(h, 0, BCM4360_TXH_LEN);
	for (e = 0; e < nent; e++)
		if (build_rate_entry(dev, h + TXH_RATE0 + e * TXH_RATE_LEN,
				     rates[e], len + 4, prot))
			return -EINVAL;
	h[TXH_RATE0 + (nent - 1) * TXH_RATE_LEN + TXR_FLAGS] |= TXR_LAST;

	if (ack)
		macctl |= TXH_EXPECT_ACK;
	if ((fc & IEEE80211_FCTL_FTYPE) != IEEE80211_FTYPE_CTL &&
	    !((fc & IEEE80211_FCTL_FTYPE) == IEEE80211_FTYPE_DATA &&
	      (fc & IEEE80211_STYPE_QOS_DATA)))
		macctl |= TXH_HW_SEQ;
	put_unaligned_le16(macctl, h + TXH_MACCTL);
	put_unaligned_le16(nent == 1 ? 0x0002 : 0, h + TXH_FIXED);
	put_unaligned_le16(dev->chanspec, h + TXH_CHANSPEC);
	h[TXH_HDRLEN] = mac_hdr_len(fc);
	put_unaligned_le16(len + 4, h + TXH_FRAMELEN);
	put_unaligned_le16((slot << 9 & 0x7e00) | (fifo & 7), h + TXH_FRAMEID);
	if (len >= 24 && (fc & IEEE80211_FCTL_FTYPE) != IEEE80211_FTYPE_CTL)
		put_unaligned_le16(get_unaligned_le16(frame + 22), h + TXH_SEQ);
	return 0;
}

/* --- rings --- */

int bcm4360_tx_ring_start(struct bcm4360_dev *dev, unsigned int fifo)
{
	struct bcm4360_txq *q = &dev->txq[fifo];
	u16 e = D11_DMA_TX(fifo);
	unsigned int i;

	for (i = 0; i < BCM4360_TX_SLOTS; i++) {
		if (!q->buf[i]) {
			q->buf[i] = dmam_alloc_coherent(&dev->pdev->dev,
							BCM4360_TX_BUF_SIZE,
							&q->buf_dma[i], GFP_KERNEL);
			if (!q->buf[i])
				return -ENOMEM;
		}
		q->skb[i] = NULL;
	}
	memset(dev->tx[fifo].cpu, 0, BCM4360_RING_BYTES);

	d11_write32(dev, e + DMA_CTL, 0);
	for (i = 0; i < 1000; i++) {
		if (!(d11_read32(dev, e + DMA_STAT0) & DMA_STAT0_STATE))
			break;
		udelay(10);
	}
	d11_write32(dev, e + DMA_CTL, DMA_TX_CTL_INIT);
	d11_write32(dev, e + DMA_ADDR_LO, lower_32_bits(dev->tx[fifo].dma));
	d11_write32(dev, e + DMA_ADDR_HI, DMA_ADDR_HI_PCIE);
	d11_write32(dev, e + DMA_TXPTR, lower_32_bits(dev->tx[fifo].dma));
	d11_write32(dev, e + DMA_CTL, DMA_TX_CTL_ON);
	q->wr = q->rd = 0;
	return 0;
}

bool bcm4360_tx_full(struct bcm4360_dev *dev, unsigned int fifo)
{
	struct bcm4360_txq *q = &dev->txq[fifo];

	return (q->wr + 1) % BCM4360_TX_SLOTS == q->rd;
}

/*
 * Queue one frame (802.11 header and body, no FCS) with @nent (1 or 2)
 * rates from @rates and protection @prot; @dur, if not 0, replaces the
 * frame's duration field. @cookie is handed back
 * by bcm4360_tx_status(). Caller holds tx_lock.
 */
int bcm4360_tx_queue(struct bcm4360_dev *dev, unsigned int fifo, void *cookie,
		     const u8 *frame, unsigned int len, const u8 *rates,
		     unsigned int nent, bool ack, unsigned int prot, u16 dur,
		     const struct bcm4360_txba *ba, u8 tid)
{
	struct bcm4360_txq *q = &dev->txq[fifo];
	unsigned int slot = q->wr;
	__le32 *d = (__le32 *)dev->tx[fifo].cpu + 4 * slot;
	u8 *b = q->buf[slot];
	int err;

	if (bcm4360_tx_full(dev, fifo))
		return -EBUSY;
	if (len < 10 || TX_PREFIX + len > BCM4360_TX_BUF_SIZE)
		return -EINVAL;
	/* tx.md "Offload header": short form */
	b[0] = 0x02;
	b[1] = b[2] = b[3] = 0;
	if (nent < 1 || nent > 2)
		return -EINVAL;
	err = build_txh(dev, b + TOE_LEN, frame, len, fifo, slot, rates, nent,
			ack, prot);
	if (err)
		return err;
	q->ampdu[slot] = ba && ba->win;
	if (q->ampdu[slot]) {	/* ampdu.md "Marking a frame", "Epoch" */
		u8 *h = b + TOE_LEN;

		if (q->agg.valid && (q->agg.tid != tid || q->agg.rate != rates[0]))
			q->agg.epoch = !q->agg.epoch;
		q->agg.valid = true;
		q->agg.tid = tid;
		q->agg.rate = rates[0];
		if (q->agg.epoch)
			b[2] |= TOE_EPOCH;
		put_unaligned_le16(get_unaligned_le16(h + TXH_MACCTL) | TXH_AMPDU,
				   h + TXH_MACCTL);
		h[TXH_AMPDU_MAX] = h[TXH_AMPDU_MAX + 1] = ba->max;
		put_unaligned_le16(0x1520 | ba->density, h + TXH_AMPDU_DENS);
		h[TXH_AMPDU_WIN] = ba->win - 1;
	}
	memcpy(b + TX_PREFIX, frame, len);
	if (dur)	/* tx.md "HT rates": duration field */
		put_unaligned_le16(dur, b + TX_PREFIX + 2);
	q->qtime[slot] = ktime_get();

	d[0] = cpu_to_le32(TXD_SOF | TXD_EOF | TXD_IOC |
			   (slot == BCM4360_TX_SLOTS - 1 ? TXD_EOT : 0));
	d[1] = cpu_to_le32((TX_PREFIX + len) & 0x7fff);
	d[2] = cpu_to_le32(lower_32_bits(q->buf_dma[slot]));
	d[3] = cpu_to_le32(DMA_ADDR_HI_PCIE);
	q->skb[slot] = cookie;
	q->nent[slot] = nent;
	q->rate[slot][0] = rates[0];
	q->rate[slot][1] = nent >= 2 ? rates[1] : 0;
	q->wr = (slot + 1) % BCM4360_TX_SLOTS;
	wmb();	/* buffer and descriptor before the pointer */
	d11_write32(dev, D11_DMA_TX(fifo) + DMA_TXPTR,
		    lower_32_bits(dev->tx[fifo].dma) + 16 * q->wr);
	return 0;
}

/*
 * tx.md "TX status": read all pending status entries and complete the
 * frames they name. Returns the number processed. Caller holds tx_lock.
 */
/* debug: how often each attempt-count pattern (words 2, 3) occurs */
static void txs_hist_add(struct bcm4360_dev *dev, u32 w2, u32 w3, u32 w4,
			 bool acked)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(dev->txs_hist); i++) {
		typeof(dev->txs_hist[0]) *h = &dev->txs_hist[i];

		if (h->n && (h->w2 != w2 || h->w3 != w3 || h->w4 != w4 ||
			     h->acked != acked))
			continue;
		h->w2 = w2;
		h->w3 = w3;
		h->w4 = w4;
		h->acked = acked;
		h->n++;
		return;
	}
}

/* debug: transmissions per rate pair (entries 0, 1) */
static void rate_hist_add(struct bcm4360_dev *dev, u8 r0, u8 r1,
			  const struct bcm4360_txs *s)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(dev->rate_hist); i++) {
		typeof(dev->rate_hist[0]) *h = &dev->rate_hist[i];

		if (h->n && (h->r0 != r0 || h->r1 != r1))
			continue;
		h->r0 = r0;
		h->r1 = r1;
		h->n++;
		h->tx0 += s->count[0];
		h->tx1 += s->count[1];
		h->acked += s->acked;
		return;
	}
}

void bcm4360_txs_hist_log(struct bcm4360_dev *dev)
{
	int i, b;

	if (dev->agg_hist[0] + dev->agg_hist[1] + dev->agg_hist[2] +
	    dev->agg_hist[3] + dev->agg_hist[4])
		dev_info(&dev->pdev->dev, "tx aggregates of 1/2-3/4-7/8-15/16+ MPDUs: %u/%u/%u/%u/%u\n",
			 dev->agg_hist[0], dev->agg_hist[1], dev->agg_hist[2],
			 dev->agg_hist[3], dev->agg_hist[4]);
	memset(dev->agg_hist, 0, sizeof(dev->agg_hist));
	if (dev->bar_sent)
		dev_info(&dev->pdev->dev, "tx block-ack requests after lost MPDUs: %u\n",
			 dev->bar_sent);
	dev->bar_sent = 0;
	if (dev->txq_waits)
		dev_info(&dev->pdev->dev, "tx: TXQs waited for ring space %u times\n",
			 dev->txq_waits);
	dev->txq_waits = 0;

	for (b = 0; b < 2; b++) {
		typeof(dev->txd[0]) *t = &dev->txd[b];

		if (!t->n)
			continue;
		dev_info(&dev->pdev->dev,
			 "tx delay %s GHz: %u frames, <1/<10/<100/<1000/>=1000 ms %u/%u/%u/%u/%u, max %lld ms\n",
			 b ? "5" : "2.4", t->n, t->lat[0], t->lat[1], t->lat[2],
			 t->lat[3], t->lat[4], div_s64(t->max_us, 1000));
		for (i = 1; i < 16; i++)
			if (t->supr[i])
				dev_info(&dev->pdev->dev,
					 "tx suppressed %s GHz: reason %d x%u\n",
					 b ? "5" : "2.4", i, t->supr[i]);
	}
	memset(dev->txd, 0, sizeof(dev->txd));

	for (i = 0; i < ARRAY_SIZE(dev->rate_hist) && dev->rate_hist[i].n; i++)
		dev_info(&dev->pdev->dev, "tx rates %s%u/%s%u: %u frames, %u + %u transmissions, %u acked\n",
			 (dev->rate_hist[i].r0 & 0xc0) == 0xc0 ? "MCS40-" :
			 dev->rate_hist[i].r0 & BCM4360_RATE_HT ? "MCS" : "kbit/s ",
			 dev->rate_hist[i].r0 & BCM4360_RATE_HT ?
			 dev->rate_hist[i].r0 & 7 : dev->rate_hist[i].r0 * 500,
			 (dev->rate_hist[i].r1 & 0xc0) == 0xc0 ? "MCS40-" :
			 dev->rate_hist[i].r1 & BCM4360_RATE_HT ? "MCS" : "kbit/s ",
			 dev->rate_hist[i].r1 & BCM4360_RATE_HT ?
			 dev->rate_hist[i].r1 & 7 : dev->rate_hist[i].r1 * 500,
			 dev->rate_hist[i].n, dev->rate_hist[i].tx0,
			 dev->rate_hist[i].tx1, dev->rate_hist[i].acked);
	memset(dev->rate_hist, 0, sizeof(dev->rate_hist));

	for (i = 0; i < ARRAY_SIZE(dev->txs_hist) && dev->txs_hist[i].n; i++)
		dev_info(&dev->pdev->dev, "tx status words 2/3 %08x %08x pkg2 %08x %s: %u\n",
			 dev->txs_hist[i].w2, dev->txs_hist[i].w3,
			 dev->txs_hist[i].w4,
			 dev->txs_hist[i].acked ? "acked" : "not acked",
			 dev->txs_hist[i].n);
	memset(dev->txs_hist, 0, sizeof(dev->txs_hist));
}

/*
 * ampdu.md "Status": the status covers the next N frames of the FIFO,
 * starting at q->rd; package 2 words 1 and 2 hold the acknowledgement
 * bitmap.
 */
static void ampdu_status(struct bcm4360_dev *dev, struct bcm4360_txq *q,
			 struct bcm4360_txs *s, const u32 *w,
			 void (*done)(struct bcm4360_dev *dev, void *cookie,
				      const struct bcm4360_txs *s))
{
	u64 bm = w[5] | (u64)w[6] << 32;
	unsigned int n = (w[0] >> 8) & 0x7f, i, last_lost;

	if (!n)		/* not sent at all (e.g. suppressed) */
		n = 1;
	/*
	 * ampdu.md "Status": unacknowledged MPDUs are not sent again; a
	 * block-ack request after the last of them moves the receiver's
	 * window on (otherwise its reorder buffer waits for them).
	 */
	last_lost = n;
	for (i = 0; i < n; i++)
		if (i >= 64 || !(bm & BIT_ULL(i)))
			last_lost = i;
	dev->agg_hist[n < 2 ? 0 : n < 4 ? 1 : n < 8 ? 2 : n < 16 ? 3 : 4]++;
	s->ampdu = true;
	/*
	 * The per-entry counts are MPDUs here; rate control wants
	 * transmissions of the aggregate: count an entry once if used.
	 */
	s->count[0] = !!s->count[0];
	s->count[1] = !!s->count[1];
	s->attempts = s->count[0] + s->count[1];
	for (i = 0; i < n && q->rd != q->wr; i++) {
		unsigned int r = q->rd;
		void *c = q->skb[r];

		q->skb[r] = NULL;
		q->rd = (r + 1) % BCM4360_TX_SLOTS;
		s->acked = i < 64 && (bm & BIT_ULL(i));
		s->ampdu_len = i ? 0 : n;
		s->ampdu_ack = i ? 0 : hweight64(bm & GENMASK_ULL(min(n, 64U) - 1, 0));
		s->bar = i == last_lost && !s->supr;
		done(dev, c, s);
	}
}

int bcm4360_tx_status(struct bcm4360_dev *dev,
		      void (*done)(struct bcm4360_dev *dev, void *cookie,
				   const struct bcm4360_txs *s))
{
	struct bcm4360_txs s;
	int n = 0, i;

	for (;;) {
		u32 w[8];
		unsigned int fifo, slot;
		struct bcm4360_txq *q;

		w[0] = d11_read32(dev, D11_TXSTATUS);
		if (w[0] == ~0U || !(w[0] & 1))
			break;
		for (i = 1; i < 8; i++)
			w[i] = d11_read32(dev, D11_TXSTATUS + 4 * (i % 4));
		if (dev->txs_logged < 16) {
			dev->txs_logged++;
			dev_info(&dev->pdev->dev, "tx status %08x %08x %08x %08x / %08x %08x %08x %08x\n",
				 w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
		}
		n++;
		if (!(w[4] & 1))
			continue;	/* wl drops a status without package 2 */

		s.w0 = w[0];
		s.w2 = w[2];
		s.frameid = w[0] >> 16;
		s.supr = (w[0] >> 4) & 0xf;
		s.acked = ((w[0] >> 8) & 0x7f) > 1 || (w[0] & BIT(15));
		txs_hist_add(dev, w[2], w[3], w[4], s.acked);

		fifo = s.frameid & 7;
		slot = (s.frameid >> 9) & 0x3f;
		if (fifo >= BCM4360_TX_RINGS || slot >= BCM4360_TX_SLOTS) {
			dev_warn_ratelimited(&dev->pdev->dev,
					     "tx status for unknown frame id %04x\n",
					     s.frameid);
			continue;
		}
		q = &dev->txq[fifo];
		/*
		 * tx.md "TX status": byte 0 of each half of words 2/3 counts
		 * the transmissions with that rate entry. A single-entry
		 * header reports an acknowledged frame with a 1 in the second
		 * half, which is no transmission: count entry 0 only.
		 */
		{	/* debug: delay and suppression per band */
			typeof(dev->txd[0]) *t =
				&dev->txd[(dev->chanspec & 0xc000) == 0xc000];
			s64 us = ktime_us_delta(ktime_get(), q->qtime[slot]);
			int b = us < 1000 ? 0 : us < 10000 ? 1 : us < 100000 ? 2 :
				us < 1000000 ? 3 : 4;

			t->n++;
			t->lat[b]++;
			t->supr[s.supr]++;
			t->max_us = max(t->max_us, us);
		}
		s.count[0] = w[2] & 0xff;
		s.count[1] = q->nent[slot] >= 2 ? (w[2] >> 16) & 0xff : 0;
		s.attempts = s.count[0] + s.count[1];
		s.ampdu = false;
		s.ampdu_len = s.ampdu_ack = 0;
		s.bar = false;
		rate_hist_add(dev, q->rate[slot][0], q->rate[slot][1], &s);
		/* frames complete in order: everything before slot is done too */
		while (q->rd != q->wr) {
			unsigned int r = q->rd;
			void *c = q->skb[r];

			if (r == slot)
				break;
			q->skb[r] = NULL;
			q->rd = (r + 1) % BCM4360_TX_SLOTS;
			done(dev, c, NULL);
		}
		if (q->rd == q->wr)
			continue;
		if (!q->ampdu[slot]) {
			void *c = q->skb[slot];

			q->skb[slot] = NULL;
			q->rd = (slot + 1) % BCM4360_TX_SLOTS;
			done(dev, c, &s);
			continue;
		}
		ampdu_status(dev, q, &s, w, done);
	}
	return n;
}

/* Drop all queued frames (MAC suspended). Caller holds tx_lock. */
void bcm4360_tx_flush(struct bcm4360_dev *dev,
		      void (*done)(struct bcm4360_dev *dev, void *cookie,
				   const struct bcm4360_txs *s))
{
	unsigned int f;

	for (f = 0; f < BCM4360_TX_RINGS; f++) {
		struct bcm4360_txq *q = &dev->txq[f];

		d11_write32(dev, D11_DMA_TX(f) + DMA_CTL, 0);
		while (q->rd != q->wr) {
			void *c = q->skb[q->rd];

			q->skb[q->rd] = NULL;
			q->rd = (q->rd + 1) % BCM4360_TX_SLOTS;
			done(dev, c, NULL);
		}
	}
}

/*
 * tx.md "EDCA parameters": block of queue @q (0-3 = BK, BE, VI, VO).
 * @txop in µs. Logs the previous contents (debug). MAC suspended.
 */
void bcm4360_set_edca(struct bcm4360_dev *dev, unsigned int q, u16 txop,
		      u16 cwmin, u16 cwmax, u8 aifs)
{
	u16 base = (q + 0x12) * 0x20, old[8], w[16] = {}, bo;
	int i;

	if (q > 3 || aifs < 1 || aifs > 15)
		return;
	if (q == 2 && !txop && aifs != 15)	/* as wl: VI without TXOP */
		aifs++;
	for (i = 0; i < 8; i++)
		old[i] = bcm4360_shm_read16(dev, SHM_SHARED, base + 2 * i);
	bo = d11_read16(dev, 0x65a) & cwmin;
	w[0] = txop;
	w[1] = cwmin;
	w[2] = cwmax;
	w[3] = cwmin;
	w[4] = aifs;
	w[5] = bo;
	w[6] = aifs + bo;
	w[7] = old[7] | 0x100;
	for (i = 0; i < 16; i++)
		bcm4360_shm_write16(dev, SHM_SHARED, base + 2 * i, w[i]);
	dev_info(&dev->pdev->dev,
		 "edca queue %u: txop %u us, cw %u/%u, aifsn %u (was %u, %u/%u, %u, w7 %04x)\n",
		 q, txop, cwmin, cwmax, aifs, old[0], old[1], old[2], old[4], old[7]);
}
