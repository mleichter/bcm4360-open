// SPDX-License-Identifier: GPL-2.0-only
/*
 * Station mode (spec: station.md): own address, receive address match
 * table, BSSID header template, beacon timing.
 */
#include <linux/etherdevice.h>
#include <linux/math64.h>
#include "bcm4360.h"

#define AMT_OWN		63
#define AMT_BSSID	62
#define AMT_PEER	0
#define AMT_ATTR_PEER	0x8004
#define AMT_ATTR_OWN	0x8008
#define AMT_ATTR_INFRA	0x8006
#define TMPL_HDR	0x30

/* station.md "Beacon timing" */
#define D11_TSF_LO	0x180
#define D11_TSF_HI	0x184
#define D11_TSF_BI	0x188
#define D11_TSF_TBTT	0x18c
#define D11_PRETBTT	0x612
#define SHM_DTIM	0x12
#define SHM_PRETBTT	0x96

static void amt_write(struct bcm4360_dev *dev, int e, const u8 *a, u16 attr)
{
	u32 w0 = a[0] | a[1] << 8 | a[2] << 16 | (u32)a[3] << 24;
	u32 w1 = a[4] | a[5] << 8 | (u32)attr << 16;

	d11_write32(dev, D11_SHM_CONTROL, (u32)SHM_RCMTA << 16 | (2 * e));
	d11_write32(dev, D11_SHM_DATA, w0);
	d11_write32(dev, D11_SHM_CONTROL, (u32)SHM_RCMTA << 16 | (2 * e + 1));
	d11_write32(dev, D11_SHM_DATA, w1);
}

void bcm4360_set_own_addr(struct bcm4360_dev *dev, const u8 *addr)
{
	int i;

	for (i = 0; i < 3; i++)
		bcm4360_shm_write16(dev, SHM_SHARED, 0x78c + 2 * i,
				    addr[2 * i] | addr[2 * i + 1] << 8);
	amt_write(dev, AMT_OWN, addr, is_zero_ether_addr(addr) ? 0 : AMT_ATTR_OWN);
}

void bcm4360_set_bssid(struct bcm4360_dev *dev, const u8 *bssid, const u8 *own)
{
	u8 t[20] = {};
	int i;

	amt_write(dev, AMT_BSSID, bssid,
		  is_zero_ether_addr(bssid) ? 0 : AMT_ATTR_INFRA);
	memcpy(t, bssid, ETH_ALEN);
	memcpy(t + 6, own, ETH_ALEN);
	memcpy(t + 12, bssid, ETH_ALEN);
	d11_write32(dev, D11_TMPL_ADDR, TMPL_HDR);
	for (i = 0; i < sizeof(t); i += 4)
		d11_write32(dev, D11_TMPL_DATA, get_unaligned_le32(t + i));
}

/* station.md: entry 0 = the peer (the access point); zero address clears it */
void bcm4360_set_peer(struct bcm4360_dev *dev, const u8 *addr)
{
	amt_write(dev, AMT_PEER, addr, is_zero_ether_addr(addr) ? 0 : AMT_ATTR_PEER);
}

void bcm4360_set_pretbtt(struct bcm4360_dev *dev, u16 us)
{
	d11_write16(dev, D11_PRETBTT, us);
	bcm4360_shm_write16(dev, SHM_SHARED, SHM_PRETBTT, us);
}

u64 bcm4360_tsf_read(struct bcm4360_dev *dev)
{
	u32 lo, hi, hi2;

	hi = d11_read32(dev, D11_TSF_HI);
	for (;;) {
		lo = d11_read32(dev, D11_TSF_LO);
		hi2 = d11_read32(dev, D11_TSF_HI);
		if (hi2 == hi)
			return (u64)hi << 32 | lo;
		hi = hi2;
	}
}

/*
 * Adopt the network's TSF @tsf (µs, from a beacon or probe response) and
 * beacon interval @bi (TU); the next TBTT follows from both.
 */
void bcm4360_tsf_adopt(struct bcm4360_dev *dev, u64 tsf, u16 bi)
{
	u64 ivl = (u64)(bi ?: 1024) * 1024, o, tbtt;

	div64_u64_rem(tsf, ivl, &o);
	tbtt = tsf - o + ivl * div64_u64(o + 0x18fff + ivl, ivl);

	bcm4360_macctl_mod(dev, MACCTL_TSF_WRITE, MACCTL_TSF_WRITE);
	d11_write32(dev, D11_TSF_LO, lower_32_bits(tsf));
	d11_write32(dev, D11_TSF_HI, upper_32_bits(tsf));
	d11_write32(dev, D11_TSF_BI, (u32)(bi ?: 1024) << 16);
	d11_write32(dev, D11_TSF_TBTT, lower_32_bits(tbtt));
	bcm4360_macctl_mod(dev, MACCTL_TSF_WRITE, 0);
}

void bcm4360_set_dtim(struct bcm4360_dev *dev, u8 period)
{
	bcm4360_shm_write16(dev, SHM_SHARED, SHM_DTIM, period);
}
