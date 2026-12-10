// SPDX-License-Identifier: GPL-2.0-only
/*
 * bcm4360: open driver for the Broadcom BCM4360 802.11ac chip.
 *
 * Skeleton only: binds the PCI device, maps BAR0 and reports the chip ID
 * from the ChipCommon core. It does not touch the radio.
 */

#include <linux/module.h>
#include <linux/pci.h>

#define BCM4360_PCI_BAR0_WIN	0x80	/* PCI config: BAR0 backplane window */
#define BCM_ENUM_BASE		0x18000000	/* ChipCommon core on the backplane */
#define CC_CHIPID		0x00
#define CC_CHIPID_ID_MASK	0x0000ffff
#define CC_CHIPID_REV_MASK	0x000f0000
#define CC_CHIPID_REV_SHIFT	16

struct bcm4360_dev {
	struct pci_dev *pdev;
	void __iomem *regs;
};

static int bcm4360_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct bcm4360_dev *dev;
	u32 chipid;
	int err;

	dev = devm_kzalloc(&pdev->dev, sizeof(*dev), GFP_KERNEL);
	if (!dev)
		return -ENOMEM;
	dev->pdev = pdev;

	err = pcim_enable_device(pdev);
	if (err)
		return err;

	dev->regs = pcim_iomap_region(pdev, 0, KBUILD_MODNAME);
	if (IS_ERR(dev->regs))
		return PTR_ERR(dev->regs);

	pci_set_master(pdev);

	/* Point the BAR0 window at ChipCommon and read the chip ID. */
	err = pci_write_config_dword(pdev, BCM4360_PCI_BAR0_WIN, BCM_ENUM_BASE);
	if (err)
		return pcibios_err_to_errno(err);

	chipid = ioread32(dev->regs + CC_CHIPID);
	dev_info(&pdev->dev, "chip %04x rev %u\n",
		 chipid & CC_CHIPID_ID_MASK,
		 (chipid & CC_CHIPID_REV_MASK) >> CC_CHIPID_REV_SHIFT);

	pci_set_drvdata(pdev, dev);
	return 0;
}

static void bcm4360_remove(struct pci_dev *pdev)
{
}

static const struct pci_device_id bcm4360_ids[] = {
	{ PCI_DEVICE(PCI_VENDOR_ID_BROADCOM, 0x43a0) },
	{ }
};
MODULE_DEVICE_TABLE(pci, bcm4360_ids);

static struct pci_driver bcm4360_driver = {
	.name		= KBUILD_MODNAME,
	.id_table	= bcm4360_ids,
	.probe		= bcm4360_probe,
	.remove		= bcm4360_remove,
};
module_pci_driver(bcm4360_driver);

MODULE_DESCRIPTION("Open driver for Broadcom BCM4360 802.11ac (skeleton)");
MODULE_LICENSE("GPL");
