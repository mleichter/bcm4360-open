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
static void hwaci_setup(struct bcm4360_dev *dev, u8 phyrev)
{
	u16 b = phyrev < 2 ? 0x550 : 0x5a0;
	const u16 s0 = 15, s1 = 15, n = 1, t1 = 1000, t2 = 500;
	u32 p = 300 * 10000 / 8;
	int c;

	for (c = 0; c < BCM4360_RF_CORES; c++) {
		bcm4360_phy_mod(dev, phy_core(0x728, c), 0x3800, 0);
		phy_set(dev, phy_core(0x721, c), 0x4000);
	}
	/* board flag for ACI mitigation: set on this board (todo: read it) */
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
	hwaci_setup(dev, phyrev);
	bcm4360_phy_write(dev, 0x358, 0xc07f);
}

/* --- chanset.md "Analog filters and channel tables" --- */

#define CS_RECS		23	/* records C0-C22 of acphy-chanset-rev0.bin */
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

/* front-end control, femctrl 2 / sub 1 (MacBookPro11,1) */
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
	/* boardflags2 bit 0 (set on this board) */
	cc_mod(dev, CC_CHIPCTL, phyrev ? BIT(24) : BIT(2), phyrev ? BIT(24) : BIT(2));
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

	/* ACI detector (step 1 only, flags clear) and w2nb (flag clear) */
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		bcm4360_phy_mod(dev, phy_core(0x728, c), 0x3800, 0);
		phy_set(dev, phy_core(0x721, c), 0x4000);
	}
	for (c = 0; c < BCM4360_RF_CORES; c++) {
		phy_clr(dev, phy_core(0x729, c), 0x1000);
		phy_set(dev, phy_core(0x721, c), 0x1000);
	}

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
	const struct acpt_rec *crec[CS_RECS], *trec[TXGAIN_RECS];
	const u8 *rec;
	u32 ncrec;
	u8 phyrev = d11_read16(dev, D11_PHY_VERSION) & 0xff;
	u8 rrev = bcm4360_radio_read(dev, 0x000);
	u8 ch = cs & 0xff;
	bool band_chg, bw_chg;
	u16 g;
	int err;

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

	if (init || (cs & CS_BW_MASK) != (dev->chanspec & CS_BW_MASK)) {
		err = request_firmware(&cfw, BCM4360_FW_CHANSET, &dev->pdev->dev);
		if (!err && (bcm4360_acpt_index(cfw, crec, CS_RECS, &ncrec) ||
			     ncrec != CS_RECS))
			err = -EINVAL;
		if (err) {
			dev_err(&dev->pdev->dev, "%s missing or malformed; see tools/bcm4360-fwcutter.py\n",
				BCM4360_FW_CHANSET);
			goto out;
		}
	}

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
		/* todo: MAC bandwidth programming when !init */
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
	/* todo: chanset.md steps 5.5-5.6 */

	/* 6. release */
	crs_release(dev);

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
out:
	release_firmware(tfw);
	release_firmware(cfw);
	release_firmware(fw);
	return err;
}
