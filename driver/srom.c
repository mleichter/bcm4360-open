// SPDX-License-Identifier: GPL-2.0-only
/*
 * SPROM revision 11 (docs/spec/srom.md): read the ChipCommon shadow, check
 * the CRC, parse the fields the PHY needs.
 */
#include <linux/pci.h>
#include "bcm4360.h"

#define SROM_REV_WORD	0x0e9
#define SROM_PATH0	0x06c
#define SROM_PATH_LEN	0x14

static u8 srom_crc8(const u16 *w, int n)
{
	u8 crc = 0xff;
	int i, b, k;

	for (i = 0; i < n; i++)
		for (b = 0; b < 2; b++) {
			crc ^= w[i] >> (8 * b);
			for (k = 0; k < 8; k++)
				crc = (crc & 1) ? (crc >> 1) ^ 0xab : crc >> 1;
		}
	return crc;
}

static u16 fld(const u16 *w, int word, u16 mask)
{
	return (w[word] & mask) >> __ffs(mask);
}

int bcm4360_srom_read(struct bcm4360_dev *dev)
{
	struct bcm4360_srom *s = &dev->srom;
	u16 *w;
	u8 crc;
	int i, p;

	w = kmalloc_array(BCM4360_SROM_WORDS, sizeof(*w), GFP_KERNEL);
	if (!w)
		return -ENOMEM;
	for (i = 0; i < BCM4360_SROM_WORDS; i++)
		w[i] = bcm4360_read16(dev, dev->cc->base + BCM4360_SPROM_OFF + 2 * i);

	s->rev = w[SROM_REV_WORD] & 0xff;
	crc = srom_crc8(w, BCM4360_SROM_WORDS);
	s->valid = s->rev == 11 && crc == 0x9f;
	if (!s->valid) {
		dev_err(&dev->pdev->dev, "sprom: revision %u, crc residue %02x (need 11, 9f)\n",
			s->rev, crc);
		kfree(w);
		return -EIO;
	}

	s->boardtype = w[0x002];
	s->subvendor = w[0x003];
	s->boardrev = w[0x041];
	s->boardflags = w[0x042] | (u32)w[0x043] << 16;
	s->boardflags2 = w[0x044] | (u32)w[0x045] << 16;
	s->boardflags3 = w[0x046] | (u32)w[0x047] << 16;
	for (i = 0; i < 3; i++) {
		s->macaddr[2 * i] = w[0x048 + i] >> 8;
		s->macaddr[2 * i + 1] = w[0x048 + i] & 0xff;
	}
	s->pdoff2g40 = w[0x064];
	s->ledbh[0] = w[0x04d] & 0xff;
	s->ledbh[1] = w[0x04d] >> 8;
	s->ledbh[2] = w[0x04e] & 0xff;
	s->ledbh[3] = w[0x04e] >> 8;
	s->txchain = fld(w, 0x054, 0x000f);
	s->rxchain = fld(w, 0x054, 0x00f0);
	s->epagain2g = fld(w, 0x055, 0x000e);
	s->pdgain2g = fld(w, 0x055, 0x01f0);
	s->femctrl = fld(w, 0x055, 0xf800);
	s->epagain5g = fld(w, 0x056, 0x000e);
	s->pdgain5g = fld(w, 0x056, 0x01f0);
	s->rpcal2g = w[0x0b6];
	s->rpcal5g[0] = w[0x0b7];
	s->rpcal5g[1] = w[0x0be];
	s->rpcal5g[2] = w[0x0bf];
	s->rpcal5g[3] = w[0x0c6];
	s->rxgainerr2g = w[0x0e3];
	s->subband5gver = w[0x06b];
	/* srom.md "Antenna gain": agbg0-2 and aga0-2, high byte first */
	for (i = 0; i < 6; i++) {
		u8 b = w[0x051 + i / 2] >> (i & 1 ? 0 : 8);
		u8 q = 4 * (b & 0x3f) + (b >> 6);

		s->ag_raw[i / 3][i % 3] = b;
		if (b == 0xff)
			q = 8;	/* unprogrammed (approximation of wl's 2 dB rule) */
		if (i % 3 == 0 || q > s->antgain[i / 3])
			s->antgain[i / 3] = q;
	}
	for (p = 0; p < BCM4360_RF_CORES; p++) {
		int b = SROM_PATH0 + SROM_PATH_LEN * p, r, k;

		s->maxp[p][0] = w[b] & 0xff;
		for (r = 1; r < 5; r++)
			s->maxp[p][r] = w[b + 6 + (r - 1) / 2] >> (8 * ((r - 1) & 1));
		for (k = 0; k < 3; k++) {
			s->pa[p][0][k] = w[b + 1 + k];
			for (r = 1; r < 5; r++)
				s->pa[p][r][k] = w[b + 8 + 3 * (r - 1) + k];
		}
		s->pdoff40[p] = w[0x065 + p];
		s->pdoff80[p] = w[0x068 + p];

		s->rx2g[p].elna = fld(w, b + 5, 0x0007);
		s->rx2g[p].triso = fld(w, b + 5, 0x0078);
		s->rx2g[p].byp = fld(w, b + 5, 0x0080);
		s->rx5g[p].elna = fld(w, b + 5, 0x0700);
		s->rx5g[p].triso = fld(w, b + 5, 0x7800);
		s->rx5g[p].byp = fld(w, b + 5, 0x8000);
		s->rx5gm[p].elna = fld(w, b + 4, 0x0007);
		s->rx5gm[p].triso = fld(w, b + 4, 0x0078);
		s->rx5gm[p].byp = fld(w, b + 4, 0x0080);
		s->rx5gh[p].elna = fld(w, b + 4, 0x0700);
		s->rx5gh[p].triso = fld(w, b + 4, 0x7800);
		s->rx5gh[p].byp = fld(w, b + 4, 0x8000);
	}
	kfree(w);

	/* No MAC address or country code in the log (privacy). */
	dev_info(&dev->pdev->dev,
		 "sprom rev 11 crc ok: boardtype %04x subvendor %04x boardrev %04x flags %08x/%08x/%08x chains tx %x rx %x ledbh %02x %02x %02x %02x\n",
		 s->boardtype, s->subvendor, s->boardrev, s->boardflags,
		 s->boardflags2, s->boardflags3, s->txchain, s->rxchain,
		 s->ledbh[0], s->ledbh[1], s->ledbh[2], s->ledbh[3]);
	dev_info(&dev->pdev->dev,
		 "sprom (deduced): femctrl %u (2) sub %u (1) pdgain2g %u (16) epagain2g %u rpcal2g %04x (137c) rx2g elna %u/%u/%u (4/3/4) triso %u/%u/%u (7/6/7) byp %u/%u/%u (1/1/1) extlna2g bf %u (1) bf2 %u radioflag bf %u (0) rxgainerr2g %04x\n",
		 s->femctrl, s->boardflags3 & 7, s->pdgain2g, s->epagain2g, s->rpcal2g,
		 s->rx2g[0].elna, s->rx2g[1].elna, s->rx2g[2].elna,
		 s->rx2g[0].triso, s->rx2g[1].triso, s->rx2g[2].triso,
		 s->rx2g[0].byp, s->rx2g[1].byp, s->rx2g[2].byp,
		 !!(s->boardflags & BIT(12)), !!(s->boardflags2 & BIT(12)),
		 !!(s->boardflags & BIT(1)), s->rxgainerr2g);
	dev_info(&dev->pdev->dev,
		 "sprom antenna gain bytes 2g %02x/%02x/%02x 5g %02x/%02x/%02x -> %u/%u qdB\n",
		 s->ag_raw[0][0], s->ag_raw[0][1], s->ag_raw[0][2],
		 s->ag_raw[1][0], s->ag_raw[1][1], s->ag_raw[1][2],
		 s->antgain[0], s->antgain[1]);
	for (i = 0; i < BCM4360_RF_CORES; i++)
		dev_info(&dev->pdev->dev,
			 "sprom power core %d: maxp %u/%u/%u/%u/%u pa2g %d,%d,%d pa5g %d,%d,%d %d,%d,%d %d,%d,%d %d,%d,%d pdoffset40/80 %04x/%04x\n",
			 i, s->maxp[i][0], s->maxp[i][1], s->maxp[i][2], s->maxp[i][3],
			 s->maxp[i][4], s->pa[i][0][0], s->pa[i][0][1], s->pa[i][0][2],
			 s->pa[i][1][0], s->pa[i][1][1], s->pa[i][1][2],
			 s->pa[i][2][0], s->pa[i][2][1], s->pa[i][2][2],
			 s->pa[i][3][0], s->pa[i][3][1], s->pa[i][3][2],
			 s->pa[i][4][0], s->pa[i][4][1], s->pa[i][4][2],
			 s->pdoff40[i], s->pdoff80[i]);
	dev_info(&dev->pdev->dev, "sprom pdoffset2g40 %04x\n", s->pdoff2g40);
	dev_info(&dev->pdev->dev,
		 "sprom 5g: subband5gver %04x pdgain5g %u (16) epagain5g %u rpcal5gb %04x/%04x/%04x/%04x (1244/-/-/-) extlna5g %u (1) rx5g %u.%u.%u %u.%u.%u %u.%u.%u rx5gm %u.%u.%u %u.%u.%u %u.%u.%u rx5gh %u.%u.%u %u.%u.%u %u.%u.%u (elna.triso.byp per core)\n",
		 s->subband5gver, s->pdgain5g, s->epagain5g, s->rpcal5g[0], s->rpcal5g[1],
		 s->rpcal5g[2], s->rpcal5g[3], !!(s->boardflags & BIT(28)),
		 s->rx5g[0].elna, s->rx5g[0].triso, s->rx5g[0].byp,
		 s->rx5g[1].elna, s->rx5g[1].triso, s->rx5g[1].byp,
		 s->rx5g[2].elna, s->rx5g[2].triso, s->rx5g[2].byp,
		 s->rx5gm[0].elna, s->rx5gm[0].triso, s->rx5gm[0].byp,
		 s->rx5gm[1].elna, s->rx5gm[1].triso, s->rx5gm[1].byp,
		 s->rx5gm[2].elna, s->rx5gm[2].triso, s->rx5gm[2].byp,
		 s->rx5gh[0].elna, s->rx5gh[0].triso, s->rx5gh[0].byp,
		 s->rx5gh[1].elna, s->rx5gh[1].triso, s->rx5gh[1].byp,
		 s->rx5gh[2].elna, s->rx5gh[2].triso, s->rx5gh[2].byp);
	return 0;
}
