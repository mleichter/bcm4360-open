// SPDX-License-Identifier: GPL-2.0
/*
 * TX IQ/LO and RX IQ calibration, AC-PHY phyrev 1, radio 2069 rev 4.
 * Implements docs/spec/cal.md; section names below refer to it.
 */
#include <linux/delay.h>
#include <linux/math.h>
#include <linux/math64.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/moduleparam.h>

#include "bcm4360.h"

#define NC		BCM4360_RF_CORES
#define TBL_AFE		0x07
#define TBL_IQLO	0x0c
#define TBL_TONE	0x0e
#define TBL_TXGAIN	0x20

#define PHY_TBL_ID	0x00d
#define PHY_TBL_OFF	0x00e
#define PHY_TBL_LO	0x00f
#define PHY_TBL_HI	0x010
#define PHY_TBL_WIDE	0x011

/* coefficient slots, cal.md "Coefficient slots" */
/* k = 0: two-word IQ slot (A0/E0); k = 1..3: one-word LO slots */
#define SLOT_A(k, c)	(((k) ? 0x42 + (k) : 0x40) + 8 * (c))
#define SLOT_E(k, c)	(((k) ? 0x82 + (k) : 0x80) + 7 * (c))
#define SLOT_O0(c)	(0x60 + 4 * (c))
#define SLOT_O1(c)	(0x62 + 4 * (c))
#define SLOT_P0(c)	(0x70 + 4 * (c))
#define SLOT_P1(c)	(0x72 + 4 * (c))

static u16 pc(u16 reg, int c)
{
	return reg + 0x200 * c;
}

static u16 rc(u16 reg, int c)
{
	return RADIO_CORE(reg, c);
}

static void pmod(struct bcm4360_dev *dev, u16 reg, u16 mask, u16 val)
{
	bcm4360_phy_mod(dev, reg, mask, val & mask);
}

static void pset(struct bcm4360_dev *dev, u16 reg, u16 bits)
{
	bcm4360_phy_mod(dev, reg, bits, bits);
}

static void pclr(struct bcm4360_dev *dev, u16 reg, u16 bits)
{
	bcm4360_phy_mod(dev, reg, bits, 0);
}

static bool is_5g(struct bcm4360_dev *dev)
{
	return (dev->chanspec & 0xc000) == 0xc000;
}

/* bw: 0 = 20, 1 = 40, 2 = 80 MHz (chanspec bits 11-13 = 2, 3, 4) */
static int cal_bw(struct bcm4360_dev *dev)
{
	switch (dev->chanspec & 0x3800) {
	case 0x1800:
		return 1;
	case 0x2000:
		return 2;
	default:
		return 0;
	}
}

/* --- table access, each with PHY[0x19e] bit 1 held --- */

static u16 gate_on(struct bcm4360_dev *dev)
{
	u16 g = bcm4360_phy_read(dev, 0x19e);

	pset(dev, 0x19e, 0x0002);
	return g;
}

static void gate_off(struct bcm4360_dev *dev, u16 g)
{
	pmod(dev, 0x19e, 0x0002, g);
}

static u16 tr16(struct bcm4360_dev *dev, u16 id, u16 off)
{
	u16 g = gate_on(dev), v;

	v = bcm4360_phy_table_read16(dev, id, off);
	gate_off(dev, g);
	return v;
}

static void tw16(struct bcm4360_dev *dev, u16 id, u16 off, u16 v)
{
	u16 g = gate_on(dev);

	bcm4360_phy_table_write16(dev, id, off, v);
	gate_off(dev, g);
}

/* TX gain table entry (48 bit) -> gain record, cal.md "Calibration TX gain" */
static void gain_record(struct bcm4360_dev *dev, u8 idx, u16 r[5])
{
	u16 g = gate_on(dev), w0, w1, w2;

	bcm4360_phy_write(dev, PHY_TBL_ID, TBL_TXGAIN);
	bcm4360_phy_write(dev, PHY_TBL_OFF, idx);
	w0 = bcm4360_phy_read(dev, PHY_TBL_WIDE);
	w1 = bcm4360_phy_read(dev, PHY_TBL_WIDE);
	w2 = bcm4360_phy_read(dev, PHY_TBL_WIDE);
	gate_off(dev, g);
	r[0] = w0 >> 8 | (w1 & 0xff) << 8;
	r[1] = w1 >> 8 | (w2 & 0xff) << 8;
	r[2] = w2 >> 8;
	r[3] = 0;
	r[4] = w0 & 0xff;
}

/* table 7 TX gain words and the baseband multiplier of one core */
static void gain_write(struct bcm4360_dev *dev, int c, const u16 r[5])
{
	tw16(dev, TBL_AFE, 0x100 + c, r[0]);
	tw16(dev, TBL_AFE, 0x103 + c, r[1]);
	tw16(dev, TBL_AFE, 0x106 + c, r[2]);
	tw16(dev, TBL_IQLO, 0x63 + 4 * c, r[4]);
	tw16(dev, TBL_IQLO, 0x73 + 4 * c, r[4]);
}

static void gain_save(struct bcm4360_dev *dev, int c, u16 r[5])
{
	r[0] = tr16(dev, TBL_AFE, 0x100 + c);
	r[1] = tr16(dev, TBL_AFE, 0x103 + c);
	r[2] = tr16(dev, TBL_AFE, 0x106 + c);
	r[3] = 0;
	r[4] = tr16(dev, TBL_IQLO, 0x63 + 4 * c);
}

/* --- cal.md "Force RF sequence" --- */

static void force_rfseq(struct bcm4360_dev *dev, int k)
{
	static const u16 bit[6] = { 0x01, 0x02, 0x20, 0x04, 0x08, 0x10 };
	u16 r400 = bcm4360_phy_read(dev, 0x400);
	u16 r19e = bcm4360_phy_read(dev, 0x19e);
	int i;

	pset(dev, 0x19e, 0x0003);
	pset(dev, 0x400, 0x0003);
	pset(dev, 0x402, bit[k]);
	for (i = 0; i < 20000 && (bcm4360_phy_read(dev, 0x403) & bit[k]); i++)
		udelay(10);
	bcm4360_phy_write(dev, 0x400, r400);
	bcm4360_phy_write(dev, 0x19e, r19e);
}

/* TX IQ/LO step 1.9: override pulse (phy-init.md step 7) */
static void ovr_pulse(struct bcm4360_dev *dev)
{
	u16 s[NC][3];
	int c;

	for (c = 0; c < NC; c++) {
		s[c][0] = bcm4360_phy_read(dev, pc(0x739, c));
		bcm4360_phy_write(dev, pc(0x739, c), s[c][0] | 0x0080);
		s[c][1] = bcm4360_phy_read(dev, pc(0x73a, c));
		bcm4360_phy_write(dev, pc(0x73a, c), s[c][1] | 0x0080);
		s[c][2] = bcm4360_phy_read(dev, pc(0x725, c));
		bcm4360_phy_write(dev, pc(0x725, c), s[c][2] | 0x0204);
	}
	udelay(1);
	for (c = NC - 1; c >= 0; c--) {
		bcm4360_phy_write(dev, pc(0x725, c), s[c][2]);
		bcm4360_phy_write(dev, pc(0x73a, c), s[c][1]);
		bcm4360_phy_write(dev, pc(0x739, c), s[c][0]);
	}
	udelay(1);
}

/* --- cal.md "Tone generation" --- */

/* atan(2^-i) in degrees, 16.16 */
static const s32 cordic_atan[18] = {
	2949120, 1740967, 919879, 466945, 234379, 117304, 58666, 29335, 14668,
	7334, 3667, 1833, 917, 458, 229, 115, 57, 29,
};

#define CORDIC_K	39797	/* 0.60725 * 2^16 */
#define DEG(x)		((s32)(x) * 65536)

/* angle in degrees (16.16) -> cos, sin (16.16) */
static void cordic(s32 theta, s32 *cs, s32 *sn)
{
	s32 x = CORDIC_K, y = 0, z = 0, t, sign = 1;
	int i;

	theta %= DEG(360);
	if (theta > DEG(180))
		theta -= DEG(360);
	else if (theta < -DEG(180))
		theta += DEG(360);
	if (theta > DEG(90)) {
		theta -= DEG(180);
		sign = -1;
	} else if (theta < -DEG(90)) {
		theta += DEG(180);
		sign = -1;
	}
	for (i = 0; i < 18; i++) {
		if (z < theta) {
			t = x - (y >> i);
			y += x >> i;
			z += cordic_atan[i];
		} else {
			t = x + (y >> i);
			y -= x >> i;
			z -= cordic_atan[i];
		}
		x = t;
	}
	*cs = sign * x;
	*sn = sign * y;
}

/* vector (x >= 0, y) -> angle in degrees (16.16) */
static s32 inv_cordic(s32 x, s32 y)
{
	s32 z = 0, t;
	int i;

	for (i = 0; i < 18; i++) {
		if (y > 0) {
			t = x + (y >> i);
			y -= x >> i;
			z += cordic_atan[i];
		} else {
			t = x - (y >> i);
			y += x >> i;
			z -= cordic_atan[i];
		}
		x = t;
	}
	return z;
}

static s32 scale_amp(int a, s32 v)
{
	s32 p = a * v;

	return p < 0 ? -(((-p >> 15) + 1) >> 1) : ((p >> 15) + 1) >> 1;
}

/* load the sample table and save the playback gain words */
static void tone_load(struct bcm4360_dev *dev, int f_khz, int amp)
{
	static const int wmhz[3] = { 20, 40, 80 };
	int w = wmhz[cal_bw(dev)], n = 2 * w, j, c;
	s32 delta = (f_khz * 36 / w) * 65536 / 100, cs, sn;
	u16 g;

	g = gate_on(dev);
	bcm4360_phy_write(dev, PHY_TBL_ID, TBL_TONE);
	bcm4360_phy_write(dev, PHY_TBL_OFF, 0);
	for (j = 0; j < n; j++) {
		u32 v;

		cordic(j * delta, &cs, &sn);
		v = (scale_amp(amp, cs) & 0x3ff) << 10 | (scale_amp(amp, sn) & 0x3ff);
		bcm4360_phy_write(dev, PHY_TBL_HI, v >> 16);
		bcm4360_phy_write(dev, PHY_TBL_LO, v & 0xffff);
	}
	gate_off(dev, g);
	if (!dev->cal.play_saved) {
		for (c = 0; c < NC; c++)
			dev->cal.play_gain[c] = tr16(dev, TBL_IQLO, 0x63 + 4 * c);
		dev->cal.play_saved = true;
	}
}

/* start: via PHY[0x382] bit 15 (TX IQ/LO) or PHY[0x460] bit 0 (RX IQ) */
static void tone_play(struct bcm4360_dev *dev, int f_khz, int amp, bool via382)
{
	int n = 2 * (20 << cal_bw(dev)), i;
	u16 r400;

	tone_load(dev, f_khz, amp);
	if (!via382)
		bcm4360_crs_hold(dev);
	pclr(dev, 0x471, 0x0001);
	bcm4360_phy_write(dev, 0x463, n - 1);
	bcm4360_phy_write(dev, 0x461, 0xffff);
	bcm4360_phy_write(dev, 0x462, 0x003c);
	r400 = bcm4360_phy_read(dev, 0x400);
	pset(dev, 0x400, 0x0001);
	pclr(dev, 0x460, 0x0004);
	pclr(dev, 0x460, 0x0001);
	pclr(dev, 0x382, 0xc000);
	if (via382)
		pset(dev, 0x382, 0x8000);
	else
		pset(dev, 0x460, 0x0001);
	for (i = 0; i < 100 && (bcm4360_phy_read(dev, 0x403) & 1); i++)
		udelay(10);
	bcm4360_phy_write(dev, 0x400, r400);
	if (!via382)
		bcm4360_crs_release(dev);
}

/* phy-init.md step 9 with the gain words saved by tone_load */
static void tone_stop(struct bcm4360_dev *dev)
{
	u16 r = bcm4360_phy_read(dev, 0x464);
	int c;

	if (r & 1)
		pset(dev, 0x460, 0x0002);
	else if (r & 2)
		pclr(dev, 0x382, 0x8000);
	pclr(dev, 0x460, 0x0004);
	if (dev->cal.play_saved) {
		for (c = 0; c < NC; c++) {
			tw16(dev, TBL_IQLO, 0x63 + 4 * c, dev->cal.play_gain[c]);
			tw16(dev, TBL_IQLO, 0x73 + 4 * c, dev->cal.play_gain[c]);
		}
		dev->cal.play_saved = false;
	}
	bcm4360_reset_cca(dev);
}

/* --- cal.md "Gain ladders" --- */

static const u8 ladder_amp[11] = { 3, 4, 6, 9, 13, 18, 25, 35, 50, 71, 100 };

static void ladder_load(struct bcm4360_dev *dev, u16 pct)
{
	u8 a1[18], x1[18], a2[18], x2[18];
	int i;

	for (i = 0; i < 18; i++) {
		if (i <= 6) {
			a1[i] = ladder_amp[i];
			x1[i] = 0;
		} else if (i <= 13) {
			a1[i] = ladder_amp[6];
			x1[i] = i - 6;
		} else {
			a1[i] = ladder_amp[i - 7];
			x1[i] = 7;
		}
		if (i <= 10) {
			a2[i] = ladder_amp[i];
			x2[i] = 0;
		} else {
			a2[i] = ladder_amp[10];
			x2[i] = i - 10;
		}
	}
	for (i = 0; i < 18; i++) {
		tw16(dev, TBL_IQLO, i, (u16)((a1[i] * pct / 100) << 8 | x1[i]));
		tw16(dev, TBL_IQLO, 0x20 + i, (u16)((a2[i] * pct / 100) << 8 | x2[i]));
	}
}

/* --- cal.md "Calibration TX gain" --- */

static void cal_gain(struct bcm4360_dev *dev)
{
	static const u8 g_def[NC] = { 20, 30, 30 }, g_r4[NC] = { 20, 30, 20 };
	bool r4 = bcm4360_freq_range(dev) == 4;
	int c;

	for (c = 0; c < NC; c++) {
		gain_record(dev, r4 ? g_r4[c] : g_def[c], dev->cal.gain[c]);
		dev->cal.ladder[c] = false;
	}
}

/* --- TX IQ/LO calibration --- */

static const u16 rf_regs[15] = {
	0x725, 0x739, 0x73a, 0x721, 0x729, 0x720, 0x728, 0x724, 0x736, 0x723,
	0x735, 0x737, 0x738, 0x727, 0x73c,
};

/* restore order, cal.md TX IQ/LO step 7.3 */
static const u16 rf_restore[16] = {
	0x73e, 0x721, 0x729, 0x720, 0x728, 0x724, 0x736, 0x723, 0x735, 0x737,
	0x738, 0x727, 0x73c, 0x725, 0x739, 0x73a,
};

static const u16 radio_regs[7] = { 0x01a, 0x01b, 0x01c, 0x01e, 0x01f, 0x024, 0x170 };

static u16 cal_u(struct bcm4360_dev *dev)
{
	static const u16 u[3] = { 0xd5eb, 0x45ea, 0x07f8 };

	return u[cal_bw(dev)];
}

/* the ten steps driven by u (TX IQ/LO table, also used by RX IQ) */
static void rf_u_steps(struct bcm4360_dev *dev, int c, u16 u)
{
	pmod(dev, pc(0x73a, c), 0x0007, u & 7);
	pset(dev, pc(0x725, c), 0x0020);
	pmod(dev, pc(0x739, c), 0x007e, (u >> 2) & 0x7e);
	pset(dev, pc(0x725, c), 0x0002);
	pmod(dev, pc(0x73a, c), 0x0008, (u >> 9 & 1) << 3);
	pset(dev, pc(0x725, c), 0x0040);
	pmod(dev, pc(0x73a, c), 0x0010, (u >> 10 & 1) << 4);
	pset(dev, pc(0x725, c), 0x0080);
	pmod(dev, pc(0x73a, c), 0x0060, (u >> 11 & 3) << 5);
	pset(dev, pc(0x725, c), 0x0100);
}

struct txcal_save {
	u16 r140, r19e, r40f;
	u16 radio[NC][7];
	u16 rf[NC][16];		/* indexed like rf_restore */
	u16 gain[NC][5];
};

static int rf_idx(u16 reg)
{
	int i;

	for (i = 0; i < 16; i++)
		if (rf_restore[i] == reg)
			return i;
	return 0;
}

static void txcal_setup(struct bcm4360_dev *dev, struct txcal_save *s, bool iq_only)
{
	bool g5 = is_5g(dev);
	int bw = cal_bw(dev), c, i;
	u16 u = cal_u(dev), b1;

	/* 1.1-1.2 */
	bcm4360_crs_hold(dev);
	s->r140 = bcm4360_phy_read(dev, 0x140);
	pmod(dev, 0x140, 0x0007, 0x0004);

	/* 1.3 radio */
	for (c = 0; c < NC; c++) {
		for (i = 0; i < 7; i++)
			s->radio[c][i] = bcm4360_radio_read(dev, rc(radio_regs[i], c));
		if (g5) {
			bcm4360_radio_mod(dev, rc(0x01a, c), 0x00f0, 0x00b0);
			bcm4360_radio_mod(dev, rc(0x01f, c), 0x0004, 0x0004);
			bcm4360_radio_mod(dev, rc(0x170, c), 0x0100, 0x0100);
			bcm4360_radio_mod(dev, rc(0x170, c), 0x4000, 0);
			bcm4360_radio_mod(dev, rc(0x01e, c), 0x0004, 0);
		} else {
			bcm4360_radio_mod(dev, rc(0x01a, c), 0x00f0, 0x0080);
			bcm4360_radio_mod(dev, rc(0x01f, c), 0x0004, 0);
			bcm4360_radio_mod(dev, rc(0x170, c), 0x0100, 0);
			bcm4360_radio_mod(dev, rc(0x170, c), 0x4000, 0x4000);
			bcm4360_radio_mod(dev, rc(0x01e, c), 0x0004, 0x0004);
		}
		bcm4360_radio_mod(dev, rc(0x01a, c), 0x0300, 0);
	}

	/* 1.4-1.5 */
	s->r19e = bcm4360_phy_read(dev, 0x19e);
	s->r40f = bcm4360_phy_read(dev, 0x40f);
	b1 = s->r19e & 0x0002;
	pset(dev, 0x19e, 0x0002);
	pclr(dev, 0x40f, 0x0200);

	/* 1.7 RF control overrides */
	for (c = 0; c < NC; c++) {
		s->rf[c][rf_idx(0x73e)] = bcm4360_phy_read(dev, pc(0x73e, c));
		bcm4360_phy_write(dev, pc(0x73e, c), 0);
		pclr(dev, pc(0x73e, c), 0x00f0);
		pset(dev, pc(0x73e, c), 0x1000);
		pset(dev, pc(0x73e, c), 0x0400);
		for (i = 0; i < 15; i++)
			s->rf[c][rf_idx(rf_regs[i])] = bcm4360_phy_read(dev, pc(rf_regs[i], c));

		pset(dev, pc(0x720, c), 0x0002);
		pclr(dev, pc(0x728, c), 0x0002);
		pset(dev, pc(0x721, c), 0x0040);
		pclr(dev, pc(0x729, c), 0x0040);
		pset(dev, pc(0x721, c), 0x0080);
		pclr(dev, pc(0x729, c), 0x0080);
		pset(dev, pc(0x721, c), 0x0020);
		pclr(dev, pc(0x729, c), 0x0020);
		pset(dev, pc(0x721, c), 0x2000);
		pclr(dev, pc(0x729, c), 0xe000);
		pset(dev, pc(0x721, c), 0x0800);
		pclr(dev, pc(0x729, c), 0x0800);
		pset(dev, pc(0x721, c), 0x0400);
		pclr(dev, pc(0x729, c), 0x0400);
		pset(dev, pc(0x721, c), 0x4000);
		pclr(dev, pc(0x728, c), 0x3800);
		pset(dev, pc(0x721, c), 0x1000);
		pclr(dev, pc(0x729, c), 0x1000);
		pset(dev, pc(0x720, c), 0x0020);
		pset(dev, pc(0x728, c), 0x0020);
		pset(dev, pc(0x720, c), 0x0040);
		pset(dev, pc(0x728, c), 0x0040);
		pset(dev, pc(0x720, c), 0x0010);
		pset(dev, pc(0x728, c), 0x0010);
		pset(dev, pc(0x721, c), 0x0100);
		pset(dev, pc(0x729, c), 0x0100);
		pset(dev, pc(0x727, c), 0x0004);
		pset(dev, pc(0x73c, c), 0x0010);
		bcm4360_phy_write(dev, pc(0x724, c), 0x03ff);
		bcm4360_phy_write(dev, pc(0x736, c), iq_only ? 0x022a : 0x0152);
		rf_u_steps(dev, c, u);
		pset(dev, pc(0x723, c), 0x0008);
		pset(dev, pc(0x723, c), 0x0010);
		pset(dev, pc(0x723, c), 0x0800);
		pmod(dev, pc(0x735, c), 0x0700, (bw + 3) << 8);
		pmod(dev, pc(0x735, c), 0x3800, (bw + 3) << 11);
		pmod(dev, pc(0x738, c), 0x0007, bw + 3);
		pset(dev, pc(0x723, c), 0x0001);
		pclr(dev, pc(0x735, c), 0x0001);
		pset(dev, pc(0x723, c), 0x0020);
		pclr(dev, pc(0x735, c), 0x4000);
		pset(dev, pc(0x723, c), 0x0002);
		pmod(dev, pc(0x735, c), 0x001e, 4 << 1);
		pset(dev, pc(0x727, c), 0x0002);
		pmod(dev, pc(0x73c, c), 0x000e, 2 << 1);
		pset(dev, pc(0x727, c), 0x0001);
		pset(dev, pc(0x73c, c), 0x0001);
	}

	/* 1.8-1.10 */
	pset(dev, 0x19e, 0x01c0);
	ovr_pulse(dev);
	pmod(dev, 0x19e, 0x0002, b1);

	/* 1.11 calibration TX gain */
	for (c = 0; c < NC; c++) {
		gain_save(dev, c, s->gain[c]);
		gain_write(dev, c, dev->cal.gain[c]);
	}

	/* 1.12 */
	bcm4360_phy_write(dev, 0x382, 0x8a09);
}

/* cal.md "LO compensation table (phyrev 1)" */
static void loft_fill(struct bcm4360_dev *dev, const u16 l[NC])
{
	bool g5 = is_5g(dev);
	int ch = dev->chanspec & 0xff, c, g;

	for (c = 0; c < NC; c++) {
		for (g = 0; g < 128; g++) {
			s8 hi = 0, lo = 0;
			u16 v = l[c];

			if (g5 && c == 1 && ch >= 149) {
				hi = g <= 26 ? -10 : -20;
				lo = g <= 26 ? -5 : 0;
			} else if (g5 && c == 2 && ch < 100) {
				hi = g <= 32 ? -8 : -10;
				lo = g <= 32 ? -4 : -14;
			} else if (g5 && c == 2) {
				hi = g <= 28 ? -6 : -10;
				lo = g <= 28 ? -5 : -10;
			}
			v = (u16)((u8)((v >> 8) + hi) << 8 | (u8)((v & 0xff) + lo));
			tw16(dev, 0x42 + 0x20 * c, g, v);
		}
	}
}

static void txcal_restore(struct bcm4360_dev *dev, struct txcal_save *s, const u16 l[NC])
{
	int c, i;

	/* 7.1 */
	loft_fill(dev, l);
	/* 7.2 */
	for (c = 0; c < NC; c++)
		gain_write(dev, c, s->gain[c]);
	/* 7.3 */
	for (c = 0; c < NC; c++)
		for (i = 0; i < 16; i++)
			bcm4360_phy_write(dev, pc(rf_restore[i], c), s->rf[c][i]);
	bcm4360_phy_write(dev, 0x19e, s->r19e);
	bcm4360_phy_write(dev, 0x40f, s->r40f);
	bcm4360_reset_cca(dev);
	/* 7.4 */
	for (c = 0; c < NC; c++)
		for (i = 0; i < 7; i++)
			bcm4360_radio_write(dev, rc(radio_regs[i], c), s->radio[c][i]);
	/* 7.5 */
	bcm4360_phy_write(dev, 0x140, s->r140);
	bcm4360_crs_release(dev);
}

static void slot_w(struct bcm4360_dev *dev, u16 off, const u16 *v, int n)
{
	int i;

	for (i = 0; i < n; i++)
		tw16(dev, TBL_IQLO, off + i, v[i]);
}

static void slot_r(struct bcm4360_dev *dev, u16 off, u16 *v, int n)
{
	int i;

	for (i = 0; i < n; i++)
		v[i] = tr16(dev, TBL_IQLO, off + i);
}

/* one pass; returns 0 or -ETIMEDOUT if an engine command did not finish */
static int txcal_pass(struct bcm4360_dev *dev, bool refine, bool iq_only)
{
	static const u16 cmd_iqlo[2][6] = {
		{ 0x434, 0x334, 0x084, 0x267, 0x056, 0x234 },
		{ 0x423, 0x334, 0x073, 0x267, 0x045, 0x234 },
	};
	static const u16 cmd_iq[2][2] = { { 0x084, 0x056 }, { 0x073, 0x045 } };
	static const u16 r381[3] = { 0x7976, 0x7987, 0x7998 };
	static const u8 steps[6] = { 0x3d, 0x1e, 0x0f, 0x07, 0x03, 0x01 };
	static const int f_khz[3] = { 1000, 2000, 4000 };
	struct txcal_save s;
	struct bcm4360_cal *cal = &dev->cal;
	const u16 *cmds = iq_only ? cmd_iq[refine] : cmd_iqlo[refine];
	int n = iq_only ? 2 : 6, bw = cal_bw(dev), c, k, i, err = 0;
	u16 l[NC] = { 0, 0, 0 }, zero = 0;

	txcal_setup(dev, &s, iq_only);

	/* 2. start values */
	for (c = 0; c < NC; c++) {
		if (refine)
			memcpy(cal->start[c], cal->res[c], sizeof(cal->start[c]));
		else
			memset(cal->start[c], 0, sizeof(cal->start[c]));
		slot_w(dev, SLOT_A(0, c), &cal->start[c][0], 2);
		if (!iq_only) {
			slot_w(dev, SLOT_A(1, c), &cal->start[c][2], 1);
			slot_w(dev, SLOT_A(2, c), &cal->start[c][3], 1);
			slot_w(dev, SLOT_A(3, c), &cal->start[c][4], 1);
		}
	}

	/* 4. tone */
	tone_play(dev, f_khz[bw], 250, true);
	udelay(5);
	for (c = 0; c < NC; c++) {
		pclr(dev, pc(0x73a, c), 0x0100);
		pset(dev, pc(0x725, c), 0x0400);
	}

	/* 5. commands */
	for (c = 0; c < NC; c++) {
		for (k = 0; k < n; k++) {
			u16 cmd = cmds[k], v[2];
			int type = (cmd >> 8) & 0xf, slot;

			if (!cal->ladder[c]) {
				ladder_load(dev, cal->gain[c][4]);
				cal->ladder[c] = true;
			}
			bcm4360_phy_write(dev, 0x381, r381[bw]);
			if (type == 3 || type == 4)
				slot_w(dev, SLOT_A(1, c), &zero, 1);
			if (type == 4)
				slot_w(dev, SLOT_A(2, c), &zero, 1);
			for (i = 0; i < 6; i++) {
				int t;

				bcm4360_phy_write(dev, 0x383, steps[i]);
				bcm4360_phy_write(dev, 0x380, cmd | 0x8000 | c << 12);
				for (t = 0; t < 2000 && (bcm4360_phy_read(dev, 0x380) & 0xc000); t++)
					udelay(10);
				if (t == 2000)
					err = -ETIMEDOUT;
				if (!(bcm4360_radio_read(dev, rc(0x144, c)) & 0x0004))
					break;
				pset(dev, pc(0x73a, c), 0x0100);
				pclr(dev, pc(0x73a, c), 0x0100);
			}
			/* 5.5 copy the result */
			slot = type == 0 ? 0 : type - 1;
			slot_r(dev, SLOT_E(slot, c), v, slot ? 1 : 2);
			slot_w(dev, SLOT_A(slot, c), v, slot ? 1 : 2);
			if (slot)
				cal->start[c][slot + 1] = v[0];
			else
				memcpy(cal->start[c], v, sizeof(v));
			/* 5.6 */
			if (!iq_only && k == 5)
				l[c] = v[0];
		}
	}

	/* 6. store */
	for (c = 0; c < NC; c++) {
		if (iq_only) {
			memcpy(cal->iq[c], cal->start[c], sizeof(cal->iq[c]));
			continue;
		}
		memcpy(cal->res[c], cal->start[c], sizeof(cal->res[c]));
		slot_w(dev, SLOT_O0(c), &cal->start[c][0], 2);
		slot_w(dev, SLOT_P0(c), &cal->start[c][0], 2);
		slot_w(dev, SLOT_O1(c), &cal->start[c][2], 1);
		slot_w(dev, SLOT_P1(c), &cal->start[c][2], 1);
	}
	cal->valid = true;
	cal->chanspec = dev->chanspec;
	tone_stop(dev);
	bcm4360_phy_write(dev, 0x382, 0);

	/* 7. */
	txcal_restore(dev, &s, l);
	return err;
}

/* --- RX IQ calibration --- */

struct iq_est {
	s32 iq;
	u32 i, q;
};

/* cal.md "IQ estimator" */
static bool iq_estimate(struct bcm4360_dev *dev, u16 n, bool per_core, struct iq_est e[NC])
{
	bool ok = true;
	int m, o, t, c;

	ovr_pulse(dev);
	bcm4360_phy_write(dev, 0x272, n);
	pmod(dev, 0x271, 0x00ff, 0x0020);
	pclr(dev, 0x270, 0x0002);
	for (m = 0; m < (per_core ? NC : 1); m++) {
		u16 sv[NC][4];

		if (per_core) {
			for (o = 0; o < NC; o++) {
				if (o == m)
					continue;
				sv[o][0] = bcm4360_phy_read(dev, pc(0x720, o));
				sv[o][1] = bcm4360_phy_read(dev, pc(0x728, o));
				sv[o][2] = bcm4360_phy_read(dev, pc(0x721, o));
				sv[o][3] = bcm4360_phy_read(dev, pc(0x729, o));
				pset(dev, pc(0x720, o), 0x0001);
				pclr(dev, pc(0x728, o), 0x0001);
				pset(dev, pc(0x721, o), 0x0004);
				pclr(dev, pc(0x729, o), 0x0002);
			}
			udelay(1);
		}
		pset(dev, 0x270, 0x0001);
		for (t = 0; t < 1000 && (bcm4360_phy_read(dev, 0x270) & 1); t++)
			udelay(10);
		if (per_core)
			for (o = NC - 1; o >= 0; o--) {
				if (o == m)
					continue;
				bcm4360_phy_write(dev, pc(0x729, o), sv[o][3]);
				bcm4360_phy_write(dev, pc(0x721, o), sv[o][2]);
				bcm4360_phy_write(dev, pc(0x728, o), sv[o][1]);
				bcm4360_phy_write(dev, pc(0x720, o), sv[o][0]);
			}
		if (bcm4360_phy_read(dev, 0x270) & 1) {
			ok = false;
			continue;
		}
		for (c = 0; c < NC; c++) {
			if (per_core && c != m)
				continue;
			e[c].iq = (s32)((u32)bcm4360_phy_read(dev, pc(0x6c1, c)) << 16 |
					bcm4360_phy_read(dev, pc(0x6c0, c)));
			e[c].i = (u32)bcm4360_phy_read(dev, pc(0x6c3, c)) << 16 |
				 bcm4360_phy_read(dev, pc(0x6c2, c));
			e[c].q = (u32)bcm4360_phy_read(dev, pc(0x6c5, c)) << 16 |
				 bcm4360_phy_read(dev, pc(0x6c4, c));
		}
	}
	return ok;
}

/* cal.md "Phase and gain from one estimate": sin (16.16), gain (1.0 = 1024) */
static void iq_math(const struct iq_est *e, s32 *sn, s32 *g)
{
	u64 pq = (u64)e->i * e->q;
	u32 r = int_sqrt64(pq);
	s64 s = r ? div64_s64(-(s64)e->iq * 65536, r) : 0;

	*sn = clamp_t(s64, s, -65536, 65536);
	*g = e->i ? int_sqrt64(div64_u64((u64)e->q << 20, e->i)) : 1024;
}

static s32 asin_deg(s32 sn)
{
	s64 c2 = (1LL << 32) - (s64)sn * sn;

	return inv_cordic(int_sqrt64(c2 > 0 ? c2 : 0), sn);
}

static const u16 rx_save_regs[] = {
	0x720, 0x721, 0x722, 0x723, 0x724, 0x725, 0x726, 0x727, 0x728, 0x729,
	0x730, 0x731, 0x732, 0x733, 0x734, 0x735, 0x736, 0x737, 0x738, 0x739,
	0x73a, 0x73b, 0x73c, 0x73d, 0x73e, 0x747, 0x678,
};
#define NRX	ARRAY_SIZE(rx_save_regs)

/* restore order, cal.md RX IQ step 5.2 */
static const u16 rx_restore_regs[NRX] = {
	0x73e, 0x678, 0x720, 0x721, 0x722, 0x723, 0x724, 0x725, 0x727, 0x726,
	0x728, 0x729, 0x732, 0x733, 0x730, 0x731, 0x734, 0x735, 0x737, 0x738,
	0x736, 0x739, 0x73a, 0x73b, 0x73c, 0x73d, 0x747,
};

static const u16 lb_regs[6] = { 0x020, 0x021, 0x022, 0x023, 0x03a, 0x03d };

struct rxcal_save {
	u16 r19e, r40f, r401;
	u16 o0[NC][2];
	u16 rf[NC][NRX];
	u16 gain[NC][5];
	u16 lb[NC][6];
};

static void loopback_enter(struct bcm4360_dev *dev, struct rxcal_save *s)
{
	static const u16 v2[6] = { 0x0004, 0, 0x0280, 0, 0, 0 };
	static const u16 v5[6] = { 0, 0x0004, 0, 0x0201, 0, 0 };
	const u16 *v = is_5g(dev) ? v5 : v2;
	int c, i;

	for (c = 0; c < NC; c++)
		for (i = 0; i < 6; i++) {
			s->lb[c][i] = bcm4360_radio_read(dev, rc(lb_regs[i], c));
			bcm4360_radio_write(dev, rc(lb_regs[i], c), v[i]);
		}
}

static void loopback_leave(struct bcm4360_dev *dev, struct rxcal_save *s)
{
	int c, i;

	for (c = 0; c < NC; c++)
		for (i = 0; i < 6; i++)
			bcm4360_radio_write(dev, rc(lb_regs[i], c), s->lb[c][i]);
}

static int rx_save_idx(u16 reg)
{
	int i;

	for (i = 0; i < NRX; i++)
		if (rx_save_regs[i] == reg)
			return i;
	return 0;
}

static void rxcal_setup(struct bcm4360_dev *dev, struct rxcal_save *s)
{
	bool g5 = is_5g(dev);
	int bw = cal_bw(dev), c, i;
	u16 u = cal_u(dev), b1, w;

	/* 1.1-1.2 */
	bcm4360_crs_hold(dev);
	force_rfseq(dev, 2);
	for (c = 0; c < NC; c++) {
		bcm4360_phy_write(dev, pc(0x6a0, c), 0);
		bcm4360_phy_write(dev, pc(0x6a1, c), 0);
	}
	pclr(dev, 0x211, 0x0001);

	/* 1.3 */
	for (c = 0; c < NC; c++) {
		slot_r(dev, SLOT_O0(c), s->o0[c], 2);
		slot_w(dev, SLOT_O0(c), dev->cal.iq[c], 2);
	}

	/* 1.4 */
	s->r19e = bcm4360_phy_read(dev, 0x19e);
	b1 = s->r19e & 0x0002;
	pset(dev, 0x19e, 0x0002);
	s->r40f = bcm4360_phy_read(dev, 0x40f);
	pclr(dev, 0x40f, 0x0200);

	/* 1.5 */
	for (c = 0; c < NC; c++) {
		for (i = 0; i < NRX; i++)
			s->rf[c][i] = bcm4360_phy_read(dev, pc(rx_save_regs[i], c));
		gain_save(dev, c, s->gain[c]);
	}

	/* 1.6 */
	s->r401 = bcm4360_phy_read(dev, 0x401);
	pmod(dev, 0x401, 0x0007, 0x0007);
	pclr(dev, 0x401, 0x7000);

	/* 1.7 */
	for (c = 0; c < NC; c++) {
		pclr(dev, pc(0x73e, c), 0x0030);
		pset(dev, pc(0x73e, c), 0x1000);
		pset(dev, pc(0x721, c), 0x0001);
		pset(dev, pc(0x729, c), 0x0001);
		rf_u_steps(dev, c, u);
		pclr(dev, pc(0x729, c), 0x0020);
		pset(dev, pc(0x721, c), 0x0020);
		pclr(dev, pc(0x729, c), 0x0040);
		pset(dev, pc(0x721, c), 0x0040);
		pclr(dev, pc(0x729, c), 0x0800);
		pset(dev, pc(0x721, c), 0x0800);
		pclr(dev, pc(0x729, c), 0x1000);
		pset(dev, pc(0x721, c), 0x1000);
		pclr(dev, pc(0x729, c), 0xe000);
		pset(dev, pc(0x721, c), 0x2000);
		pclr(dev, pc(0x728, c), 0x3800);
		pset(dev, pc(0x721, c), 0x4000);
		pclr(dev, pc(0x728, c), 0x0002);	/* radio rev 4 */
		pset(dev, pc(0x720, c), 0x0002);
		if (g5)
			pset(dev, pc(0x729, c), 0x0020);
		pset(dev, pc(0x729, c), 0x0200);
		pset(dev, pc(0x721, c), 0x0200);
		pclr(dev, pc(0x736, c), 0x0080);
		pset(dev, pc(0x724, c), 0x0080);
		pclr(dev, pc(0x736, c), 0x0004);
		pset(dev, pc(0x724, c), 0x0004);
		pclr(dev, pc(0x736, c), 0x0002);
		pset(dev, pc(0x724, c), 0x0002);
		pclr(dev, pc(0x736, c), 0x0040);
		pset(dev, pc(0x724, c), 0x0040);
		pclr(dev, pc(0x736, c), 0x0100);
		pset(dev, pc(0x724, c), 0x0100);
		pclr(dev, pc(0x736, c), 0x0010);
		pset(dev, pc(0x724, c), 0x0010);
		pset(dev, pc(0x736, c), 0x0200);
		pset(dev, pc(0x724, c), 0x0200);
		pset(dev, pc(0x736, c), 0x0020);
		pset(dev, pc(0x724, c), 0x0020);
		pset(dev, pc(0x736, c), 0x0008);
		pset(dev, pc(0x724, c), 0x0008);
		pset(dev, pc(0x736, c), 0x0001);
		pset(dev, pc(0x724, c), 0x0001);

		w = tr16(dev, TBL_AFE, bw == 2 ? 0x441 + 2 * c : 0x140 + 0x10 * c + bw);
		pmod(dev, pc(0x735, c), 0x0700, (w & 7) << 8);
		pset(dev, pc(0x723, c), 0x0008);
		pmod(dev, pc(0x735, c), 0x3800, ((w >> 3) & 7) << 11);
		pset(dev, pc(0x723, c), 0x0010);
		pmod(dev, pc(0x737, c), 0x00ff, (w >> 6) & 0xff);
		pset(dev, pc(0x723, c), 0x0200);
		pclr(dev, pc(0x735, c), 0x4000);
		pset(dev, pc(0x723, c), 0x0020);
		pset(dev, pc(0x735, c), 0x0001);
		pset(dev, pc(0x723, c), 0x0001);
		pset(dev, pc(0x729, c), 0x0100);
		pset(dev, pc(0x721, c), 0x0100);
		pclr(dev, pc(0x678, c), 0x0001);
	}

	/* 1.8-1.9 */
	pmod(dev, 0x19e, 0x0002, b1);
	loopback_enter(dev, s);
}

static void gain_by_index(struct bcm4360_dev *dev, int c, u8 idx)
{
	u16 r[5];

	gain_record(dev, idx, r);
	gain_write(dev, c, r);
}

/* cal.md RX IQ step 2 */
static void rx_gain_search(struct bcm4360_dev *dev)
{
	enum { START, UP, DOWN };
	bool g5 = is_5g(dev), done[NC] = {}, any;
	int s[NC], st[NC], c;
	u16 lna[NC];
	static const int f_khz[3] = { 1000, 2000, 4000 };
	struct iq_est e[NC] = {};

	for (c = 0; c < NC; c++) {
		s[c] = g5 ? 4 : 0;
		st[c] = START;
		lna[c] = (bcm4360_phy_read(dev, pc(0x6dc, c)) >> 7) & 0xf;
	}
	do {
		for (c = 0; c < NC; c++) {
			int h, l;

			if (done[c])
				continue;
			if (g5) {
				h = s[c] <= 4 ? s[c] : s[c] <= 9 ? 4 : 5;
				l = s[c] <= 4 ? 0 : s[c] <= 9 ? s[c] - 4 : 5;
			} else {
				h = s[c] <= 5 ? s[c] : 5;
				l = s[c] <= 5 ? 0 : s[c] - 5;
			}
			bcm4360_phy_write(dev, pc(0x730, c), lna[c] << 6 | (g5 ? 6 : 0) << 3);
			bcm4360_phy_write(dev, pc(0x731, c), g5 ? 4 : 0);
			bcm4360_phy_write(dev, pc(0x734, c), h | l << 3);
			pset(dev, pc(0x722, c), 0x000e);
			gain_by_index(dev, c, g5 ? 0 : 10);
		}
		tone_play(dev, f_khz[cal_bw(dev)], 181, false);
		iq_estimate(dev, 0x400, false, e);
		tone_stop(dev);
		any = false;
		for (c = 0; c < NC; c++) {
			u32 p;

			if (done[c])
				continue;
			p = ((e[c].i + 512) >> 10) + ((e[c].q + 512) >> 10);
			switch (st[c]) {
			case START:
				if (p >= 5790) {
					st[c] = DOWN;
					while (s[c] >= 2) {
						p >>= 1;
						s[c]--;
						if (p < 5790)
							break;
					}
				} else if (p >= 2903) {
					done[c] = true;
				} else {
					st[c] = UP;
					if (p)
						while (s[c] <= 7) {
							p <<= 1;
							s[c]++;
							if (p >= 2903)
								break;
						}
				}
				break;
			case UP:
				if (p < 2904)
					s[c]++;
				else
					done[c] = true;
				break;
			case DOWN:
				if (p < 5790)
					done[c] = true;
				else
					s[c]--;
				break;
			}
			if (s[c] > 10)
				done[c] = true;
			dev->cal.rx_step[c] = s[c];
			any |= !done[c];
		}
	} while (any);
}

static void rxcal_restore(struct bcm4360_dev *dev, struct rxcal_save *s)
{
	int c, i;

	loopback_leave(dev, s);
	bcm4360_phy_write(dev, 0x401, s->r401);
	for (c = 0; c < NC; c++) {
		gain_write(dev, c, s->gain[c]);
		for (i = 0; i < NRX; i++) {
			u16 reg = rx_restore_regs[i];

			bcm4360_phy_write(dev, pc(reg, c), s->rf[c][rx_save_idx(reg)]);
		}
	}
	bcm4360_phy_write(dev, 0x40f, s->r40f);
	force_rfseq(dev, 2);
	pmod(dev, 0x19e, 0x0002, s->r19e);
	for (c = 0; c < NC; c++)
		slot_w(dev, SLOT_O0(c), s->o0[c], 2);
	bcm4360_crs_release(dev);
}

static void rxcal(struct bcm4360_dev *dev)
{
	static const int f_khz[3] = { 1000, 2000, 4000 };
	bool m2 = !is_5g(dev);
	struct rxcal_save s;
	s64 sum_phi[NC] = {}, sum_g[NC] = {};
	int f = f_khz[cal_bw(dev)], t, c;

	rxcal_setup(dev, &s);
	rx_gain_search(dev);

	/* 3. tone measurements */
	for (t = 0; t < 2; t++) {
		struct iq_est e1[NC] = {}, e2[NC] = {};

		tone_play(dev, t ? -f : f, 181, false);
		iq_estimate(dev, 0x4000, true, e1);
		if (m2) {
			loopback_leave(dev, &s);
			iq_estimate(dev, 0x4000, true, e2);
			loopback_enter(dev, &s);
		}
		tone_stop(dev);
		for (c = 0; c < NC; c++) {
			s32 s1, g1, s2, g2, phi;

			iq_math(&e1[c], &s1, &g1);
			phi = asin_deg(s1);
			if (m2) {
				u64 p1 = (u64)e1[c].i + e1[c].q;
				u64 p2 = (u64)e2[c].i + e2[c].q;
				u32 r = p1 ? int_sqrt64(div64_u64(p2 << 20, p1)) : 0;

				iq_math(&e2[c], &s2, &g2);
				if (p1 && r >= 42) {
					s64 sn = s1 + div_s64((s64)r * (s1 - s2), 1024);

					phi = asin_deg(clamp_t(s64, sn, -65536, 65536));
				}
			}
			sum_phi[c] += phi;
			sum_g[c] += g1;
		}
	}

	/* 4. coefficients */
	for (c = 0; c < NC; c++) {
		s32 phi = (s32)div_s64(sum_phi[c] + (sum_phi[c] < 0 ? -1 : 1), 2);
		s32 g = (s32)div_s64(sum_g[c] + 1, 2), cs, sn;

		cordic(phi, &cs, &sn);
		dev->cal.rx[c][0] = ((((s64)g * sn) >> 15) + 1) >> 1 & 0x3ff;
		dev->cal.rx[c][1] = ((((s64)g * cs) >> 15) + 1) >> 1 & 0x3ff;
		bcm4360_phy_write(dev, pc(0x6a0, c), dev->cal.rx[c][0]);
		bcm4360_phy_write(dev, pc(0x6a1, c), dev->cal.rx[c][1]);
	}

	/* 5. restore */
	rxcal_restore(dev, &s);
}

/* --- cal.md "Set core state" --- */

static void core_state(struct bcm4360_dev *dev, u8 r, u8 t)
{
	u16 r401 = bcm4360_phy_read(dev, 0x401);
	u16 r400 = bcm4360_phy_read(dev, 0x400);

	pmod(dev, 0x160, 0x0007, r);
	pmod(dev, 0x401, 0x0070, r << 4);
	pset(dev, 0x401, 0x7000);
	pclr(dev, 0x401, 0x0007);
	pset(dev, 0x400, 0x0001);
	force_rfseq(dev, 0);
	force_rfseq(dev, 1);
	pmod(dev, 0x401, 0x0007, t);
	pmod(dev, 0x401, 0x7000, r401);
	bcm4360_phy_write(dev, 0x400, r400);
}

/* --- debug: state before/after the TX IQ/LO passes --- */

static const u16 snap_phy[][2] = {	/* inclusive ranges */
	{ 0x060, 0x07f }, { 0x140, 0x1ff }, { 0x200, 0x26f }, { 0x273, 0x2ff },
	{ 0x300, 0x3ff }, { 0x400, 0x4ff }, { 0x600, 0x7ff }, { 0x800, 0x9ff },
	{ 0xa00, 0xbff },
};
static const u16 snap_radio[][2] = {
	{ 0x000, 0x1ff }, { 0x200, 0x3ff }, { 0x400, 0x5ff }, { 0x800, 0x8ff },
};
static const u16 snap_tbl[][3] = {	/* table, first, last */
	{ TBL_IQLO, 0x00, 0xff }, { TBL_AFE, 0x100, 0x10f },
	{ 0x42, 0, 127 }, { 0x62, 0, 127 }, { 0x82, 0, 127 },
};

struct cal_snap {
	u16 *v;
	unsigned int n;
};

static void snap_take(struct bcm4360_dev *dev, struct cal_snap *s)
{
	unsigned int i = 0, k;
	u16 r;

	for (k = 0; k < ARRAY_SIZE(snap_phy); k++)
		for (r = snap_phy[k][0]; r <= snap_phy[k][1]; r++)
			s->v[i++] = bcm4360_phy_read(dev, r);
	for (k = 0; k < ARRAY_SIZE(snap_radio); k++)
		for (r = snap_radio[k][0]; r <= snap_radio[k][1]; r++)
			s->v[i++] = bcm4360_radio_read(dev, r);
	for (k = 0; k < ARRAY_SIZE(snap_tbl); k++)
		for (r = snap_tbl[k][1]; r <= snap_tbl[k][2]; r++)
			s->v[i++] = tr16(dev, snap_tbl[k][0], r);
	s->n = i;
}

static unsigned int snap_size(void)
{
	unsigned int n = 0, k;

	for (k = 0; k < ARRAY_SIZE(snap_phy); k++)
		n += snap_phy[k][1] - snap_phy[k][0] + 1;
	for (k = 0; k < ARRAY_SIZE(snap_radio); k++)
		n += snap_radio[k][1] - snap_radio[k][0] + 1;
	for (k = 0; k < ARRAY_SIZE(snap_tbl); k++)
		n += snap_tbl[k][2] - snap_tbl[k][1] + 1;
	return n;
}

static void snap_diff(struct bcm4360_dev *dev, const struct cal_snap *a,
		      const struct cal_snap *b)
{
	struct device *d = &dev->pdev->dev;
	unsigned int i = 0, k, shown = 0, total = 0;
	u16 r;

#define SNAP_CMP(fmt, ...) do {						\
		if (a->v[i] != b->v[i]) {				\
			total++;					\
			if (shown++ < 200)				\
				dev_info(d, "cal diff " fmt ": %04x -> %04x\n", \
					 __VA_ARGS__, a->v[i], b->v[i]); \
		}							\
		i++;							\
	} while (0)

	for (k = 0; k < ARRAY_SIZE(snap_phy); k++)
		for (r = snap_phy[k][0]; r <= snap_phy[k][1]; r++)
			SNAP_CMP("phy %03x", r);
	for (k = 0; k < ARRAY_SIZE(snap_radio); k++)
		for (r = snap_radio[k][0]; r <= snap_radio[k][1]; r++)
			SNAP_CMP("radio %03x", r);
	for (k = 0; k < ARRAY_SIZE(snap_tbl); k++)
		for (r = snap_tbl[k][1]; r <= snap_tbl[k][2]; r++)
			SNAP_CMP("tbl %02x[%02x]", snap_tbl[k][0], r);
#undef SNAP_CMP
	dev_info(d, "cal diff: %u values changed (%u shown)\n", total, min(shown, 200u));
}

/*
 * debug: put the TX coefficient slots and LO tables back as they were;
 * BCM4360_CAL_UNDO_LIVE also the live coefficients (idx 0-3 of every core),
 * BCM4360_CAL_UNDO_LO only their LO words (idx 1-3), keeping the new IQ pair
 */
static void tx_result_undo(struct bcm4360_dev *dev, const struct cal_snap *before,
			   unsigned int parts)
{
	unsigned int i = 0, k;
	u16 r;

	for (k = 0; k < ARRAY_SIZE(snap_phy); k++)
		i += snap_phy[k][1] - snap_phy[k][0] + 1;
	for (k = 0; k < ARRAY_SIZE(snap_radio); k++)
		i += snap_radio[k][1] - snap_radio[k][0] + 1;
	for (k = 0; k < ARRAY_SIZE(snap_tbl); k++)
		for (r = snap_tbl[k][1]; r <= snap_tbl[k][2]; r++, i++) {
			u16 t = snap_tbl[k][0];

			bool live = t == TBL_IQLO && r >= 0x40 && r < 0x58 &&
				    (r & 7) <= 5;

			if (live && (parts & BCM4360_CAL_UNDO_LIVE))
				;
			else if (live && (parts & BCM4360_CAL_UNDO_LO) && (r & 7) >= 3)
				;
			else if (t == TBL_IQLO && !(r >= 0x60 && r <= 0x7b))
				continue;	/* only the O/P slots */
			if (t == TBL_AFE)
				continue;
			tw16(dev, t, r, before->v[i]);
		}
}

/*
 * debug: override the applied LO coefficients A1-A3 of every core after the
 * TX passes (core 0 A1 A2 A3, core 1 ..., core 2 ...); a negative entry
 * keeps the calibrated word
 */
static int cal_lo[9];
static int cal_lo_n;
module_param_array(cal_lo, int, &cal_lo_n, 0644);
MODULE_PARM_DESC(cal_lo, "Debug: after the TX calibration write these 9 words to A1-A3 of cores 0-2 (negative = keep)");

static void tx_lo_override(struct bcm4360_dev *dev)
{
	int i;

	for (i = 0; i < cal_lo_n && i < 9; i++)
		if (cal_lo[i] >= 0)
			tw16(dev, TBL_IQLO, 0x43 + 8 * (i / 3) + i % 3, cal_lo[i]);
	if (cal_lo_n)
		dev_info(&dev->pdev->dev, "cal: LO override (%d words)\n", cal_lo_n);
}

/* --- cal.md "Calibration sequence (single-phase)" --- */

/*
 * parts (debug): BCM4360_CAL_TX runs the TX IQ/LO passes, BCM4360_CAL_RX the
 * RX IQ calibration; BCM4360_CAL_RX_ZERO clears the RX IQ coefficients again
 * afterwards (procedure without its result).
 */
int bcm4360_calibrate(struct bcm4360_dev *dev, unsigned int parts)
{
	struct device *d = &dev->pdev->dev;
	ktime_t t0 = ktime_get();
	bool tpc_on;
	u8 rx_mask, tx_mask;
	int err = 0, err2 = 0, c;

	if (cal_bw(dev) == 2 || (dev->chanspec & 0x3800) > 0x2000) {
		/* 80 MHz needs the frequency-dependent filter (not specified) */
		dev_info(d, "calibration: 80 MHz not supported\n");
		return -EOPNOTSUPP;
	}

	/* 1. prepare */
	bcm4360_shm_write16(dev, SHM_SHARED, 0x0b8, 29000);
	if (dev->started)
		bcm4360_mac_suspend(dev);
	tpc_on = (bcm4360_phy_read(dev, 0x070) & 0xe000) == 0xe000;
	if (tpc_on)
		for (c = 0; c < NC; c++)
			dev->tpc_saved[c] = (bcm4360_phy_read(dev, pc(0x640, c)) >> 8) & 0x7f;
	pclr(dev, 0x070, 0xe000);

	/* 2. core state */
	rx_mask = bcm4360_phy_read(dev, 0x160) & 7;
	tx_mask = bcm4360_phy_read(dev, 0x401) & 7;
	if (rx_mask != 7 || tx_mask != 7)
		core_state(dev, 7, 7);

	/* 3-4: full search; 5: idle TSSI already measured at the channel set */
	dev->cal.play_saved = false;
	cal_gain(dev);
	if (parts & BCM4360_CAL_TX) {
		struct cal_snap a = {}, b = {};
		bool snap = parts & (BCM4360_CAL_DIFF | BCM4360_CAL_TX_UNDO);

		if (snap) {
			a.v = kvmalloc_array(snap_size(), sizeof(u16), GFP_KERNEL);
			b.v = kvmalloc_array(snap_size(), sizeof(u16), GFP_KERNEL);
			if (a.v && b.v)
				snap_take(dev, &a);
			else
				snap = false;
		}
		err = txcal_pass(dev, false, false);
		err2 = txcal_pass(dev, false, true);
		if (!err)
			err = err2;
		if (snap && (parts & BCM4360_CAL_TX_UNDO))
			tx_result_undo(dev, &a, parts);
		tx_lo_override(dev);
		if (snap && (parts & BCM4360_CAL_DIFF)) {
			snap_take(dev, &b);
			snap_diff(dev, &a, &b);
		}
		kvfree(a.v);
		kvfree(b.v);
	}
	if (parts & BCM4360_CAL_RX) {
		rxcal(dev);
		if (parts & BCM4360_CAL_RX_ZERO)
			for (c = 0; c < NC; c++) {
				bcm4360_phy_write(dev, pc(0x6a0, c), 0);
				bcm4360_phy_write(dev, pc(0x6a1, c), 0);
			}
	}
	tw16(dev, TBL_IQLO, 0x5f, 0xacdc);

	/* 11. finish */
	if (tpc_on)
		bcm4360_txpwr_enable(dev);
	if (rx_mask != 7 || tx_mask != 7)
		core_state(dev, rx_mask, tx_mask);
	if (dev->started)
		bcm4360_mac_enable(dev);

	dev->cal.runs++;
	dev_info(d, "calibration %u (parts %x) on %04x%s: %lld us\n", dev->cal.runs,
		 parts, dev->chanspec, err ? " (engine timeout)" : "",
		 ktime_us_delta(ktime_get(), t0));
	for (c = 0; c < NC; c++)
		dev_info(d, "  core %d: tx iq %04x %04x lo %04x %04x %04x, iq-only %04x %04x, rx a %03x b %03x (gain step %u)\n",
			 c, dev->cal.res[c][0], dev->cal.res[c][1], dev->cal.res[c][2],
			 dev->cal.res[c][3], dev->cal.res[c][4], dev->cal.iq[c][0],
			 dev->cal.iq[c][1], dev->cal.rx[c][0], dev->cal.rx[c][1],
			 dev->cal.rx_step[c]);
	return err;
}
