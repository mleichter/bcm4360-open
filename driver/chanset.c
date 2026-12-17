// SPDX-License-Identifier: GPL-2.0-only
/*
 * Channel set for the AC-PHY with radio 2069 (spec: chanset.md,
 * radio-2069-tuning.md). Only what chanset.md specifies so far is done;
 * the remaining steps are marked todo.
 */
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/unaligned.h>

#include "bcm4360.h"

#define TUNE_WORDS	58
#define TUNE_REGS	50
#define TUNE_RECORDS	77

#define CS_BAND_MASK	0xc000
#define CS_BW_MASK	0x3800

#define D11_IOCTL_CORE_FLAG	0x0010	/* chanset.md init-only step 8 */

/* radio-2069-tuning.md: radio register for record words 2..51 */
static const u16 tune_regs[TUNE_REGS] = {
	0x8e0, 0x8e1, 0x8dd, 0x8dc, 0x8e6, 0x8e7, 0x8c4, 0x8c5, 0x8e5, 0x8eb,
	0x8d6, 0x113, 0x8db, 0x8da, 0x8d7, 0x885, 0x886, 0x887, 0x8d9, 0x8d8,
	0x8c9, 0x8ca, 0x8cc, 0x8c7, 0x8c8, 0x892, 0x894, 0x895, 0x896, 0x897,
	0x899, 0x89a, 0x89b, 0x89c, 0x112, 0x629, 0x65b, 0x65e, 0x668, 0x11a,
	0x11b, 0x719, 0x630, 0x65c, 0x662, 0x66d, 0x893, 0x145, 0x146, 0x723,
};

static bool cs_is_5g(u16 cs)
{
	return cs & CS_BAND_MASK;
}

/* chanset.md "Frequency ranges" */
static int freq_range(struct bcm4360_dev *dev)
{
	u8 ch = dev->chanspec & 0xff;
	int f = 5000 + 5 * ch;
	u16 v = dev->srom.subband5gver;

	if (ch < 15)
		return 0;
	switch (v) {
	case 4:
	case 0xffff:	/* absent */
		if (f >= 5170 && f < 5250)
			return 1;
		if (f >= 5250 && f < 5500)
			return 2;
		return (f >= 5500 && f <= 5744) ? 3 : 4;
	case 0:
		if (f >= 5170 && f < 5500)
			return 1;
		return (f >= 5500 && f <= 5744) ? 2 : 3;
	case 1:
		if (f >= 5170 && f < 5250)
			return 1;
		return (f >= 5250 && f <= 5744) ? 2 : 3;
	default:
		if (f >= 4900 && f < 5100)
			return 1;
		return (f >= 5100 && f <= 5499) ? 2 : 3;
	}
}

static void phy_set(struct bcm4360_dev *dev, u16 reg, u16 bits)
{
	bcm4360_phy_mod(dev, reg, bits, bits);
}

static void phy_clr(struct bcm4360_dev *dev, u16 reg, u16 bits)
{
	bcm4360_phy_mod(dev, reg, bits, 0);
}

static u16 phy_core(u16 reg, int core)
{
	return reg + 0x200 * core;
}

static void d11_ioctl_mod(struct bcm4360_dev *dev, u32 mask, u32 val)
{
	u32 a = dev->d11->wrap + BCMA_IOCTL;
	u32 v = bcm4360_read32(dev, a);

	bcm4360_write32(dev, a, (v & ~mask) | (val & mask));
	bcm4360_read32(dev, a);
}

/* chanset.md "Reset CCA" (phyrev other than 2, 5, 6) */
static void reset_cca(struct bcm4360_dev *dev)
{
	u16 v;

	d11_ioctl_mod(dev, BCMA_IOCTL_FGC, BCMA_IOCTL_FGC);
	v = bcm4360_phy_read(dev, 0x001);
	bcm4360_phy_write(dev, 0x001, v | 0x4000);
	udelay(1);
	bcm4360_phy_write(dev, 0x001, v & ~0x4000);
	d11_ioctl_mod(dev, BCMA_IOCTL_FGC, 0);
	udelay(2);
}

static void crs_hold(struct bcm4360_dev *dev)
{
	int c;

	if (dev->crs_hold++ == 0) {
		bcm4360_phy_mod(dev, 0x140, 0x7, 0x4);
		phy_clr(dev, 0x2ed, 0x10);
		phy_clr(dev, 0x2f1, 0x10);
		phy_clr(dev, 0x2f5, 0x10);
		phy_clr(dev, 0x2f9, 0x10);
		for (c = 0; c < BCM4360_RF_CORES; c++)
			phy_set(dev, phy_core(0x6d4, c), 0x4000);
		bcm4360_phy_write(dev, 0x339, 0);
	}
	reset_cca(dev);
}

static void crs_release(struct bcm4360_dev *dev)
{
	int c;

	if (WARN_ON(!dev->crs_hold) || --dev->crs_hold)
		return;
	bcm4360_phy_mod(dev, 0x140, 0x7, cs_is_5g(dev->chanspec) ? 0x6 : 0x7);
	phy_set(dev, 0x2ed, 0x10);
	phy_set(dev, 0x2f1, 0x10);
	phy_set(dev, 0x2f5, 0x10);
	phy_set(dev, 0x2f9, 0x10);
	for (c = 0; c < BCM4360_RF_CORES; c++)
		phy_clr(dev, phy_core(0x6d4, c), 0x4000);
	bcm4360_phy_write(dev, 0x339, 0x0fff);
}

static void radio_set_bits(struct bcm4360_dev *dev, u16 reg, u16 bits, bool on)
{
	bcm4360_radio_mod(dev, reg, bits, on ? bits : 0);
}

/* chanset.md "Synthesiser restart" */
static void synth_restart(struct bcm4360_dev *dev)
{
	radio_set_bits(dev, 0x8e5, 0x4000, false);
	radio_set_bits(dev, 0x8d0, 0x0001, false);
	radio_set_bits(dev, 0x8e8, 0x0040, false);
	radio_set_bits(dev, 0x8dc, 0x2000, false);
	udelay(11);
	radio_set_bits(dev, 0x8d0, 0x0001, true);
	radio_set_bits(dev, 0x8e8, 0x0040, true);
	udelay(1);
	radio_set_bits(dev, 0x8dc, 0x2000, true);
}

/* radio-2069-tuning.md: record, fixed adjustments, 5 GHz PLL loop */
static void tune_radio(struct bcm4360_dev *dev, const u8 *rec, u8 ch, u8 rrev)
{
	int i;

	for (i = 0; i < TUNE_REGS; i++)
		bcm4360_radio_write(dev, tune_regs[i],
				    get_unaligned_le16(rec + 2 * (i + 2)));

	if (rrev < 4) {
		bcm4360_radio_write(dev, 0x323, 0x03e9);
		bcm4360_radio_write(dev, 0x523, 0x03e9);
		bcm4360_radio_mod(dev, 0x892, 0xff00, 0xa000);
	}
	if (ch == 4) {
		bcm4360_radio_write(dev, 0x8d6, 0x0ce4);
		bcm4360_radio_mod(dev, 0x8ec, 0x0070, 0x0050);
	}
	bcm4360_radio_mod(dev, 0x645, 0x7000, 0x7000);
	if (cs_is_5g(dev->chanspec)) {
		bcm4360_radio_mod(dev, 0x8c9, 0xff00, 0x0000);
		bcm4360_radio_mod(dev, 0x8c9, 0x00ff, 0x0002);
		bcm4360_radio_write(dev, 0x8ca, 0x0002);
		bcm4360_radio_mod(dev, 0x8cc, 0x00ff, 0x0002);
		bcm4360_radio_mod(dev, 0x8cc, 0xff00, 0xff00);
		bcm4360_radio_write(dev, 0x8c7, 0xffff);
		bcm4360_radio_write(dev, 0x8c8, 0xffff);
	}
	if (rrev > 3)
		bcm4360_radio_write(dev, 0x723, 0x83e0);

	synth_restart(dev);
}

/* chanset.md "Hardware ACI detector setup", MacBookPro11,1 defaults */
static void hwaci_setup(struct bcm4360_dev *dev, u8 phyrev, bool enable, bool board)
{
	u16 b = phyrev < 2 ? 0x550 : 0x5a0;
	const u16 s0 = 15, s1 = 15, n = 1, t1 = 1000, t2 = 500;
	u32 p = 300 * 10000 / 8;
	int c;

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		bcm4360_phy_mod(dev, phy_core(0x728, c), 0x3800, enable ? 0x0800 : 0);
		phy_set(dev, phy_core(0x721, c), 0x4000);
	}
	if (!board)
		return;
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		bcm4360_radio_mod(dev, RADIO_CORE(0x045, c), 0x0080, 0x0080);
		bcm4360_radio_mod(dev, RADIO_CORE(0x049, c), 0xe000, 0);
		bcm4360_radio_mod(dev, RADIO_CORE(0x049, c), 0x1800, 0);
		bcm4360_radio_mod(dev, RADIO_CORE(0x049, c), 0x0400, 0);
		bcm4360_radio_mod(dev, RADIO_CORE(0x049, c), 0x0300, 0);
		bcm4360_radio_mod(dev, RADIO_CORE(0x049, c), 0x0040, 0);
		bcm4360_radio_mod(dev, RADIO_CORE(0x049, c), 0x0080, 0);
	}
	bcm4360_phy_mod(dev, b, 0x0fff, 0xd | s0 << 4 | s0 << 8);
	bcm4360_phy_mod(dev, b + 1, 0x00ff, s1 | s1 << 4);
	bcm4360_phy_write(dev, b + 2, n);
	bcm4360_phy_write(dev, b + 3, n);
	bcm4360_phy_write(dev, b + 4, t1);
	bcm4360_phy_write(dev, b + 5, t1);
	bcm4360_phy_write(dev, b + 6, t2);
	bcm4360_phy_write(dev, b + 7, t2);
	bcm4360_phy_write(dev, b + 8, p & 0xffff);
	bcm4360_phy_write(dev, b + 9, p >> 16);
}

/* chanset.md "Band settings" step 8 */
static void w2nb_setup(struct bcm4360_dev *dev, bool on)
{
	int c;

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		bcm4360_phy_mod(dev, phy_core(0x729, c), 0x1000, on ? 0x1000 : 0);
		phy_set(dev, phy_core(0x721, c), 0x1000);
		if (on)
			bcm4360_radio_mod(dev, RADIO_CORE(0x033, c), 0xf000, 4 << 12);
	}
}

/* chanset.md "Interference mitigation"; after the first channel set */
void bcm4360_interference_on(struct bcm4360_dev *dev)
{
	u8 phyrev = d11_read16(dev, D11_PHY_VERSION) & 0xff;

	dev->aci_hw = true;
	dev->aci_w2nb = true;
	hwaci_setup(dev, phyrev, true, true);
	w2nb_setup(dev, true);
}

/* chanset.md "Init-only PHY settings", phyrev 0/1 */
static void init_only_settings(struct bcm4360_dev *dev, u8 phyrev)
{
	int c;

	phy_set(dev, 0x19e, 0x01c0);
	if (!cs_is_5g(dev->chanspec))
		bcm4360_phy_write(dev, 0x3c4, 0x0668);
	phy_set(dev, 0x19e, 0x0200);
	bcm4360_phy_mod(dev, 0x19e, 0x003c, 0x0010);
	bcm4360_phy_write(dev, 0x1f2, 0x00c8);
	if (phyrev < 2)
		bcm4360_phy_write(dev, 0x026, 0x0092);
	bcm4360_phy_write(dev, 0x1ed, 0x0050);
	bcm4360_phy_write(dev, 0x025, 0x0030);
	d11_ioctl_mod(dev, D11_IOCTL_CORE_FLAG, D11_IOCTL_CORE_FLAG);
	phy_clr(dev, 0x40f, 0x0200);
	phy_clr(dev, 0x2f1, 0x0020);
	phy_clr(dev, 0x2ed, 0x0020);
	phy_clr(dev, 0x2f9, 0x0020);
	phy_clr(dev, 0x2f5, 0x0020);
	bcm4360_phy_mod(dev, 0x2ef, 0x00ff, 0x0055);
	bcm4360_phy_mod(dev, 0x2eb, 0x00ff, 0x0055);
	bcm4360_phy_mod(dev, 0x2f7, 0x00ff, 0x0055);
	bcm4360_phy_mod(dev, 0x2f3, 0x00ff, 0x0055);
	bcm4360_phy_write(dev, 0x400, 0);
	phy_clr(dev, 0x1ca, 0x1000);
	reset_cca(dev);
	phy_set(dev, 0x072, 0x0004);
	phy_clr(dev, 0x1b0, 0x0020);
	phy_set(dev, 0x1b1, 0x1000);
	phy_clr(dev, 0x1b6, 0x8000);
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		phy_set(dev, phy_core(0x690, c), 0x0200);
		phy_set(dev, phy_core(0x690, c), 0x0400);
	}
	bcm4360_phy_write(dev, 0x1e6, 0x0030);
	hwaci_setup(dev, phyrev, false, true);
	bcm4360_phy_write(dev, 0x358, 0xc07f);
}

/* --- chanset.md "Analog filters and channel tables" --- */

#define CS_RECS		24	/* records C0-C23 of acphy-chanset-rev0.bin */
#define TBL_FEM		0x0a
#define TBL_AFE		0x07
#define CC_CHIPCTL	0x028
#define CC_GPIOOUT	0x064
#define CC_GPIOOUTEN	0x068
#define CC_GPIOCTL	0x06c

static void cc_mod(struct bcm4360_dev *dev, u16 reg, u32 mask, u32 val)
{
	u32 a = dev->cc->base + reg;

	bcm4360_write32(dev, a, (bcm4360_read32(dev, a) & ~mask) | (val & mask));
	bcm4360_read32(dev, a);
}

static void fem_map(struct bcm4360_dev *dev, u16 off)
{
	static const u8 map[32] = { [2] = 4, [6] = 4, [9] = 1, [18] = 4,
				    [22] = 4, [25] = 2 };
	int i;

	bcm4360_phy_write(dev, 0x00d, TBL_FEM);
	bcm4360_phy_write(dev, 0x00e, off);
	for (i = 0; i < ARRAY_SIZE(map); i++)
		bcm4360_phy_write(dev, 0x00f, map[i]);
}

/* front-end control, femctrl 2 / sub 1 (checked in bcm4360_chanset) */
static void fem_setup(struct bcm4360_dev *dev, const struct acpt_rec **c, u8 phyrev)
{
	fem_map(dev, 0x00);
	bcm4360_phy_table_write_rec(dev, c[0]);
	fem_map(dev, 0x40);
	phy_set(dev, 0x40a, 0x0100);
	bcm4360_phy_write(dev, 0x414, 0x0555);
	cc_mod(dev, CC_CHIPCTL, 0x8, 0x8);
	bcm4360_phy_mod(dev, 0x418, 0x003c, 4 << 2);
	if (phyrev != 0)
		phy_set(dev, 0x40a, 0x0200);
	cc_mod(dev, CC_GPIOOUT, 0xa0, 0);
	cc_mod(dev, CC_GPIOOUTEN, 0xa0, 0xa0);
	cc_mod(dev, CC_GPIOCTL, 0xa0, 0);
	if (dev->srom.boardflags2 & BIT(0))
		cc_mod(dev, CC_CHIPCTL, phyrev ? BIT(24) : BIT(2),
		       phyrev ? BIT(24) : BIT(2));
}

static u32 afe_read32(struct bcm4360_dev *dev, u16 lo, u16 hi)
{
	return (u32)bcm4360_phy_table_read16(dev, TBL_AFE, hi) << 16 |
	       bcm4360_phy_table_read16(dev, TBL_AFE, lo);
}

static void afe_write32(struct bcm4360_dev *dev, u16 lo, u16 hi, u32 v)
{
	bcm4360_phy_table_write16(dev, TBL_AFE, lo, v & 0xffff);
	bcm4360_phy_table_write16(dev, TBL_AFE, hi, (v >> 16) & 0x1ff);
}

static void afe_field(u32 *v, int shift, u32 val)
{
	*v = (*v & ~(0xffU << shift)) | (val & 0xff) << shift;
}

static void analog_filters(struct bcm4360_dev *dev, const struct acpt_rec **c,
			   u8 phyrev)
{
	static const u16 dac_base[BCM4360_RF_CORES] = { 0x3f0, 0x060, 0x0d0 };
	static const u8 dac_off[9] = { 0xb, 0xb, 0xc, 0xc, 0xe, 0xe, 0xf, 0xf, 0xa };
	static const u8 dac_shift[9] = { 0, 6, 0, 6, 0, 6, 0, 6, 0 };
	u8 bw = dev->rc_bw, x0, x12;
	u16 g2, lo, hi;
	u32 v;
	int core, i, mode;

	g2 = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);

	fem_setup(dev, c, phyrev);

	/* TX filter */
	for (core = 0; core < BCM4360_RF_CORES; core++)
		for (i = 0; i < 9; i++) {
			lo = 0x142 + 0x10 * core + i;
			hi = 0x362 + 0x10 * core + i;
			v = afe_read32(dev, lo, hi);
			afe_field(&v, 9, bw);
			afe_field(&v, 17, bw);
			afe_write32(dev, lo, hi, v);
		}

	/* DAC buffer */
	for (core = 0; core < BCM4360_RF_CORES; core++)
		for (i = 0; i < ARRAY_SIZE(dac_off); i++) {
			u16 e = dac_base[core] + dac_off[i];
			u16 d = bcm4360_phy_table_read16(dev, TBL_AFE, e);
			u16 f = ((d >> dac_shift[i]) & 0x20) | (dev->rc_cap & 0x1f);

			d = dac_shift[i] ? (d & 0x3f) | f << 6 : (d & 0xfc0) | f;
			bcm4360_phy_table_write16(dev, TBL_AFE, e, d);
		}

	/* RX filter */
	x0 = phyrev < 2 ? bw * 0xdd >> 8 : bw;
	x12 = phyrev < 2 ? bw * 0xd7 >> 8 : bw;
	for (mode = 0; mode < 3; mode++)
		for (core = 0; core < BCM4360_RF_CORES; core++) {
			if (mode < 2) {
				lo = 0x140 + mode + 0x10 * core;
				hi = 0x360 + mode + 0x10 * core;
			} else {
				lo = 0x441 + 2 * core;
				hi = 0x440 + 2 * core;
			}
			v = afe_read32(dev, lo, hi);
			afe_field(&v, 6, mode ? x12 : x0);
			afe_field(&v, 17, bw);
			afe_write32(dev, lo, hi, v);
		}

	for (i = 1; i <= 7; i++)
		bcm4360_phy_table_write_rec(dev, c[i]);
	for (i = 0; i < 3; i++) {
		bcm4360_phy_table_write16(dev, TBL_AFE, 0x3c6 + 0x10 * i, 0x0020);
		bcm4360_phy_table_write16(dev, TBL_AFE, 0x3c7 + 0x10 * i, 0x0020);
	}
	/* board flag for table 7 entry 0x080: clear on this board */
	if (phyrev < 2)
		bcm4360_phy_table_write_rec(dev, c[8]);

	bcm4360_phy_mod(dev, 0x19e, 0x0002, g2);
}

/* --- chanset.md "Band-dependent settings" --- */

#define TBL_TXIQLO	0x0c
#define TXGAIN_RECS	2	/* T0 2.4 GHz, T1 5 GHz (acphy-txgain-2069r4.bin) */

static void band_settings(struct bcm4360_dev *dev, const struct acpt_rec **tg,
			  u8 phyrev)
{
	bool g5 = cs_is_5g(dev->chanspec);
	u8 txmask = BIT(BCM4360_RF_CORES) - 1;
	u16 g3;
	int c;

	g3 = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);

	bcm4360_phy_write(dev, 0x1ec, g5 ? 0x9c40 : 0x0002);
	bcm4360_phy_mod(dev, 0x2e4, 0x3f00, g5 ? 0x0800 : 0x0f00);
	bcm4360_phy_table_write_rec(dev, tg[g5 ? 1 : 0]);
	if (dev->srom.pdgain5g == 9 || dev->srom.pdgain5g == 16)
		bcm4360_phy_table_write16(dev, TBL_AFE, 0x18e, g5 ? 0x0049 : 0);

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		phy_set(dev, phy_core(0x727, c), 0x0004);
		phy_clr(dev, phy_core(0x73c, c), 0x0010);
	}

	/* TSSI detector path (radio major revision 0) */
	bcm4360_radio_mod(dev, 0x548, 0x0001, 0x0001);
	bcm4360_radio_write(dev, 0x549, 0);
	bcm4360_radio_write(dev, 0x54a, 0);
	bcm4360_radio_write(dev, 0x54b, 0);
	bcm4360_radio_write(dev, 0x54c, 0);
	bcm4360_radio_mod(dev, 0x40b, 0x0001, 0);
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		if (!(txmask & BIT(c)))
			continue;
		bcm4360_radio_mod(dev, RADIO_CORE(0x01a, c), 0x00f0, 0x0010);
		bcm4360_radio_mod(dev, RADIO_CORE(0x01a, c), 0x0004, 0x0004);
		if (c == 0)
			bcm4360_radio_mod(dev, 0x54b, 0xff00, 0x0100);
		else if (c == 1)
			bcm4360_radio_mod(dev, 0x54b, 0x00ff, 0x0001);
		else
			bcm4360_radio_mod(dev, 0x54c, 0xff00, 0x0100);
		bcm4360_radio_mod(dev, RADIO_CORE(0x01a, c), 0x0300, 0);
		bcm4360_radio_mod(dev, RADIO_CORE(0x017, c), 0x0002, 0);
		bcm4360_radio_mod(dev, RADIO_CORE(0x01f, c), 0x0004, 0);
		bcm4360_radio_mod(dev, RADIO_CORE(0x170, c), 0x0100, 0x0100);
	}

	/* ACI detector (step 1 only) and w2nb with the interference mode */
	hwaci_setup(dev, phyrev, dev->aci_hw, false);
	w2nb_setup(dev, dev->aci_w2nb);

	/* clear TX IQ/LO coefficients */
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		int r;

		bcm4360_phy_write(dev, 0x00d, TBL_TXIQLO);
		bcm4360_phy_write(dev, 0x00e, 0x60 + 4 * c);
		bcm4360_phy_write(dev, 0x00f, 0);
		bcm4360_phy_write(dev, 0x00f, 0);
		bcm4360_phy_table_write16(dev, TBL_TXIQLO, 0x62 + 4 * c, 0);
		for (r = 2; r <= 5; r++)
			bcm4360_radio_write(dev, RADIO_CORE(r, c), 0);
		bcm4360_phy_write(dev, phy_core(0x6a0, c), 0);
		bcm4360_phy_write(dev, phy_core(0x6a1, c), 0);
	}

	if (phyrev < 2) {	/* software flag clear */
		bcm4360_phy_mod(dev, 0x2d1, 0x00f0, 0x0040);
		bcm4360_phy_mod(dev, 0x2d1, 0x0f00, 0x0400);
		bcm4360_phy_mod(dev, 0x2d2, 0x00f0, 0x0040);
		bcm4360_phy_mod(dev, 0x2d2, 0x0f00, 0x0400);
	}

	bcm4360_phy_mod(dev, 0x19e, 0x0002, g3);
}

/* --- chanset.md "Bandwidth-dependent settings" --- */

#define CS_BW_20	0x1000
#define CS_BW_40	0x1800
#define CS_BW_80	0x2000
#define TBL_DIG		0x04
#define TBL_14		0x14

struct bw_field {
	u16 reg, mask, v[3];	/* 20, 40, 80 MHz */
};

static const struct bw_field bw_fields[] = {
	{ 0x076, 0x0007, { 0x001, 0x002, 0x003 } },
	{ 0x140, 0x0800, { 0x800, 0x000, 0x000 } },
	{ 0x164, 0x0010, { 0x010, 0x000, 0x000 } },
	{ 0x180, 0x001f, { 0x015, 0x00b, 0x005 } },
	{ 0x181, 0x07ff, { 0x146, 0x181, 0x17a } },
	{ 0x182, 0x07ff, { 0x088, 0x05a, 0x09e } },
	{ 0x183, 0x07ff, { 0x146, 0x181, 0x17a } },
	{ 0x184, 0x07ff, { 0x76e, 0x793, 0x7ca } },
	{ 0x185, 0x07ff, { 0x1a8, 0x1b7, 0x1b2 } },
	{ 0x186, 0x07ff, { 0x0a3, 0x0c1, 0x0bd } },
	{ 0x187, 0x07ff, { 0x0f4, 0x102, 0x114 } },
	{ 0x188, 0x07ff, { 0x0a3, 0x0c1, 0x0bd } },
	{ 0x189, 0x07ff, { 0x684, 0x6c0, 0x6d6 } },
	{ 0x18a, 0x07ff, { 0x0ad, 0x0a9, 0x0a2 } },
	{ 0x18b, 0x07ff, { 0x0e5, 0x162, 0x16c } },
	{ 0x18c, 0x07ff, { 0x068, 0x042, 0x06f } },
	{ 0x18d, 0x07ff, { 0x0e5, 0x162, 0x16c } },
	{ 0x18e, 0x07ff, { 0x6be, 0x75c, 0x793 } },
	{ 0x18f, 0x07ff, { 0x19e, 0x1b3, 0x1b2 } },
	{ 0x190, 0x07ff, { 0x073, 0x0b1, 0x0b6 } },
	{ 0x191, 0x07ff, { 0x0b2, 0x0ed, 0x0ff } },
	{ 0x192, 0x07ff, { 0x073, 0x0b1, 0x0b6 } },
	{ 0x193, 0x07ff, { 0x5fe, 0x692, 0x6b4 } },
	{ 0x194, 0x07ff, { 0x0cc, 0x0af, 0x0a8 } },
	{ 0x1b5, 0x00ff, { 0x097, 0x08b, 0x097 } },
};

static const struct bw_field bw_fields_5g[] = {
	{ 0x250, 0x00ff, { 0x019, 0x032, 0x032 } },
	{ 0x261, 0x0fff, { 0x014, 0x028, 0x028 } },
	{ 0x262, 0x0fff, { 0x0c8, 0x190, 0x190 } },
	{ 0x263, 0x0fff, { 0x019, 0x032, 0x032 } },
};

static const struct bw_field bw_fields_tail[] = {
	{ 0x312, 0x00ff, { 0x0013, 0x0013, 0x0009 } },
	{ 0x313, 0xff00, { 0x1300, 0x1300, 0x0900 } },
};

static void bw_apply(struct bcm4360_dev *dev, const struct bw_field *f, int n, int b)
{
	int i;

	for (i = 0; i < n; i++)
		bcm4360_phy_mod(dev, f[i].reg, f[i].mask, f[i].v[b]);
}

static void table_write48(struct bcm4360_dev *dev, u16 id, u16 off,
			  u16 w0, u16 w1, u16 w2)
{
	bcm4360_phy_write(dev, 0x00d, id);
	bcm4360_phy_write(dev, 0x00e, off);
	bcm4360_phy_write(dev, 0x011, w0);
	d11_write16(dev, D11_PHY_DATA, w1);
	d11_write16(dev, D11_PHY_DATA, w2);
}

static void table_write8x3(struct bcm4360_dev *dev, u16 id, u16 off,
			   u8 a, u8 b, u8 c)
{
	bcm4360_phy_write(dev, 0x00d, id);
	bcm4360_phy_write(dev, 0x00e, off);
	bcm4360_phy_write(dev, 0x00f, a);
	bcm4360_phy_write(dev, 0x00f, b);
	bcm4360_phy_write(dev, 0x00f, c);
}

static void bw_settings(struct bcm4360_dev *dev, const struct acpt_rec **c,
			u8 phyrev)
{
	static const u8 p6ed[3] = { 0x0a, 0x14, 0x14 };
	static const u8 p6ef_lo[3] = { 0x17, 0x2a, 0x54 };
	static const u8 p6ef_hi[3] = { 0x0e, 0x16, 0x2c };
	static const u8 p6ef_fin[3] = { 0x0f, 0x1e, 0x3c };
	static const u16 t33[3][2] = { { 0xe800, 0x84 }, { 0x4800, 0x84 },
				       { 0x0800, 0x86 } };
	u16 bwf = dev->chanspec & CS_BW_MASK, g4, lo, hi;
	int b = bwf == CS_BW_20 ? 0 : bwf == CS_BW_40 ? 1 : 2;
	u8 q;
	u32 v;
	int core, i;

	g4 = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);

	bw_apply(dev, bw_fields, ARRAY_SIZE(bw_fields), b);
	if (cs_is_5g(dev->chanspec))
		bw_apply(dev, bw_fields_5g, ARRAY_SIZE(bw_fields_5g), b);
	bw_apply(dev, bw_fields_tail, ARRAY_SIZE(bw_fields_tail), b);

	for (core = 0; core < BCM4360_RF_CORES; core++) {
		bcm4360_phy_mod(dev, phy_core(0x6ed, core), 0x00ff, p6ed[b]);
		bcm4360_phy_mod(dev, phy_core(0x6ef, core), 0x00ff, p6ef_lo[b]);
		bcm4360_phy_mod(dev, phy_core(0x6ef, core), 0xff00, p6ef_hi[b] << 8);
	}
	for (core = 0; core < BCM4360_RF_CORES; core++)
		bcm4360_phy_mod(dev, phy_core(0x6ef, core), 0x00ff, p6ef_fin[b]);

	/* TX filter entry 8: bits 3-5 and 6-8 */
	q = phyrev < 2 ? 3 + b : (b == 2 ? 6 : 5);
	for (core = 0; core < BCM4360_RF_CORES; core++) {
		lo = 0x142 + 0x10 * core + 8;
		hi = 0x362 + 0x10 * core + 8;
		v = afe_read32(dev, lo, hi);
		v = (v & ~0x1f8U) | q << 3 | q << 6;
		afe_write32(dev, lo, hi, v);
	}

	if (phyrev == 0)
		bcm4360_phy_write(dev, PHY_BCAST | 0x6d4, b == 2 ? 0x0cc0 : 0x0c60);
	if (phyrev < 2 || phyrev == 3) {
		if (b == 0) {
			table_write8x3(dev, TBL_DIG, 0x01, 8, 6, 4);
			table_write8x3(dev, TBL_DIG, 0x3d, 4, 6, 8);
		} else {
			table_write8x3(dev, TBL_DIG, 0x01, 0, 0, 0);
			table_write8x3(dev, TBL_DIG, 0x3d, 0, 0, 0);
		}
	}
	for (core = 0; core < BCM4360_RF_CORES; core++) {
		bcm4360_phy_mod(dev, phy_core(0x73a, core), 0x0080,
				(phyrev == 0 && b != 2) ? 0 : 0x0080);
		phy_set(dev, phy_core(0x725, core), 0x0200);
	}
	if (b == 2) {
		table_write48(dev, TBL_14, 0x30, 0x0fd2, 0x0096, 0);
		table_write48(dev, TBL_14, 0x31, 0x0fc2, 0x0086, 0);
		table_write48(dev, TBL_14, 0x32, 0x0fd2, 0x0086, 0);
	}
	for (i = 0; i < 6; i++)
		bcm4360_phy_table_write_rec(dev, c[(b == 2 ? 15 : 9) + i]);
	table_write48(dev, TBL_14, 0x33, t33[b][0], t33[b][1], 0);
	bcm4360_phy_table_write_rec(dev, c[21]);
	bcm4360_phy_table_write_rec(dev, c[22]);
	if (phyrev != 2 && phyrev != 5 && phyrev != 6) {
		bcm4360_phy_write(dev, 0x197, b == 0 ? 0x0014 : 0x001e);
		bcm4360_phy_write(dev, 0x198, b == 0 ? 0x0010 : 0x0014);
	}

	bcm4360_phy_mod(dev, 0x19e, 0x0002, g4);
}

/* --- chanset.md steps 5.5 and 5.6 --- */

#define FARROW_ENT	12
#define FARROW_N	123
#define PDG_BIAS_SIZE	600
#define CCKDIGFILT_DEFAULT	1	/* NVRAM cckdigfilttype, absent here (srom.md) */

#define TBL_RECIP	0x11

struct chan_fw {
	const struct firmware *rx, *tx, *bias;
	const struct acpt_rec *recip;	/* record C23 */
};

/* chanset.md "Reciprocity coefficients": T[i] = round(512 sin(i pi / 128)) */
static const s16 recip_sin[64] = {
	  0,  13,  25,  38,  50,  63,  75,  88, 100, 112, 124, 137, 149, 161, 172, 184,
	196, 207, 219, 230, 241, 252, 263, 274, 284, 295, 305, 315, 325, 334, 344, 353,
	362, 371, 379, 388, 396, 404, 411, 419, 426, 433, 439, 445, 452, 457, 463, 468,
	473, 478, 482, 486, 490, 493, 497, 500, 502, 504, 506, 508, 510, 511, 511, 512,
};

static u32 recip_coef(u8 k)
{
	s16 sn = recip_sin[k & 63], cs = recip_sin[63 - (k & 63)], re, im;

	switch (k >> 6) {
	case 0: re = cs; im = -sn; break;
	case 1: re = -sn; im = -cs; break;
	case 2: re = -cs; im = sn; break;
	default: re = sn; im = cs; break;
	}
	return (re & 0x7ff) | (im & 0x7ff) << 11 | BIT(22);
}

static void recip_coeffs(struct bcm4360_dev *dev, const struct acpt_rec *c23)
{
	int r = freq_range(dev);
	u16 v = r ? dev->srom.rpcal5g[r - 1] : dev->srom.rpcal2g;
	u64 e = recip_coef(v & 0xff) | (u64)recip_coef(v >> 8) << 24;
	u16 g;
	int i;

	g = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);
	bcm4360_phy_table_write_rec(dev, c23);
	bcm4360_phy_write(dev, 0x00d, TBL_RECIP);
	bcm4360_phy_write(dev, 0x00e, 12);
	for (i = 12; i < 0x1d0; i++) {
		u64 x = i < 0x1cc ? e : 0;

		bcm4360_phy_write(dev, 0x011, x & 0xffff);
		d11_write16(dev, D11_PHY_DATA, (x >> 16) & 0xffff);
		d11_write16(dev, D11_PHY_DATA, x >> 32);
	}
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g);
}

static void elna_shm(struct bcm4360_dev *dev)
{
	/* bypass disabled for the band (MacBookPro11,1) */
	bcm4360_shm_write16(dev, SHM_SHARED, 0x032, 0x0032);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x180, 0x0527);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x182, 0x01f4);
}

/* debug: fixed CRS minimum power row on 2.4 GHz (0-14, -1: the spec's) */
static int crs2g = -1;
module_param(crs2g, int, 0644);
MODULE_PARM_DESC(crs2g, "Debug: CRS minimum power table row for all cores on 2.4 GHz (0-14; -1 = initial offset)");

/*
 * debug: PHY register writes after every channel set, to try wl's runtime
 * values (desense, CRS) without a rebuild: "reg[&mask]=val,..." in hex,
 * e.g. "299&ff=02,3c1=60"; 2.4 GHz only unless prefixed "5:" or "a:" (all)
 */
static char *physet = "";
module_param(physet, charp, 0644);
MODULE_PARM_DESC(physet, "Debug: PHY writes after each channel set, \"[5:|a:]reg[&mask]=val,...\" (hex; default band 2.4 GHz)");

/* debug: ChipCommon GPIO 1 and 2 as wl drives them (tx.md: outputs, high) */
static bool gpiowl;
module_param(gpiowl, bool, 0644);
MODULE_PARM_DESC(gpiowl, "Debug: drive ChipCommon GPIO 1 and 2 high like wl (default off: inputs)");

static void physet_apply(struct bcm4360_dev *dev)
{
	const char *p;
	bool g5 = cs_is_5g(dev->chanspec);

	if (READ_ONCE(gpiowl)) {
		cc_mod(dev, CC_GPIOOUT, 0x06, 0x06);
		cc_mod(dev, CC_GPIOOUTEN, 0x06, 0x06);
		dev_info(&dev->pdev->dev, "gpiowl: GPIO out/outen %08x/%08x\n",
			 bcm4360_read32(dev, dev->cc->base + CC_GPIOOUT),
			 bcm4360_read32(dev, dev->cc->base + CC_GPIOOUTEN));
	}
	kernel_param_lock(THIS_MODULE);	/* the string may be replaced via sysfs */
	p = physet;

	while (p && *p) {
		char tok[40], *t = tok, *eq, *am;
		size_t n = strcspn(p, ",");
		bool want = !g5;
		u32 reg, mask = 0xffff, val;

		if (n && n < sizeof(tok)) {
			memcpy(tok, p, n);
			tok[n] = 0;
			if (t[0] && t[1] == ':') {
				want = t[0] == 'a' || (t[0] == '5' && g5);
				t += 2;
			}
			eq = strchr(t, '=');
			if (eq) {
				*eq = 0;
				am = strchr(t, '&');
				if (am)
					*am = 0;
				if (want && !kstrtou32(t, 16, &reg) && reg < 0x1000 &&
				    !kstrtou32(eq + 1, 16, &val) &&
				    (!am || !kstrtou32(am + 1, 16, &mask))) {
					u16 old = bcm4360_phy_read(dev, reg);

					bcm4360_phy_mod(dev, reg, mask & 0xffff, val & mask & 0xffff);
					dev_info(&dev->pdev->dev, "physet: phy[0x%03x] %04x -> %04x\n",
						 reg, old, bcm4360_phy_read(dev, reg));
				}
			}
		}
		p += n;
		if (*p == ',')
			p++;
	}
	kernel_param_unlock(THIS_MODULE);
}

static void crs_min_pwr(struct bcm4360_dev *dev)
{
	static const u8 tbl[3][15] = {
		{ 0x2d, 0x30, 0x33, 0x35, 0x36, 0x39, 0x3c, 0x3f, 0x42, 0x44, 0x46, 0x48, 0x4b, 0x4e, 0x50 },
		{ 0x2c, 0x2e, 0x30, 0x32, 0x34, 0x36, 0x38, 0x3a, 0x3c, 0x3f, 0x42, 0x45, 0x47, 0x4a, 0x4c },
		{ 0x2d, 0x2f, 0x31, 0x33, 0x35, 0x36, 0x37, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3f, 0x41, 0x43 },
	};
	static const u16 r0[8] = { 0x324, 0x330, 0x321, 0x32d, 0x32a, 0x336, 0x327, 0x333 };
	static const u16 r12[4] = { 0x010, 0x012, 0x011, 0x013 };
	u16 bwf = dev->chanspec & CS_BW_MASK;
	int b = bwf == CS_BW_20 ? 0 : bwf == CS_BW_40 ? 1 : 2;
	u8 m[BCM4360_RF_CORES], d1, d2;
	int c, i;

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		s8 o = -30;	/* initial offset, phyrev < 2 */
		s8 k = b == 0 ? o + 0x22 : b == 1 ? o + 3 + 0x21 : o + 7 + 0x1e;

		if ((u8)k > 14)
			k = k < 0 ? 0 : 14;
		if (crs2g >= 0 && crs2g <= 14 && !cs_is_5g(dev->chanspec))
			k = crs2g;
		m[c] = tbl[b][k];
	}
	d1 = m[1] - m[0];
	d2 = m[2] - m[0];
	for (i = 0; i < ARRAY_SIZE(r0); i++)
		bcm4360_phy_mod(dev, r0[i], 0x00ff, m[0]);
	for (i = 0; i < ARRAY_SIZE(r12); i++)
		bcm4360_phy_write(dev, 0x900 | r12[i], d1 << 8 | d1);
	for (i = 0; i < ARRAY_SIZE(r12); i++)
		bcm4360_phy_write(dev, 0xb00 | r12[i], d2 << 8 | d2);
}

static void chan_phy_setup(struct bcm4360_dev *dev, const struct chan_fw *f,
			   const u8 *rec, u8 phyrev)
{
	static const u16 ec_s1[10] = { 0x0b54, 0x0290, 0x0004, 0x0a40, 0x0290,
				       0x0005, 0x0a06, 0x0240, 0x0005, 0x0080 };
	static const u16 ec_s0[10] = { 0x0a94, 0x0373, 0x0005, 0x0a93, 0x0298,
				       0x0004, 0x0a52, 0x021d, 0x0004, 0x0080 };
	u16 bwf = dev->chanspec & CS_BW_MASK, sb = (dev->chanspec >> 8) & 0x7;
	int b = bwf == CS_BW_20 ? 0 : bwf == CS_BW_40 ? 1 : 2;
	u8 ch = dev->chanspec & 0xff, txmask = BIT(BCM4360_RF_CORES) - 1;
	u16 freq = get_unaligned_le16(rec + 2), g, v;
	const u16 *w;
	const u8 *rx = NULL, *tx = NULL, *bias;
	int c, i;
	bool s;

	if (phyrev < 2) {
		phy_clr(dev, 0x410, 0x0008);
		phy_clr(dev, 0x410, 0x0380);
		for (c = 0; c < BCM4360_RF_CORES; c++) {
			phy_clr(dev, phy_core(0x73a, c), 0x0008);
			phy_clr(dev, phy_core(0x725, c), 0x0040);
			phy_clr(dev, phy_core(0x73a, c), 0x0010);
			phy_clr(dev, phy_core(0x725, c), 0x0080);
			phy_clr(dev, phy_core(0x73a, c), 0x0007);
			phy_clr(dev, phy_core(0x725, c), 0x0020);
		}
	}

	/* farrow resampler */
	for (i = 0; i < FARROW_N; i++) {
		size_t o = (b * FARROW_N + i) * FARROW_ENT;

		if (f->rx->data[o] == ch) {
			rx = f->rx->data + o + 4;
			tx = f->tx->data + o + 4;
			break;
		}
	}
	if (rx) {
		static const u16 rxr[2][4] = { { 0x19a, 0x19b, 0x19c, 0x199 },
					       { 0x1a1, 0x1a2, 0x1a3, 0x1a0 } };
		static const u16 txr[4] = { 0x603, 0x602, 0x607, 0x606 };
		int j;

		for (j = 0; j < 2; j++)
			for (i = 0; i < 4; i++)
				bcm4360_phy_write(dev, rxr[j][i], get_unaligned_le16(rx + 2 * i));
		for (i = 0; i < 4; i++)
			bcm4360_phy_write(dev, PHY_BCAST | txr[i], get_unaligned_le16(tx + 2 * i));
		bcm4360_phy_write(dev, PHY_BCAST | 0x601, bcm4360_phy_read(dev, 0x601));
	}

	/* TSSI detector bias: row pdgain of the band, column = frequency range */
	{
		u8 pdg = cs_is_5g(dev->chanspec) ? dev->srom.pdgain5g : dev->srom.pdgain2g;

		if (pdg >= PDG_BIAS_SIZE / 30)
			pdg = 0;	/* not in the table; never on known boards */
		bias = f->bias->data + 30 * pdg + 6 * freq_range(dev);
		g = bcm4360_phy_read(dev, 0x19e);
		phy_set(dev, 0x19e, 0x0002);
		for (c = 0; c < BCM4360_RF_CORES; c++)
			if (txmask & BIT(c))
				bcm4360_phy_table_write16(dev, TBL_AFE, 0x3cd + 0x10 * c,
							  (bias[c] & 7) | bias[3 + c] << 3);
		bcm4360_phy_mod(dev, 0x19e, 0x0002, g);
	}

	for (i = 0; i < 6; i++)
		bcm4360_phy_write(dev, 0x371 + i, get_unaligned_le16(rec + 2 * (52 + i)));

	if (b == 0) {
		phy_clr(dev, 0x164, 0x0010);
		bcm4360_phy_mod(dev, 0x30f, 0xc000, 0);
	} else if (b == 1) {
		bool upper = ((dev->chanspec >> 8) & 0x3f) == 0x19;

		bcm4360_phy_mod(dev, 0x164, 0x0010, upper ? 0x0010 : 0);
		bcm4360_phy_mod(dev, 0x30f, 0xc000, upper ? 0x4000 : 0);
	} else if (sb <= 3) {
		bcm4360_phy_mod(dev, 0x30f, 0xc000, sb << 14);
	}

	v = cs_is_5g(dev->chanspec) ? (b == 2 && phyrev < 2 ? 0x0100 : 0x00bf) : 0x00ff;
	for (i = 0; i < 4; i++)
		bcm4360_phy_write(dev, 0x31c + i, v);

	crs_min_pwr(dev);

	if (freq == 2484) {
		v = bcm4360_phy_read(dev, 0x3a9);
		bcm4360_phy_mod(dev, 0x3a9, 0x007f, v & 0x3f);
		phy_set(dev, 0x3a9, 0x0800);
		s = false;
	} else {
		v = bcm4360_phy_read(dev, 0x3a9);
		bcm4360_phy_mod(dev, 0x3a9, 0x007f, (v & 0x3f) | (CCKDIGFILT_DEFAULT & 2) << 5);
		bcm4360_phy_mod(dev, 0x3a9, 0x0800, ((CCKDIGFILT_DEFAULT & 4) >> 2) << 11);
		s = CCKDIGFILT_DEFAULT & 1;
	}
	w = s ? ec_s1 : ec_s0;
	for (i = 0; i < 10; i++)
		bcm4360_phy_write(dev, 0x0ec + i, w[i]);
	if (phyrev < 2)	/* more than one RX core on this board */
		recip_coeffs(dev, f->recip);
}

/* --- chanset.md "RX gain stages", 2.4 GHz values of the MacBookPro11,1 --- */

/* chanset.md "RX gain stages": board values of the current band */
static bool ext_lna(struct bcm4360_dev *dev)
{
	return dev->srom.boardflags & (cs_is_5g(dev->chanspec) ? BIT(28) : BIT(12));
}

struct rxg {
	u8 elna, triso, byp;	/* dB, dB, flag */
};

static struct rxg rxg_conv(const struct bcm4360_srom_rxgain *r, bool x)
{
	return (struct rxg){ x ? 2 * r->elna + 6 : 0, 2 * r->triso + 8, x ? r->byp : 0 };
}

/* mid/high sets fall back to the next lower one when unprogrammed */
static struct rxg rxg_sub(const struct bcm4360_srom_rxgain *r, bool x, struct rxg lower)
{
	u8 e = x ? r->elna : 0, b = x ? r->byp : 0, t = r->triso;

	if ((!e && !t && !b) || (e == 7 && t == 15 && b == 1))
		return lower;
	return (struct rxg){ 2 * e + 6, 2 * t + 8, b };
}

static struct rxg rx_gain(struct bcm4360_dev *dev, int c)
{
	const struct bcm4360_srom *s = &dev->srom;
	bool x = ext_lna(dev);
	struct rxg lo, mid;

	if (!cs_is_5g(dev->chanspec))
		return rxg_conv(&s->rx2g[c], x);
	lo = rxg_conv(&s->rx5g[c], x);
	if ((dev->chanspec & 0xff) < 100)
		return lo;
	mid = rxg_sub(&s->rx5gm[c], x, lo);
	return rxg_sub(&s->rx5gh[c], x, mid);
}

static u8 elna_db(struct bcm4360_dev *dev, int c)
{
	return rx_gain(dev, c).elna;
}

static u8 triso_db(struct bcm4360_dev *dev, int c)
{
	return rx_gain(dev, c).triso;
}

static void table_write8(struct bcm4360_dev *dev, u16 id, u16 off,
			 const u8 *v, int n)
{
	int i;

	bcm4360_phy_write(dev, 0x00d, id);
	bcm4360_phy_write(dev, 0x00e, off);
	for (i = 0; i < n; i++)
		bcm4360_phy_write(dev, 0x00f, v[i]);
}

static void rx_gain_stages(struct bcm4360_dev *dev, bool changed)
{
	static const u8 g1_2g[5] = { 0xff, 0x06, 0x0c, 0x12, 0x19 };
	static const u8 g1_5g[5] = { 0xfe, 0x04, 0x0a, 0x10, 0x17 };
	static const u8 g2_2g[6] = { 0xf8, 0xfc, 0xff, 0x02, 0x05, 0x09 };
	static const u8 g2_5g[6] = { 0xf8, 0xfb, 0xfe, 0x02, 0x05, 0x09 };
	static const u8 t0b_8[6] = { 0x0b, 0x0c, 0x0e, 0x20, 0x24, 0x28 };
	static const u8 t0b_10[7] = { 0, 0, 0, 3, 3, 3, 3 };
	bool g5 = cs_is_5g(dev->chanspec);
	const u8 *g1 = g5 ? g1_5g : g1_2g, *g2 = g5 ? g2_5g : g2_2g;
	u8 gain[10], idx[10], n;
	u16 g8, h;
	int c, i;

	g8 = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);
	h = bcm4360_phy_read(dev, 0x16c);
	phy_set(dev, 0x16c, 0x0040);

	/* LNA1 */
	for (i = 0; i < 6; i++) {
		gain[i] = g1[i ? i - 1 : 0];
		idx[i] = i ? i : 1;
	}
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		table_write8(dev, 0x44 + 0x20 * c, 0x08, gain, 6);
		table_write8(dev, 0x45 + 0x20 * c, 0x08, idx, 6);
	}
	table_write8(dev, 0x0b, 0x08, t0b_8, 6);

	/* LNA2 */
	n = (!g5 && ext_lna(dev)) ? (elna_db(dev, 0) >= 10 ? 4 : 5) : 6;
	for (i = 0; i < 7; i++) {
		gain[i] = i == 0 ? g2[0] : i <= n ? g2[i - 1] : g2[n - 1];
		idx[i] = i == 0 ? 1 : i <= n ? i : n;
	}
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		table_write8(dev, 0x44 + 0x20 * c, 0x10, gain, 7);
		table_write8(dev, 0x45 + 0x20 * c, 0x10, idx, 7);
	}
	table_write8(dev, 0x0b, 0x10, t0b_10, 7);

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		u8 e[2] = { elna_db(dev, c), elna_db(dev, c) };

		/* eLNA bypass supported on this board */
		bcm4360_phy_write(dev, phy_core(0x73e, c),
				  bcm4360_phy_read(dev, phy_core(0x73e, c)) & 0xfb3f);
		bcm4360_phy_mod(dev, phy_core(0x6f9, c), 0x7f00, (triso_db(dev, c) + 2) << 8);
		bcm4360_phy_mod(dev, phy_core(0x6f9, c), 0x007f, 2);
		table_write8(dev, 0x44 + 0x20 * c, 0x00, e, 2);
		if (changed) {
			bcm4360_phy_write(dev, PHY_BCAST | 0x73b, g5 ? 0x002c : 0x0018);
			bcm4360_phy_write(dev, PHY_BCAST | 0x726, 0x000c);
			memset(gain, !g5 ? 3 : ext_lna(dev) ? 7 : 0x10, 10);
			memset(idx, !g5 ? 2 : ext_lna(dev) ? 2 : 5, 10);
			table_write8(dev, 0x44 + 0x20 * c, 0x20, gain, 10);
			table_write8(dev, 0x45 + 0x20 * c, 0x20, idx, 10);
		}
	}

	bcm4360_phy_write(dev, 0x16c, h);
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g8);
}

/* --- chanset.md "Clip detectors" (step 5.9) --- */

#define GS_N		6

static const u8 gs_cnt[GS_N] = { 2, 6, 7, 10, 8, 8 };
static const u8 gs_off[GS_N] = { 0x00, 0x08, 0x10, 0x20, 0x60, 0x70 };

struct gain_stages {
	s8 g[GS_N][10];
	u8 x[GS_N][10];
};

static void gs_read(struct bcm4360_dev *dev, int c, struct gain_stages *st)
{
	int s, i;

	for (s = 0; s < GS_N; s++)
		for (i = 0; i < gs_cnt[s]; i++) {
			st->g[s][i] = bcm4360_phy_table_read16(dev, 0x44 + 0x20 * c,
							       gs_off[s] + i) & 0xff;
			st->x[s][i] = bcm4360_phy_table_read16(dev, 0x45 + 0x20 * c,
							       gs_off[s] + i) & 0xff;
		}
}

/* split(c, t, e): returns achieved gain, indices in n[] */
static s8 gain_split(const struct gain_stages *st, bool g5, u8 triso, u8 t,
		     bool e, u8 *n)
{
	static const u8 lim2g[GS_N] = { 43, 43, 43, 52, 52, 100 };
	static const u8 lim5g[GS_N] = { 47, 47, 47, 52, 52, 100 };
	const u8 *lim = g5 ? lim5g : lim2g;
	int o = e ? triso : 0, a = 0, s, j, i;
	u16 r = o + t;

	for (s = 0; s < GS_N; s++) {
		s8 rest = 0;

		for (j = s + 1; j < GS_N; j++)
			rest += st->g[j][0];
		for (i = gs_cnt[s] - 1; i > 0; i--) {
			s8 gi = st->g[s][i];

			if (st->x[s][i] == st->x[s][0] ||
			    (gi <= (s8)(r - rest) && a + gi <= lim[s] + o))
				break;
		}
		n[s] = st->x[s][i];
		a += st->g[s][i];
		r -= st->g[s][i];
		if (s == 3) {
			if (r % 3 == 2)
				r++;
			if (r > 30)
				r = 30;
		}
	}
	return (s8)(a - o);
}

static s8 gain_words(struct bcm4360_dev *dev, const struct gain_stages *st,
		     int c, u16 reg, u8 t, bool e, bool init_gain)
{
	bool g5 = cs_is_5g(dev->chanspec);
	u8 n[GS_N];
	s8 a = gain_split(st, g5, triso_db(dev, c), t, e, n);

	bcm4360_phy_write(dev, phy_core(reg, c), n[3] << 7 | n[2] << 4 | n[1] << 1);
	bcm4360_phy_write(dev, phy_core(reg + 1, c),
			  n[5] << 8 | n[4] << 4 | (e ? 0x8 : 0x4));
	if (init_gain) {
		bcm4360_phy_write(dev, 0x00d, TBL_AFE);
		bcm4360_phy_write(dev, 0x00e, 0xf9 + c);
		bcm4360_phy_write(dev, 0x00f, n[5] << 13 | n[4] << 10 | n[3] << 6 |
				  n[2] << 3 | n[1]);
	}
	return a;
}

/* nearest of two neighbouring thresholds, ties go up; -1 if outside */
static int thr_level(const int *t, int n, int v)
{
	int k;

	for (k = 0; k < n; k++)
		if (t[k] <= v && v <= t[k + 1])
			return (v - t[k] < t[k + 1] - v) ? k : k + 1;
	return -1;
}

/*
 * Debug: the low clip detector level is written into one of three fields of
 * radio 0x045 (bit 7, bits 8-9 or bit 6) and the others keep their values,
 * so bit 6 set on a 5 GHz channel (level 6) survives on 2.4 GHz after a scan.
 * clipfix=1 clears it for levels 0-5 (wl's state on 2.4 GHz in the trace).
 */
static bool clipfix;
module_param(clipfix, bool, 0644);
MODULE_PARM_DESC(clipfix, "Debug: clear radio 0x045 bit 6 for low clip levels 0-5");

static void clip_lo(struct bcm4360_dev *dev, const struct gain_stages *st,
		    int c, int lo, bool h)
{
	static const int t[8] = { -40, -5, 20, 40, 55, 80, 100, 116 };
	static const u8 det[8] = { 0, 0, 1, 1, 1, 1, 2, 2 };
	static const u8 val[8] = { 1, 0, 1, 2, 0, 3, 1, 0 };
	u16 a = bcm4360_phy_read(dev, phy_core(0x6dc, c));
	u16 b = bcm4360_phy_read(dev, phy_core(0x6dd, c));
	int n1 = (a >> 1) & 7, n2 = (a >> 4) & 7, n3 = (a >> 7) & 15;
	int n4 = (b >> 4) & 7, n5 = (b >> 8) & 7, v, j;
	u16 reg = RADIO_CORE(0x045, c);

	v = lo + st->g[0][a & 1] + st->g[1][n1] + st->g[2][n2] +
	    st->g[3][n3] + st->g[4][n4];
	if (h)
		v -= triso_db(dev, c);
	v *= 10;
	if (v < t[0]) {
		j = 0;
	} else if (v > t[7]) {
		j = 7;
		if (v - t[7] > 20 && n4 && n5 != 7) {
			bcm4360_phy_mod(dev, phy_core(0x6dd, c), 0x0070, (n4 - 1) << 4);
			bcm4360_phy_mod(dev, phy_core(0x6dd, c), 0x0700, (n5 + 1) << 8);
		}
	} else {
		j = thr_level(t, 7, v);
	}
	bcm4360_phy_mod(dev, phy_core(0x6ee, c), 0x0003, det[j]);
	if (READ_ONCE(clipfix) && j < 6)	/* level 6/7 bit left from 5 GHz */
		bcm4360_radio_mod(dev, reg, 0x0040, 0);
	if (j < 2)
		bcm4360_radio_mod(dev, reg, 0x0080, val[j] << 7);
	else if (j < 6)
		bcm4360_radio_mod(dev, reg, 0x0300, val[j] << 8);
	else
		bcm4360_radio_mod(dev, reg, 0x0040, val[j] << 6);
}

static void clip_hi(struct bcm4360_dev *dev, const struct gain_stages *st,
		    int c, int hi, bool h)
{
	static const u8 u[12] = { 0, 19, 35, 49, 60, 70, 80, 88, 95, 102, 109, 115 };
	static const u8 v2g[12] = { 0, 19, 35, 49, 60, 70, 80, 92, 105, 120, 130, 140 };
	static const u8 v5g[12] = { 0, 19, 35, 49, 60, 70, 80, 96, 113, 130, 155, 180 };
	bool g5 = cs_is_5g(dev->chanspec);
	const u8 *vv = g5 ? v5g : v2g;
	int r0[12], r1[12], r2[12], *rt, w, i, rng, lvl;
	u16 a = bcm4360_phy_read(dev, phy_core(0x6dc, c));

	for (i = 0; i < 12; i++) {
		r0[i] = u[i] - 340;
		r1[i] = u[i] - 280;
		r2[i] = vv[i] - 220;
	}
	w = hi + st->g[0][0] - (st->g[1][5] - st->g[1][(a >> 1) & 7]);
	if (h)
		w -= triso_db(dev, c);
	w *= 10;
	if (w <= r0[0]) {
		rng = 0;
		lvl = 0;
	} else if (w >= r2[11]) {
		rng = 2;
		lvl = 11;
	} else {
		rng = w > r1[11] ? 2 : w < r1[0] ? 0 : 1;
		rt = rng == 2 ? r2 : rng ? r1 : r0;
		lvl = thr_level(rt, 11, w);
		if (lvl < 0)
			lvl = 11;
	}
	bcm4360_phy_mod(dev, phy_core(0x6ee, c), 0x000c, rng << 2);
	bcm4360_radio_mod(dev, RADIO_CORE(g5 ? 0x033 : 0x02c, c), 0x00f0,
			  (lvl + 4) << 4);
}

static int clip_floor(struct bcm4360_dev *dev, int c, s8 p, bool e, s8 g0)
{
	static const s8 base[3] = { -66, -63, -60 };
	static const u8 k[3] = { 25, 22, 19 };
	u16 bw = dev->chanspec & CS_BW_MASK;
	int b = bw == CS_BW_20 ? 0 : bw == CS_BW_40 ? 1 : 2;
	int f = base[b];

	if (e)
		f += triso_db(dev, c) - g0 * rx_gain(dev, c).byp;
	return max(f, -(k[b] + p));
}

static void clip_detectors(struct bcm4360_dev *dev)
{
	bool x = ext_lna(dev);
	bool h = false, e1 = x && h, e2 = x;
	bool b20 = (dev->chanspec & CS_BW_MASK) == CS_BW_20;
	u8 t3 = 15, t4 = x ? 15 : 25;
	struct gain_stages st;
	u16 g8;
	int c;

	g8 = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		s8 a1, a2, a3, g0;
		int m1, m2, f1, f2, lo, hi;

		gs_read(dev, c, &st);
		gain_words(dev, &st, c, 0x6dc, 0x45, e1, true);
		a1 = gain_words(dev, &st, c, 0x6de, 0x30, e1, false);
		a2 = gain_words(dev, &st, c, 0x6e0, 0x23, e2, false);
		gain_words(dev, &st, c, 0x6e4, t4, e2, false);
		a3 = gain_words(dev, &st, c, 0x6e2, t3, true, false);

		g0 = st.g[0][bcm4360_phy_read(dev, phy_core(0x6dc, c)) & 1];
		f1 = clip_floor(dev, c, a2, e2, g0);
		f2 = clip_floor(dev, c, a3, true, g0);
		m1 = min((e1 ? triso_db(dev, c) : 0) - 16 - g0, 23 - a1);
		m2 = min((e2 ? triso_db(dev, c) : 0) - 16 - g0, 23 - a2);
		if (b20) {
			lo = (m1 + f1) >> 1;
			hi = (m2 + f2) >> 1;
		} else {
			lo = -((-39 * m1 - 26 * f1) >> 6);
			hi = -((-39 * m2 - 26 * f2) >> 6);
		}
		clip_lo(dev, &st, c, lo, h);
		clip_hi(dev, &st, c, hi, h);
	}
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g8);
}

/* --- chanset.md "Desense defaults" (step 5.10) --- */

static void desense_defaults(struct bcm4360_dev *dev)
{
	static const u16 crs[8] = { 0x324, 0x330, 0x321, 0x32d,
				    0x32a, 0x336, 0x327, 0x333 };
	u16 g8;
	int i;

	g8 = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);
	for (i = 0; i < 8; i++)
		bcm4360_phy_mod(dev, crs[i], 0xff00, 0x3600);
	for (i = 0; i < 4; i++)
		bcm4360_phy_write(dev, 0x304 + 3 * i, 0x4e51);
	if (!cs_is_5g(dev->chanspec)) {
		bcm4360_phy_write(dev, 0x299, 0x4477);
		bcm4360_phy_write(dev, 0x3c1, 0x0010);
	}
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g8);
}

/* --- chanset.md "Radio calibration poll" (step 5.11) --- */

static void radio_cal_poll(struct bcm4360_dev *dev, u8 rrev)
{
	int c, i;

	radio_set_bits(dev, 0x8ea, 0x0080, true);
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		u16 s739 = bcm4360_phy_read(dev, phy_core(0x739, c));
		u16 s73a = bcm4360_phy_read(dev, phy_core(0x73a, c));
		u16 s725 = bcm4360_phy_read(dev, phy_core(0x725, c));
		u16 r;

		phy_set(dev, phy_core(0x739, c), 0x0080);
		phy_set(dev, phy_core(0x725, c), 0x0004);
		bcm4360_radio_mod(dev, RADIO_CORE(0x121, c), 0x1000, 0);
		udelay(100);
		bcm4360_radio_mod(dev, RADIO_CORE(0x121, c), 0x1000, 0x1000);
		r = bcm4360_radio_read(dev, RADIO_CORE(0x122, c));
		bcm4360_radio_write(dev, RADIO_CORE(0x122, c), r | 0x000f);
		for (i = 0; i < 10; i++) {
			udelay(10);
			if ((bcm4360_radio_read(dev, RADIO_CORE(0x144, c)) & 3) == 3)
				break;
		}
		if (i == 10)
			dev_warn(&dev->pdev->dev, "radio cal poll: core %d timed out\n", c);
		bcm4360_radio_write(dev, RADIO_CORE(0x122, c), r & 0xfff0);
		bcm4360_phy_write(dev, phy_core(0x725, c), s725);
		bcm4360_phy_write(dev, phy_core(0x739, c), s739);
		bcm4360_phy_write(dev, phy_core(0x73a, c), s73a);
	}
	radio_set_bits(dev, 0x8ea, 0x0080, false);

	if (rrev < 4) {
		radio_set_bits(dev, 0x8ea, 0x0080, true);
		for (c = 0; c < BCM4360_RF_CORES; c++) {
			bcm4360_radio_mod(dev, RADIO_CORE(0x15f, c), 0x0030, 0x0030);
			for (i = 0; i < 14; i++)
				bcm4360_radio_write(dev, RADIO_CORE(0x135 - i, c),
					~bcm4360_radio_read(dev, RADIO_CORE(0x143 - i, c)));
		}
		radio_set_bits(dev, 0x8ea, 0x0080, false);
	}
}

/* --- chanset.md "TX gain by index" (step 5.12) --- */

#define TBL_TXGAIN	0x20

static void tx_gain_by_index(struct bcm4360_dev *dev)
{
	u16 g8, w0, w1, w2;
	int c;

	g8 = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		bcm4360_phy_write(dev, 0x00d, TBL_TXGAIN);
		bcm4360_phy_write(dev, 0x00e, dev->tx_idx[c]);
		w0 = bcm4360_phy_read(dev, 0x011);
		w1 = bcm4360_phy_read(dev, 0x011);
		w2 = bcm4360_phy_read(dev, 0x011);
		bcm4360_phy_table_write16(dev, TBL_AFE, 0x100 + c, (w1 & 0xff) << 8 | w0 >> 8);
		bcm4360_phy_table_write16(dev, TBL_AFE, 0x103 + c, (w2 & 0xff) << 8 | w1 >> 8);
		bcm4360_phy_table_write16(dev, TBL_AFE, 0x106 + c, w2 >> 8);
		bcm4360_phy_table_write16(dev, TBL_TXIQLO, 0x63 + 4 * c, w0 & 0xff);
		bcm4360_phy_table_write16(dev, TBL_TXIQLO, 0x73 + 4 * c, w0 & 0xff);
	}
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g8);
}

/* --- chanset.md steps 5.13-5.15 --- */

/* chanset.md step 5.14, phyrev < 2 */
static u8 tssi_visible(struct bcm4360_dev *dev)
{
	u16 bt = dev->srom.boardtype;

	if (dev->srom.femctrl == 3 && (dev->srom.boardflags3 & 7) == 2)
		return 0x26;
	if (bt == 0x137 || bt == 0x117)
		return 0x14;
	if ((bt == 0x134 || bt == 0x112) && (dev->chanspec & 0xff) > 148)
		return 0x16;
	return 0x18;
}

static void tx_power_ctrl(struct bcm4360_dev *dev)
{
	s8 saved[BCM4360_RF_CORES];
	int c;

	for (c = 0; c < BCM4360_RF_CORES; c++)
		saved[c] = -128;
	if ((bcm4360_phy_read(dev, 0x070) & 0xe000) == 0xe000)
		for (c = 0; c < BCM4360_RF_CORES; c++)
			saved[c] = (bcm4360_phy_read(dev, phy_core(0x640, c)) >> 8) & 0x7f;
	for (c = 0; c < BCM4360_RF_CORES; c++)
		dev->tpc_saved[c] = saved[c] == -128 ? -1 : saved[c];
	bcm4360_phy_mod(dev, 0x070, 0xe000, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x641, 0x7f00 + tssi_visible(dev));
	if (dev->tx_fixed)
		return;		/* tx.md "Transmit power": control stays off */
	/* wl runs with hardware TX power control on */
	bcm4360_phy_mod(dev, 0x070, 0xe000, 0xe000);
	for (c = 0; c < BCM4360_RF_CORES; c++)
		if (saved[c] != -128)
			bcm4360_phy_mod(dev, phy_core(0x644, c), 0x007f, saved[c]);
}

int bcm4360_freq_range(struct bcm4360_dev *dev)
{
	return freq_range(dev);
}

void bcm4360_crs_hold(struct bcm4360_dev *dev)
{
	crs_hold(dev);
}

void bcm4360_crs_release(struct bcm4360_dev *dev)
{
	crs_release(dev);
}

void bcm4360_reset_cca(struct bcm4360_dev *dev)
{
	reset_cca(dev);
}

/* tx.md "Transmit power": fixed gain index, hardware power control off */
void bcm4360_tx_power_fixed(struct bcm4360_dev *dev, u8 idx)
{
	dev->tx_fixed = true;
	dev->tpc = false;
	memset(dev->tx_idx, idx, sizeof(dev->tx_idx));
	bcm4360_phy_mod(dev, 0x070, 0xe000, 0);
	tx_gain_by_index(dev);
}

static int chan_fw_get(struct bcm4360_dev *dev, struct chan_fw *f)
{
	struct device *d = &dev->pdev->dev;
	int err;

	err = request_firmware(&f->rx, BCM4360_FW_RXFARROW, d);
	if (!err)
		err = request_firmware(&f->tx, BCM4360_FW_TXFARROW, d);
	if (!err)
		err = request_firmware(&f->bias, BCM4360_FW_PDGBIAS, d);
	if (!err && (f->rx->size != 3 * FARROW_N * FARROW_ENT ||
		     f->tx->size != 3 * FARROW_N * FARROW_ENT ||
		     f->bias->size != PDG_BIAS_SIZE))
		err = -EINVAL;
	if (err)
		dev_err(d, "farrow/pdgain files missing or malformed; see tools/bcm4360-fwcutter.py\n");
	return err;
}

static void chan_fw_put(struct chan_fw *f)
{
	release_firmware(f->rx);
	release_firmware(f->tx);
	release_firmware(f->bias);
}

static const u8 *find_record(const struct firmware *fw, u8 ch)
{
	size_t i;

	for (i = 0; i < TUNE_RECORDS; i++) {
		const u8 *rec = fw->data + i * TUNE_WORDS * 2;

		if (get_unaligned_le16(rec) == ch)
			return rec;
	}
	return NULL;
}

int bcm4360_chanset(struct bcm4360_dev *dev, u16 cs, bool init)
{
	const struct firmware *fw, *cfw = NULL, *tfw = NULL;
	struct chan_fw chfw = {};
	const struct acpt_rec *crec[CS_RECS], *trec[TXGAIN_RECS];
	const u8 *rec;
	u32 ncrec;
	u8 phyrev = d11_read16(dev, D11_PHY_VERSION) & 0xff;
	u8 rrev = bcm4360_radio_read(dev, 0x000);
	u8 ch = cs & 0xff;
	bool band_chg, bw_chg;
	u16 g;
	int err;

	/* board variants this driver implements (srom.md) */
	if (!dev->srom.valid || dev->srom.femctrl != 2 ||
	    (dev->srom.boardflags3 & 7) != 1 ||
	    (dev->srom.boardflags3 & 0x70) || dev->srom.epagain2g == 2) {
		dev_err(&dev->pdev->dev, "board variant not supported yet (femctrl %u, boardflags3 %08x, epagain2g %u)\n",
			dev->srom.femctrl, dev->srom.boardflags3, dev->srom.epagain2g);
		return -EOPNOTSUPP;
	}

	/* 1. tuning record */
	err = request_firmware(&fw, BCM4360_FW_TUNING, &dev->pdev->dev);
	if (err)
		return err;
	if (fw->size != TUNE_RECORDS * TUNE_WORDS * 2) {
		dev_err(&dev->pdev->dev, "%s: size %zu, expected %u\n",
			BCM4360_FW_TUNING, fw->size, TUNE_RECORDS * TUNE_WORDS * 2);
		err = -EINVAL;
		goto out;
	}
	rec = find_record(fw, ch);
	if (!rec) {
		dev_err(&dev->pdev->dev, "no tuning record for channel %u\n", ch);
		err = -EINVAL;
		goto out;
	}

	err = request_firmware(&cfw, BCM4360_FW_CHANSET, &dev->pdev->dev);
	if (!err && (bcm4360_acpt_index(cfw, crec, CS_RECS, &ncrec) ||
		     ncrec != CS_RECS))
		err = -EINVAL;
	if (err) {
		dev_err(&dev->pdev->dev, "%s missing or malformed; see tools/bcm4360-fwcutter.py\n",
			BCM4360_FW_CHANSET);
		goto out;
	}
	err = chan_fw_get(dev, &chfw);
	if (err)
		goto out;
	chfw.recip = crec[23];

	/* 2. bookkeeping */
	band_chg = init || cs_is_5g(cs) != cs_is_5g(dev->chanspec);
	if (band_chg) {
		err = request_firmware(&tfw, BCM4360_FW_TXGAIN, &dev->pdev->dev);
		if (!err && (bcm4360_acpt_index(tfw, trec, TXGAIN_RECS, &ncrec) ||
			     ncrec != TXGAIN_RECS))
			err = -EINVAL;
		if (err) {
			dev_err(&dev->pdev->dev, "%s missing or malformed; see tools/bcm4360-fwcutter.py\n",
				BCM4360_FW_TXGAIN);
			goto out;
		}
	}
	g = bcm4360_phy_read(dev, 0x19e);
	phy_set(dev, 0x19e, 0x0002);
	phy_set(dev, 0x19e, 0x0001);
	bw_chg = init || (cs & CS_BW_MASK) != (dev->chanspec & CS_BW_MASK);
	if (bw_chg) {
		/* MAC bandwidth: wrapper I/O control bits 6-7 = 1/2/3 */
		if (!init)
			d11_ioctl_mod(dev, 0x00c0,
				      (cs & CS_BW_MASK) == CS_BW_20 ? 0x0040 :
				      (cs & CS_BW_MASK) == CS_BW_40 ? 0x0080 : 0x00c0);
		udelay(2);
	}

	/* 3. prepare */
	bcm4360_phy_mod(dev, 0x003, 0x0100, cs_is_5g(cs) ? 0x0100 : 0);
	dev->crs_hold = 0;
	crs_hold(dev);
	dev->chanspec = cs;
	if (band_chg || bw_chg) {
		phy_set(dev, 0x728, 0x0100);
		udelay(1);
		phy_clr(dev, 0x728, 0x0100);
	}

	/* 4. radio */
	tune_radio(dev, rec, ch, rrev);

	/* 5. restore, PHY channel setup */
	bcm4360_phy_mod(dev, 0x19e, 0x0002, g);
	bcm4360_phy_mod(dev, 0x19e, 0x0001, g);
	if (init) {
		init_only_settings(dev, phyrev);
		analog_filters(dev, crec, phyrev);
	}
	if (band_chg)
		band_settings(dev, trec, phyrev);
	if (bw_chg)
		bw_settings(dev, crec, phyrev);
	if (band_chg || bw_chg)
		elna_shm(dev);
	chan_phy_setup(dev, &chfw, rec, phyrev);
	rx_gain_stages(dev, init || band_chg || bw_chg);
	clip_detectors(dev);
	desense_defaults(dev);
	if (init || bw_chg) {
		reset_cca(dev);
		udelay(1);
		radio_cal_poll(dev, rrev);
	}
	if (init)
		memset(dev->tx_idx, 64, sizeof(dev->tx_idx));
	tx_gain_by_index(dev);
	tx_power_ctrl(dev);
	/* step 5.16: all three cores in use, nothing to do */
	reset_cca(dev);

	/* 6. release */
	crs_release(dev);

	/* txpower.md: power control setup after the channel set */
	if (dev->tpc) {
		bcm4360_txpwr_setup(dev);
		bcm4360_txpwr_enable(dev);
	}
	physet_apply(dev);

	dev_info(&dev->pdev->dev,
		 "chanset %04x (ch %u, radio rev %u): radio[0x8e0/0x723/0x645] %04x/%04x/%04x phy[0x140/0x339/0x550/0x558] %04x/%04x/%04x/%04x\n",
		 cs, ch, rrev, bcm4360_radio_read(dev, 0x8e0),
		 bcm4360_radio_read(dev, 0x723), bcm4360_radio_read(dev, 0x645),
		 bcm4360_phy_read(dev, 0x140), bcm4360_phy_read(dev, 0x339),
		 bcm4360_phy_read(dev, 0x550), bcm4360_phy_read(dev, 0x558));
	if (init)
		dev_info(&dev->pdev->dev,
			 "afe (trace): tbl7[0x142/0x362] %04x/%04x (48db/0149) [0x06b] %04x (0bef) [0x441/0x440] %04x/%04x (2252/0148)\n",
			 bcm4360_phy_table_read16(dev, TBL_AFE, 0x142),
			 bcm4360_phy_table_read16(dev, TBL_AFE, 0x362),
			 bcm4360_phy_table_read16(dev, TBL_AFE, 0x06b),
			 bcm4360_phy_table_read16(dev, TBL_AFE, 0x441),
			 bcm4360_phy_table_read16(dev, TBL_AFE, 0x440));
	dev_info(&dev->pdev->dev,
		 "bw (trace): phy[0x181/0x194/0x6ef] %04x/%04x/%04x (0146/00cc/0e0f) tbl7[0x14a] %04x (48db)\n",
		 bcm4360_phy_read(dev, 0x181), bcm4360_phy_read(dev, 0x194),
		 bcm4360_phy_read(dev, 0x6ef),
		 bcm4360_phy_table_read16(dev, TBL_AFE, 0x14a));
	dev_info(&dev->pdev->dev,
		 "band (trace): phy[0x2e4/0x2d1/0x2d2] %04x/%04x/%04x (0f20/2444/2444) radio[0x01a/0x54b/0x54c] %04x/%04x/%04x (0014/0101/0100)\n",
		 bcm4360_phy_read(dev, 0x2e4), bcm4360_phy_read(dev, 0x2d1),
		 bcm4360_phy_read(dev, 0x2d2), bcm4360_radio_read(dev, 0x01a),
		 bcm4360_radio_read(dev, 0x54b), bcm4360_radio_read(dev, 0x54c));
	dev_info(&dev->pdev->dev,
		 "rxgain (trace): phy[0x6f9/0x8f9/0xaf9/0x16c] %04x/%04x/%04x/%04x (1802/1602/1802/0000) tbl44[0x08] %04x (00ff) tbl64[0x00] %04x (000c) tbl0b[0x13] %04x (0003)\n",
		 bcm4360_phy_read(dev, 0x6f9), bcm4360_phy_read(dev, 0x8f9),
		 bcm4360_phy_read(dev, 0xaf9), bcm4360_phy_read(dev, 0x16c),
		 bcm4360_phy_table_read16(dev, 0x44, 0x08),
		 bcm4360_phy_table_read16(dev, 0x64, 0x00),
		 bcm4360_phy_table_read16(dev, 0x0b, 0x13));
	dev_info(&dev->pdev->dev,
		 "clip (trace): phy[0x6dc/0x8dd/0x6df/0x6e1/0x6e5/0x6ee] %04x/%04x/%04x/%04x/%04x/%04x (014a/0634/0014/0048/0018/0009) tbl7[0xfa] %04x (cca5) radio[0x245/0x22c] %04x/%04x (73bf/60a1) phy[0x304/0x324/0x299] %04x/%04x/%04x (4e51/3636/4477)\n",
		 bcm4360_phy_read(dev, 0x6dc), bcm4360_phy_read(dev, 0x8dd),
		 bcm4360_phy_read(dev, 0x6df), bcm4360_phy_read(dev, 0x6e1),
		 bcm4360_phy_read(dev, 0x6e5), bcm4360_phy_read(dev, 0x6ee),
		 bcm4360_phy_table_read16(dev, TBL_AFE, 0xfa),
		 bcm4360_radio_read(dev, RADIO_CORE(0x045, 1)),
		 bcm4360_radio_read(dev, RADIO_CORE(0x02c, 1)),
		 bcm4360_phy_read(dev, 0x304), bcm4360_phy_read(dev, 0x324),
		 bcm4360_phy_read(dev, 0x299));
	dev_info(&dev->pdev->dev,
		 "txidx (trace): tbl7[0x100/0x103/0x106] %04x/%04x/%04x (ff00/07cf/00a7) tbl0c[0x73] %04x (003f) phy[0x070/0x1641] %04x/%04x (e100/7f18) radio[0x122/0x144] %04x/%04x (58x0, hw state/0003)\n",
		 bcm4360_phy_table_read16(dev, TBL_AFE, 0x100),
		 bcm4360_phy_table_read16(dev, TBL_AFE, 0x103),
		 bcm4360_phy_table_read16(dev, TBL_AFE, 0x106),
		 bcm4360_phy_table_read16(dev, TBL_TXIQLO, 0x73),
		 bcm4360_phy_read(dev, 0x070), bcm4360_phy_read(dev, 0x641),
		 bcm4360_radio_read(dev, 0x122), bcm4360_radio_read(dev, 0x144));
	dev_info(&dev->pdev->dev,
		 "chan (trace): phy[0x19a/0x1603/0x371/0x324/0x0ec] %04x/%04x/%04x/%04x/%04x (cccd/91c3/03c9/3636/0b54) tbl7[0x3cd] %04x (02d3)\n",
		 bcm4360_phy_read(dev, 0x19a), bcm4360_phy_read(dev, 0x603),
		 bcm4360_phy_read(dev, 0x371), bcm4360_phy_read(dev, 0x324),
		 bcm4360_phy_read(dev, 0x0ec),
		 bcm4360_phy_table_read16(dev, TBL_AFE, 0x3cd));
out:
	chan_fw_put(&chfw);
	release_firmware(tfw);
	release_firmware(cfw);
	release_firmware(fw);
	return err;
}

/*
 * chanset.md "Channel change at runtime": MAC side, then the PHY channel set
 * without the init flag. The HT clock stays forced from bring-up.
 */
int bcm4360_set_channel(struct bcm4360_dev *dev, u16 cs)
{
	/* chanset.md "Band init sequence" */
	if (cs_is_5g(cs) != cs_is_5g(dev->chanspec)) {
		int err;

		d11_ioctl_mod(dev, BIT(13), cs_is_5g(cs) ? 0 : BIT(13));
		err = bcm4360_mac_band_init(dev, cs_is_5g(cs), true);
		if (err)
			return err;
	}
	bcm4360_shm_write16(dev, SHM_SHARED, 0x0a0, cs);
	bcm4360_set_txcores(dev);
	return bcm4360_chanset(dev, cs, false);
}
