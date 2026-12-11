// SPDX-License-Identifier: GPL-2.0-only
/*
 * TX power control (spec: txpower.md): estimated-power tables from the
 * SPROM PA parameters, per-core targets, hardware control on.
 */
#include <linux/delay.h>
#include "bcm4360.h"

#define PHY_TBL_ID	0x00d
#define PHY_TBL_OFF	0x00e
#define PHY_TBL_LO	0x00f
#define PHY_TBL_HI	0x010

static const s16 pa_default[BCM4360_RF_CORES][3] = {
	{ -183, 4825, -615 }, { -172, 4626, -631 }, { -173, 4535, -576 },
};

static u16 core_reg(u16 reg, int c)
{
	return reg + 0x200 * c;
}

/* txpower.md step 9, C semantics: division truncates towards 0 */
static u8 est_pwr(const s16 *pa, int n)
{
	s32 den = 32768 + pa[0] * n;
	s32 num = 512 * pa[1] + 32 * pa[2] * n;
	s32 e;

	if (!den)
		return 0x7f;
	e = (den / 2 + num) / den;
	return clamp(e, -8, 127) & 0xff;
}

static u8 pdoff_nibble(u16 w, int r)
{
	u8 v = r ? (w >> (4 * (r - 1))) & 0xf : w & 0xf;

	return v & 0x8 ? v | 0xf0 : v;	/* sign-extend 4 bits */
}

/* txpower.md step 10 */
static u32 det_offset(struct bcm4360_dev *dev, int entry, bool g5, int r)
{
	const struct bcm4360_srom *s = &dev->srom;
	u32 v = 0;
	int c;

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		u8 b;

		if (!g5) {
			if (entry != 5 || (s->pdoff2g40 & 0x8000))
				return 0;
			b = pdoff_nibble(s->pdoff2g40 >> (4 * c), 0);
		} else if (entry == 1 || entry == 5 || entry == 6) {
			b = pdoff_nibble(s->pdoff40[c], r);
		} else if (entry == 10) {
			b = pdoff_nibble(s->pdoff80[c], r);
		} else {
			return 0;
		}
		v |= (u32)b << (8 * c);
	}
	return v;
}

/* txpower.md "Setup"; targets in qdBm per core */
void bcm4360_txpwr_setup(struct bcm4360_dev *dev)
{
	bool g5 = (dev->chanspec & 0xc000) == 0xc000;
	int r = bcm4360_freq_range(dev);
	u8 pdgain = g5 ? dev->srom.pdgain5g : dev->srom.pdgain2g;
	u16 g8;
	int c, n;

	if (dev->itssi)
		bcm4360_idle_tssi(dev);

	g8 = bcm4360_phy_read(dev, 0x19e);
	bcm4360_phy_mod(dev, 0x19e, 0x0002, 0x0002);
	bcm4360_phy_mod(dev, 0x072, 0x0001, 0x0001);
	bcm4360_phy_mod(dev, 0x070, 0x8000, 0);
	bcm4360_phy_mod(dev, 0x070, 0x0100, 0x0100);
	bcm4360_phy_mod(dev, 0x072, 0x4000, 0x4000);
	for (c = 0; c < BCM4360_RF_CORES; c++)
		bcm4360_phy_mod(dev, core_reg(0x644, c), 0x007f, 20);
	bcm4360_phy_mod(dev, 0x071, 0x00ff,
			pdgain < 4 ? 0x96 : pdgain == 4 ? 0xdc : 0xc8);
	bcm4360_phy_mod(dev, 0x071, 0x0700, 0x0400);
	bcm4360_phy_mod(dev, 0x070, 0x0800, 0);
	bcm4360_phy_mod(dev, 0x070, 0x0400, 0x0400);

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		u8 maxp = dev->srom.maxp[c][r];
		int t = min_t(int, dev->tpc_cap, maxp ? maxp : dev->tpc_cap);

		dev->tpc_target[c] = max(t, 4);
		bcm4360_phy_mod(dev, core_reg(0x646, c), 0x00ff, dev->tpc_target[c]);
	}

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		const s16 *pa = dev->srom.pa[c][r];

		if (!pa[0])
			pa = pa_default[c];
		bcm4360_phy_write(dev, PHY_TBL_ID, 0x40 + 0x20 * c);
		bcm4360_phy_write(dev, PHY_TBL_OFF, 0);
		for (n = 0; n < 128; n++)
			bcm4360_phy_write(dev, PHY_TBL_LO, est_pwr(pa, n));
	}

	bcm4360_phy_write(dev, PHY_TBL_ID, 0x21);
	bcm4360_phy_write(dev, PHY_TBL_OFF, 0);
	for (n = 0; n < 24; n++) {
		u32 v = det_offset(dev, n, g5, r);

		bcm4360_phy_write(dev, PHY_TBL_HI, v >> 16);
		bcm4360_phy_write(dev, PHY_TBL_LO, v & 0xffff);
	}
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g8);
}

/*
 * Hardware control on, restore the indices saved at chanset step 5.13.
 * Open driver (txpower.md "Start index"): the saved indices belong to the
 * band they were saved on; after a band change start from the index last
 * used on the new band, or from 64 if there is none.
 */
void bcm4360_txpwr_enable(struct bcm4360_dev *dev)
{
	bool g5 = (dev->chanspec & 0xc000) == 0xc000;
	int c;

	for (c = 0; c < BCM4360_RF_CORES; c++)
		if (dev->tpc_saved[c] >= 0)
			dev->tpc_band_idx[dev->tpc_g5][c] = dev->tpc_saved[c];
	if (g5 != dev->tpc_g5)
		for (c = 0; c < BCM4360_RF_CORES; c++)
			dev->tpc_saved[c] = dev->tpc_band_idx[g5][c] >= 0 ?
					    dev->tpc_band_idx[g5][c] : 64;
	dev->tpc_g5 = g5;

	bcm4360_phy_mod(dev, 0x070, 0xe000, 0xe000);
	for (c = 0; c < BCM4360_RF_CORES; c++)
		if (dev->tpc_saved[c] >= 0)
			bcm4360_phy_mod(dev, core_reg(0x644, c), 0x007f,
					dev->tpc_saved[c]);
}

/* txpower.md "Readback" */
void bcm4360_txpwr_log(struct bcm4360_dev *dev, const char *what)
{
	int idx[BCM4360_RF_CORES], est[BCM4360_RF_CORES], c;

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		u16 i = bcm4360_phy_read(dev, core_reg(0x640, c));
		u16 e = bcm4360_phy_read(dev, core_reg(0x642, c));

		idx[c] = i & 0x8000 ? (i >> 8) & 0x7f : -1;
		est[c] = e & 0x100 ? (s8)(e & 0xff) : -999;
	}
	dev_info(&dev->pdev->dev,
		 "tx power %s: mode %x, index %d/%d/%d, estimated %d/%d/%d qdBm, target %u/%u/%u qdBm, idle tssi %03x/%03x/%03x\n",
		 what, bcm4360_phy_read(dev, 0x070) >> 13, idx[0], idx[1], idx[2],
		 est[0], est[1], est[2], dev->tpc_target[0], dev->tpc_target[1],
		 dev->tpc_target[2],
		 bcm4360_phy_read(dev, 0x645) & 0x3ff, bcm4360_phy_read(dev, 0x845) & 0x3ff,
		 bcm4360_phy_read(dev, 0xa45) & 0x3ff);
}

/* --- idle TSSI (phy-init.md step 7) --- */

#define TBL_TXGAIN	0x0c
#define TBL_AFE		0x07
#define ITSSI_SHIFT	2	/* open driver: 4 samples (wl: 1 at 20/40 MHz) */

static void tbl_w16(struct bcm4360_dev *dev, u16 id, u16 off, u16 v)
{
	bcm4360_phy_table_write16(dev, id, off, v);
}

static void gain_words(struct bcm4360_dev *dev, int k, u16 v)
{
	u16 g = bcm4360_phy_read(dev, 0x19e);

	bcm4360_phy_mod(dev, 0x19e, 0x0002, 0x0002);
	tbl_w16(dev, TBL_TXGAIN, 0x63 + 4 * k, v);
	tbl_w16(dev, TBL_TXGAIN, 0x73 + 4 * k, v);
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g);
}

static void btcx_override(struct bcm4360_dev *dev, bool on)
{
	int i;

	d11_write16(dev, 0x6b4, d11_read16(dev, 0x6b4) | 3);
	d11_write16(dev, 0x6b8, d11_read16(dev, 0x6b8) & 0xff3f);
	if (!on)
		return;
	d11_write16(dev, 0x6f0, 1);
	d11_read16(dev, 0x6f2);
	d11_write16(dev, 0x6b8, d11_read16(dev, 0x6b8) | 0x80);
	for (i = 0; i < 500 && (d11_read16(dev, 0x6b6) & 1); i++)
		udelay(100);
	d11_write16(dev, 0x6b8, d11_read16(dev, 0x6b8) | 0xc0);
}

/* step 6: playback of an amplitude-0 tone */
static void idle_playback(struct bcm4360_dev *dev)
{
	u16 r400;
	int c, i;

	for (c = 0; c < BCM4360_RF_CORES; c++)
		gain_words(dev, c, 0);
	bcm4360_crs_hold(dev);
	bcm4360_phy_mod(dev, 0x471, 0x0001, 0);
	bcm4360_phy_write(dev, 0x463, 0);
	bcm4360_phy_write(dev, 0x461, 0xffff);
	bcm4360_phy_write(dev, 0x462, 0x3c);
	r400 = bcm4360_phy_read(dev, 0x400);
	bcm4360_phy_mod(dev, 0x400, 0x0001, 0x0001);
	bcm4360_phy_mod(dev, 0x460, 0x0004, 0);
	bcm4360_phy_mod(dev, 0x460, 0x0001, 0);
	bcm4360_phy_mod(dev, 0x382, 0xc000, 0);
	bcm4360_phy_mod(dev, 0x460, 0x0001, 0x0001);
	for (i = 0; i < 100 && (bcm4360_phy_read(dev, 0x403) & 1); i++)
		udelay(10);
	bcm4360_phy_write(dev, 0x400, r400);
	bcm4360_crs_release(dev);
}

/* step 9 */
static void stop_playback(struct bcm4360_dev *dev)
{
	u16 r = bcm4360_phy_read(dev, 0x464);
	int c;

	if (r & 1)
		bcm4360_phy_mod(dev, 0x460, 0x0002, 0x0002);
	else if (r & 2)
		bcm4360_phy_mod(dev, 0x382, 0x8000, 0);
	bcm4360_phy_mod(dev, 0x460, 0x0004, 0);
	for (c = 0; c < BCM4360_RF_CORES; c++)
		gain_words(dev, c, 0);	/* values at the start of step 6 */
	bcm4360_reset_cca(dev);
}

/* steps 7-8 */
static u16 idle_sample(struct bcm4360_dev *dev, int c)
{
	static const u16 pr[3] = { 0x739, 0x73a, 0x725 };
	static const u16 ps[3] = { 0x0080, 0x0080, 0x0204 };
	u16 sv[BCM4360_RF_CORES][3];
	int k, j, i, sum = 0;

	for (k = 0; k < BCM4360_RF_CORES; k++)
		for (j = 0; j < 3; j++) {
			sv[k][j] = bcm4360_phy_read(dev, core_reg(pr[j], k));
			bcm4360_phy_write(dev, core_reg(pr[j], k), sv[k][j] | ps[j]);
		}
	udelay(1);
	for (k = BCM4360_RF_CORES - 1; k >= 0; k--)
		for (j = 2; j >= 0; j--)
			bcm4360_phy_write(dev, core_reg(pr[j], k), sv[k][j]);
	udelay(101);

	for (i = 0; i < 1 << ITSSI_SHIFT; i++) {
		int t;

		bcm4360_phy_write(dev, 0x392, 0);
		bcm4360_phy_write(dev, 0x393, 0);
		d11_write32(dev, 0x120, d11_read32(dev, 0x120) & ~0xc000);
		d11_write16(dev, 0x49e, 0);
		bcm4360_phy_write(dev, 0x394, 0x100 | (0x10 + c));
		bcm4360_phy_write(dev, 0x392, 0xffff);
		bcm4360_phy_write(dev, 0x393, 0xffff);
		bcm4360_phy_read(dev, 0x013);
		t = bcm4360_phy_read(dev, 0x012) >> 2;
		t &= 0x3ff;
		if (t >= 0x200)
			t -= 0x400;
		sum += t;
	}
	return (sum >> ITSSI_SHIFT) & 0x3ff;
}

static u16 idle_measure(struct bcm4360_dev *dev, int c)
{
	bool g2 = (dev->chanspec & 0xc000) != 0xc000;
	u16 g, r40f, r394, v;
	u16 tg[BCM4360_RF_CORES], pv[BCM4360_RF_CORES][5];
	u16 r4e[BCM4360_RF_CORES], r166[BCM4360_RF_CORES];
	static const u16 preg[5] = { 0x722, 0x732, 0x733, 0x734, 0x747 };
	int k, j;

	/* step 1 */
	g = bcm4360_phy_read(dev, 0x19e) & 0x0002;
	r40f = bcm4360_phy_read(dev, 0x40f) & 0x0200;
	bcm4360_phy_mod(dev, 0x40f, 0x0200, 0);
	r394 = bcm4360_phy_read(dev, 0x394);
	bcm4360_phy_mod(dev, 0x19e, 0x0002, 0x0002);

	/* steps 2-3 */
	for (k = 0; k < BCM4360_RF_CORES; k++) {
		tg[k] = bcm4360_phy_table_read16(dev, TBL_TXGAIN, 0x63 + 4 * k);
		for (j = 0; j < 5; j++)
			pv[k][j] = bcm4360_phy_read(dev, core_reg(preg[j], k));
	}
	for (k = 0; k < BCM4360_RF_CORES; k++) {
		bcm4360_phy_write(dev, core_reg(0x732, k), 0);
		bcm4360_phy_write(dev, core_reg(0x733, k), 0);
		bcm4360_phy_write(dev, core_reg(0x747, k), 0);
		bcm4360_phy_mod(dev, core_reg(0x734, k), 0x0038, 0);
		bcm4360_phy_mod(dev, core_reg(0x722, k), 0x0001, 0x0001);
		bcm4360_phy_mod(dev, core_reg(0x722, k), 0x0008, 0x0008);
		gain_words(dev, k, 0);
		r4e[k] = bcm4360_radio_read(dev, RADIO_CORE(0x04e, k));
		r166[k] = bcm4360_radio_read(dev, RADIO_CORE(0x166, k));
		v = bcm4360_phy_table_read16(dev, TBL_AFE, 0x17e + 0x10 * k) & 7;
		bcm4360_radio_mod(dev, RADIO_CORE(0x04e, k), 0x0e00, v << 9);
		bcm4360_radio_mod(dev, RADIO_CORE(0x166, k), 0x0002, 0x0002);
	}
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g);	/* step 4 */

	if (g2)
		btcx_override(dev, true);	/* step 5 */
	udelay(100);
	idle_playback(dev);
	udelay(100);
	v = idle_sample(dev, c);
	stop_playback(dev);
	if (g2)
		btcx_override(dev, false);

	/* step 11 */
	bcm4360_phy_mod(dev, 0x19e, 0x0002, 0x0002);
	for (k = 0; k < BCM4360_RF_CORES; k++) {
		bcm4360_phy_write(dev, core_reg(0x732, k), pv[k][1]);
		bcm4360_phy_write(dev, core_reg(0x733, k), pv[k][2]);
		bcm4360_phy_write(dev, core_reg(0x747, k), pv[k][4]);
		bcm4360_phy_write(dev, core_reg(0x722, k), pv[k][0]);
		bcm4360_phy_write(dev, core_reg(0x734, k), pv[k][3]);
		gain_words(dev, k, tg[k]);
		bcm4360_radio_write(dev, RADIO_CORE(0x04e, k), r4e[k]);
		bcm4360_radio_write(dev, RADIO_CORE(0x166, k), r166[k]);
	}
	bcm4360_phy_write(dev, 0x394, r394);
	bcm4360_phy_mod(dev, 0x40f, 0x0200, r40f);
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g);
	return v;
}

/* phy-init.md step 7, all three cores in the TX chain mask */
void bcm4360_idle_tssi(struct bcm4360_dev *dev)
{
	u16 r401;
	int c;

	bcm4360_crs_hold(dev);
	r401 = bcm4360_phy_read(dev, 0x401);
	bcm4360_phy_mod(dev, 0x401, 0x0007, 0x0007);
	bcm4360_phy_mod(dev, 0x401, 0x7000, 0x7000);
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		dev->idle_tssi[c] = idle_measure(dev, c);
		bcm4360_phy_mod(dev, core_reg(0x645, c), 0x03ff, dev->idle_tssi[c]);
	}
	bcm4360_phy_write(dev, 0x401, r401);
	bcm4360_crs_release(dev);
}
