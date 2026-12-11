// SPDX-License-Identifier: GPL-2.0-only
/*
 * TX power control (spec: txpower.md): estimated-power tables from the
 * SPROM PA parameters, per-core targets, hardware control on.
 */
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
		 "tx power %s: mode %x, index %d/%d/%d, estimated %d/%d/%d qdBm, target %u/%u/%u qdBm\n",
		 what, bcm4360_phy_read(dev, 0x070) >> 13, idx[0], idx[1], idx[2],
		 est[0], est[1], est[2], dev->tpc_target[0], dev->tpc_target[1],
		 dev->tpc_target[2]);
}
