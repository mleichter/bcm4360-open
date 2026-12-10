// SPDX-License-Identifier: GPL-2.0-only
/*
 * Backplane access through the BAR0 core window, enumeration ROM,
 * ChipCommon report (spec: bring-up.md phases 1-3).
 */
#include "bcm4360.h"

static int bcm4360_set_window(struct bcm4360_dev *dev, u32 addr)
{
	u32 win = addr & BCM4360_WIN_MASK, check;
	int err;

	if (win == dev->cur_win)
		return 0;
	err = pci_write_config_dword(dev->pdev, BCMA_PCI_BAR0_WIN, win);
	if (!err)
		err = pci_read_config_dword(dev->pdev, BCMA_PCI_BAR0_WIN, &check);
	if (err)
		return pcibios_err_to_errno(err);
	if (check != win) {
		dev_err(&dev->pdev->dev, "BAR0 window stuck at %08x (wanted %08x)\n",
			check, win);
		return -EIO;
	}
	dev->cur_win = win;
	return 0;
}

/* Put back the window the firmware/BIOS left, so other users find it. */
void bcm4360_restore_window(struct bcm4360_dev *dev)
{
	pci_write_config_dword(dev->pdev, BCMA_PCI_BAR0_WIN, dev->saved_win);
	dev->cur_win = ~0U;
}

u32 bcm4360_read32(struct bcm4360_dev *dev, u32 addr)
{
	if (bcm4360_set_window(dev, addr))
		return ~0U;
	return ioread32(dev->regs + (addr & ~BCM4360_WIN_MASK));
}

u16 bcm4360_read16(struct bcm4360_dev *dev, u32 addr)
{
	if (bcm4360_set_window(dev, addr))
		return 0xffff;
	return ioread16(dev->regs + (addr & ~BCM4360_WIN_MASK));
}

void bcm4360_write32(struct bcm4360_dev *dev, u32 addr, u32 val)
{
	if (bcm4360_set_window(dev, addr))
		return;
	iowrite32(val, dev->regs + (addr & ~BCM4360_WIN_MASK));
}

void bcm4360_write16(struct bcm4360_dev *dev, u32 addr, u16 val)
{
	if (bcm4360_set_window(dev, addr))
		return;
	iowrite16(val, dev->regs + (addr & ~BCM4360_WIN_MASK));
}

struct bcm4360_core *bcm4360_find_core(struct bcm4360_dev *dev, u16 id)
{
	int i;

	for (i = 0; i < dev->ncores; i++)
		if (dev->cores[i].id == id && dev->cores[i].base)
			return &dev->cores[i];
	return NULL;
}

int bcm4360_scan_erom(struct bcm4360_dev *dev)
{
	u32 erom = bcm4360_read32(dev, BCM4360_ENUM_BASE + BCMA_CC_EROM);
	struct bcm4360_core *core = NULL;
	unsigned int i = 0;

	if (erom == ~0U)
		return -EIO;
	while (i < BCM4360_EROM_MAX) {
		u32 e = bcm4360_read32(dev, erom + 4 * i++);

		if (e == ~0U)
			return -EIO;
		if (e == EROM_END)
			return 0;
		if (!(e & EROM_VALID))
			continue;

		switch (e & EROM_TAG) {
		case EROM_TAG_CI: {
			u32 cib = bcm4360_read32(dev, erom + 4 * i++);

			if (dev->ncores == BCM4360_MAX_CORES) {
				core = NULL;
				break;
			}
			core = &dev->cores[dev->ncores++];
			core->id = EROM_CIA_ID(e);
			core->manuf = EROM_CIA_MANUF(e);
			core->rev = EROM_CIB_REV(cib);
			break;
		}
		case EROM_TAG_MP:
			break;
		case EROM_TAG_ADDR: {
			u32 addr = e & BCM4360_WIN_MASK;
			unsigned int type = EROM_ADDR_TYPE(e);

			if (e & EROM_ADDR_AG32)
				i++;	/* high address word: unused below 4 GiB */
			if (EROM_ADDR_SZ(e) == EROM_ADDR_SZ_SZD) {
				u32 sz = bcm4360_read32(dev, erom + 4 * i++);

				if (sz & EROM_SIZE_SG32)
					i++;
			}
			if (!core)
				break;
			if (type == EROM_ADDR_TYPE_SLAVE && EROM_ADDR_PORT(e) == 0 &&
			    !core->base)
				core->base = addr;
			if ((type == EROM_ADDR_TYPE_MWRAP ||
			     type == EROM_ADDR_TYPE_SWRAP) && !core->wrap)
				core->wrap = addr;
			break;
		}
		}
	}
	dev_warn(&dev->pdev->dev, "enumeration ROM has no end marker\n");
	return -EIO;
}

void bcm4360_report_chipcommon(struct bcm4360_dev *dev)
{
	u32 base = dev->cc->base;
	u16 sprom[BCM4360_SPROM_WORDS];
	int i;

	dev_info(&dev->pdev->dev,
		 "chipcommon: cap %08x pmu-cap %08x clkctlst %08x\n",
		 bcm4360_read32(dev, base + BCMA_CC_CAP),
		 bcm4360_read32(dev, base + BCMA_CC_PMU_CAP),
		 bcm4360_read32(dev, base + BCMA_CLKCTLST));

	for (i = 0; i < BCM4360_SPROM_WORDS; i++)
		sprom[i] = bcm4360_read16(dev, base + BCM4360_SPROM_OFF + 2 * i);
	/* Board/subsystem words only; the SPROM also holds the MAC address. */
	dev_info(&dev->pdev->dev,
		 "sprom: %04x %04x %04x %04x ... last %04x\n",
		 sprom[0], sprom[1], sprom[2], sprom[3],
		 sprom[BCM4360_SPROM_WORDS - 1]);
}
