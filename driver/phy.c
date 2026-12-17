// SPDX-License-Identifier: GPL-2.0-only
/*
 * AC-PHY initialisation up to the first channel set
 * (spec: phy-init.md steps 1-4, phy-tables.md).
 */
#include <linux/firmware.h>
#include <linux/unaligned.h>

#include "bcm4360.h"

#define PHY_TBL_ID		0x00d
#define PHY_TBL_OFF		0x00e
#define PHY_TBL_LO		0x00f
#define PHY_TBL_HI		0x010
#define PHY_TBL_WIDE		0x011	/* entries wider than 32 bits */
#define PHY_TBL_INIT_GATE	0x19e	/* bit 1 held during table load */

#define ACPT_MAGIC		0x54504341
#define PMU_VREG0_SHIFT		20
#define PMU_VREG0_MASK		0x01f00000
#define PMU_VREG0_MBP11_1	2	/* observed; source todo (phy-init.md) */

struct acpt_hdr {
	__le32 magic;
	__le32 count;
} __packed;

struct acpt_rec {
	__le16 id;
	__le16 width;
	__le32 offset;
	__le32 count;
	u8 data[];
} __packed;

/* Walk the table file; validate everything before anything is written. */
static const struct acpt_rec *acpt_next(const struct firmware *fw, size_t *pos)
{
	const struct acpt_rec *r;
	size_t bytes;
	u16 width;

	if (*pos + sizeof(*r) > fw->size)
		return NULL;
	r = (const struct acpt_rec *)(fw->data + *pos);
	width = le16_to_cpu(r->width);
	if (width != 8 && width != 16 && width != 32 && width != 48)
		return NULL;
	if (le32_to_cpu(r->count) == 0 || le32_to_cpu(r->count) > 4096 ||
	    le32_to_cpu(r->offset) > 0xffff)
		return NULL;
	bytes = le32_to_cpu(r->count) * (width / 8);
	if (*pos + sizeof(*r) + bytes > fw->size)
		return NULL;
	*pos += sizeof(*r) + ALIGN(bytes, 4);
	return r;
}

static u32 acpt_entry(const struct acpt_rec *r, u32 i)
{
	switch (le16_to_cpu(r->width)) {
	case 8:
		return r->data[i];
	case 16:
		return get_unaligned_le16(r->data + 2 * i);
	default:
		return get_unaligned_le32(r->data + 4 * i);
	}
}

static int acpt_check(struct bcm4360_dev *dev, const struct firmware *fw, u32 *n)
{
	const struct acpt_hdr *h = (const void *)fw->data;
	size_t pos = sizeof(*h);
	u32 i;

	if (fw->size < sizeof(*h) || le32_to_cpu(h->magic) != ACPT_MAGIC)
		return -EINVAL;
	*n = le32_to_cpu(h->count);
	for (i = 0; i < *n; i++)
		if (!acpt_next(fw, &pos))
			return -EINVAL;
	return 0;
}

void bcm4360_phy_table_write_rec(struct bcm4360_dev *dev, const struct acpt_rec *r)
{
	u32 i, n = le32_to_cpu(r->count);

	bcm4360_phy_write(dev, PHY_TBL_ID, le16_to_cpu(r->id));
	bcm4360_phy_write(dev, PHY_TBL_OFF, le32_to_cpu(r->offset));
	for (i = 0; i < n; i++) {
		u32 v;

		if (le16_to_cpu(r->width) == 48) {
			/* register-access.md: word 0 via 0x011, then the data port */
			const u8 *e = r->data + 6 * i;

			bcm4360_phy_write(dev, PHY_TBL_WIDE, get_unaligned_le16(e));
			d11_write16(dev, D11_PHY_DATA, get_unaligned_le16(e + 2));
			d11_write16(dev, D11_PHY_DATA, get_unaligned_le16(e + 4));
			continue;
		}
		v = acpt_entry(r, i);
		if (le16_to_cpu(r->width) == 32)
			bcm4360_phy_write(dev, PHY_TBL_HI, v >> 16);
		bcm4360_phy_write(dev, PHY_TBL_LO, v & 0xffff);
	}
}

u16 bcm4360_phy_table_read16(struct bcm4360_dev *dev, u16 id, u16 off)
{
	bcm4360_phy_write(dev, PHY_TBL_ID, id);
	bcm4360_phy_write(dev, PHY_TBL_OFF, off);
	return bcm4360_phy_read(dev, PHY_TBL_LO);
}

void bcm4360_phy_table_write16(struct bcm4360_dev *dev, u16 id, u16 off, u16 val)
{
	bcm4360_phy_write(dev, PHY_TBL_ID, id);
	bcm4360_phy_write(dev, PHY_TBL_OFF, off);
	bcm4360_phy_write(dev, PHY_TBL_LO, val);
}

/* Validate a table-set file and list its records (at most max). */
int bcm4360_acpt_index(const struct firmware *fw, const struct acpt_rec **recs,
		       u32 max, u32 *n)
{
	size_t pos = sizeof(struct acpt_hdr);
	u32 i;
	int err = acpt_check(NULL, fw, n);

	if (err || *n > max)
		return -EINVAL;
	for (i = 0; i < *n; i++)
		recs[i] = acpt_next(fw, &pos);
	return 0;
}

/*
 * Read back the 8- and 16-bit tables (the read protocol for wider entries
 * is not specified yet). Where an ID is written twice, only the later
 * record is checked.
 */
static void phy_tables_verify(struct bcm4360_dev *dev, const struct firmware *fw,
			      u32 n)
{
	const struct acpt_rec *recs[64];
	u32 i, j, k, checked = 0, bad = 0, ntbl = 0;
	size_t pos = sizeof(struct acpt_hdr);

	if (n > ARRAY_SIZE(recs))
		return;
	for (i = 0; i < n; i++)
		recs[i] = acpt_next(fw, &pos);
	for (i = 0; i < n; i++) {
		const struct acpt_rec *r = recs[i];
		u16 id = le16_to_cpu(r->id);

		for (k = i + 1; k < n; k++)
			if (le16_to_cpu(recs[k]->id) == id)
				break;
		if (le16_to_cpu(r->width) >= 32 || k < n)
			continue;	/* 32-bit or wider, or overwritten later */
		ntbl++;
		for (j = 0; j < le32_to_cpu(r->count); j++) {
			u16 got = bcm4360_phy_table_read16(dev, id, le32_to_cpu(r->offset) + j);

			checked++;
			if (got != (u16)acpt_entry(r, j)) {
				if (bad++ < 4)
					dev_warn(&dev->pdev->dev,
						 "phy table %#x[%u]: %04x, expected %04x\n",
						 id, j, got, (u16)acpt_entry(r, j));
			}
		}
	}
	dev_info(&dev->pdev->dev, "phy tables read back: %u tables, %u entries, %u mismatches\n",
		 ntbl, checked, bad);
}

static int bcm4360_phy_load_tables(struct bcm4360_dev *dev)
{
	const struct firmware *fw;
	size_t pos = sizeof(struct acpt_hdr);
	u16 gate;
	u32 i, n;
	int err;

	err = request_firmware(&fw, BCM4360_FW_PHYTABLES, &dev->pdev->dev);
	if (err) {
		dev_err(&dev->pdev->dev, "%s missing; see tools/bcm4360-fwcutter.py\n",
			BCM4360_FW_PHYTABLES);
		return err;
	}
	err = acpt_check(dev, fw, &n);
	if (err) {
		dev_err(&dev->pdev->dev, "%s: malformed\n", BCM4360_FW_PHYTABLES);
		goto out;
	}

	gate = bcm4360_phy_read(dev, PHY_TBL_INIT_GATE) & 0x0002;
	bcm4360_phy_mod(dev, PHY_TBL_INIT_GATE, 0x0002, 0x0002);
	for (i = 0; i < n; i++)
		bcm4360_phy_table_write_rec(dev, acpt_next(fw, &pos));
	bcm4360_phy_mod(dev, PHY_TBL_INIT_GATE, 0x0002, gate);
	dev_info(&dev->pdev->dev, "%s: %u tables written\n", BCM4360_FW_PHYTABLES, n);

	phy_tables_verify(dev, fw, n);
out:
	release_firmware(fw);
	return err;
}

/* phy-init.md steps 1-4. Radio must be up (bring-up phase 9). */
int bcm4360_phy_init_early(struct bcm4360_dev *dev)
{
	u32 cc = dev->cc->base, v;
	u8 rev = d11_read16(dev, D11_PHY_VERSION) & 0xff;
	int err;

	if (rev > 1) {
		dev_err(&dev->pdev->dev, "phyrev %u: only 0/1 table set is specified\n", rev);
		return -ENODEV;
	}

	/* 1. early fixes */
	if (rev == 1 || rev == 3 || rev > 5)
		bcm4360_phy_mod(dev, 0x1b0, 0x8000, 0x8000);
	if ((bcm4360_phy_read(dev, 0x000) & 0xf) < 2) {
		bcm4360_write32(dev, cc + BCMA_CC_PMU_REGCTL_ADDR, 0);
		v = bcm4360_read32(dev, cc + BCMA_CC_PMU_REGCTL_DATA);
		v = (v & ~PMU_VREG0_MASK) | PMU_VREG0_MBP11_1 << PMU_VREG0_SHIFT;
		bcm4360_write32(dev, cc + BCMA_CC_PMU_REGCTL_DATA, v);
	}
	bcm4360_write32(dev, cc + BCMA_CC_GPIOCTL,
			bcm4360_read32(dev, cc + BCMA_CC_GPIOCTL) & ~0xffffU);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x032, 0x0032);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x180, 0x0527);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x182, 0x01f4);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x184, 0x0000);

	/* 2. register defaults (phyrev 1) */
	bcm4360_phy_write(dev, 0x410, 0x0077);
	bcm4360_phy_write(dev, PHY_BCAST | 0x73e, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x725, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x722, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x723, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x724, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x725, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x726, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x727, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x750, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x728, 0x0080);
	bcm4360_phy_write(dev, PHY_BCAST | 0x720, 0x0180);
	bcm4360_phy_write(dev, PHY_BCAST | 0x729, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x721, 0x5000);
	bcm4360_phy_write(dev, PHY_BCAST | 0x73a, bcm4360_phy_read(dev, 0x73a) | 0x0100);
	bcm4360_phy_write(dev, PHY_BCAST | 0x725, bcm4360_phy_read(dev, 0x725) | 0x0400);

	/* 3. initial tables */
	err = bcm4360_phy_load_tables(dev);
	if (err)
		return err;

	/* 4. TSSI default (no extra detector on this board) */
	bcm4360_phy_write(dev, PHY_BCAST | 0x645, 0x025c);

	dev_info(&dev->pdev->dev, "phy init steps 1-4 done: phy[0x1b0] %04x, phy[0x645/0x845/0xa45] %04x/%04x/%04x\n",
		 bcm4360_phy_read(dev, 0x1b0), bcm4360_phy_read(dev, 0x645),
		 bcm4360_phy_read(dev, 0x845), bcm4360_phy_read(dev, 0xa45));
	return 0;
}

static bool posttune = true;
module_param(posttune, bool, 0444);
MODULE_PARM_DESC(posttune, "Debug: post-tune defaults after the first channel set (phy-init.md step 6, default on)");

/* phy-init.md step 6: post-tune defaults, after the first channel set */
void bcm4360_phy_post_tune(struct bcm4360_dev *dev)
{
	static const u16 ra[] = { 0x33a, 0x33b, 0x33e, 0x33f, 0x342, 0x343, 0x346, 0x347 };
	static const u16 rb[] = { 0x33c, 0x33d, 0x340, 0x341, 0x344, 0x345, 0x348, 0x349 };
	u8 rev = d11_read16(dev, D11_PHY_VERSION) & 0xff;
	u16 a = rev < 2 ? 0x043f : 0x0415;
	u16 b = rev < 2 ? 0x03c0 : 0x0395;
	int i;

	if (!posttune)
		return;
	for (i = 0; i < ARRAY_SIZE(ra); i++)
		bcm4360_phy_write(dev, ra[i], a);
	for (i = 0; i < ARRAY_SIZE(rb); i++)
		bcm4360_phy_write(dev, rb[i], b);
	if (rev < 2) {
		bcm4360_phy_write(dev, 0x16e, 0x0013);
		bcm4360_phy_write(dev, 0x16f, 0x07d0);
		bcm4360_phy_write(dev, 0x170, 0x07d0);
	}
	dev_info(&dev->pdev->dev, "post-tune defaults: phy[0x33a/0x33c/0x16e/0x16f/0x170] %04x/%04x/%04x/%04x/%04x\n",
		 bcm4360_phy_read(dev, 0x33a), bcm4360_phy_read(dev, 0x33c),
		 bcm4360_phy_read(dev, 0x16e), bcm4360_phy_read(dev, 0x16f),
		 bcm4360_phy_read(dev, 0x170));
}
