# Station mode: addresses, filters, association

Status: draft, from the proprietary driver's MAC code and the mmiotrace
of wl loading and connecting to an access point (WPA2, 5 GHz). The open
driver connects to a WPA2 network with it (see "Verification").

The microcode receives, acknowledges and filters frames by the addresses
in the receive address match table, the MAC control register (rx.md "MAC
control bits") and a header template. Authentication, association,
encryption keys and connection monitoring can all run on the host
(mac80211 software crypto); this file lists what the hardware needs for
it.

## Station address

Source: SPROM words `0x048`–`0x04a` ([srom.md](srom.md)); each word holds
two address bytes, high byte first (byte 0 = bits 8–15 of word `0x048`).
Verified: equals the address wl uses.

The address goes to two places:

1. Shared memory bytes `0x78c`, `0x78e`, `0x790`: the address as three
   16-bit little-endian words (byte 0 in bits 0–7 of `0x78c`)
   ([bring-up.md](bring-up.md) phase 8d writes it at init).
2. Entry 63 of the address match table with attribute `0x8008`. wl
   rewrites this entry at every channel set.

## Receive address match table (AMT)

Object memory routing 4 ([bring-up.md](bring-up.md) phase 7: control `0x160` = routing << 16 | word index, data `0x164`):
128 words of 32 bit = 64 entries of two words. Entry *e* occupies words
2*e* and 2*e* + 1:

| Word | Bits | Content |
|---|---|---|
| 2*e* | 0–31 | address bytes 0–3 (byte 0 in bits 0–7) |
| 2*e* + 1 | 0–15 | address bytes 4–5 (byte 4 in bits 0–7) |
| 2*e* + 1 | 16–31 | attributes |

Attributes as wl uses them (meaning of the low bits inferred from which
address they are used for):

| Value | Used for |
|---|---|
| `0x8008` | own address (entry 63): match as receiver address (address 1) |
| `0x8006` | BSSID of an infrastructure network (entry 62): match as address 2 and 3 |
| `0x8002` | BSSID of an independent (ad hoc) network (entry 62) |
| `0x8004` | peer address (entry 0, written just before association) |
| `0x0000` | entry unused (also used for an all-zero BSSID) |

Bit 15 marks the entry valid. wl clears all 128 words after the
microcode start ([bring-up.md](bring-up.md) phase 7). When wl updates an
entry with bit 15 set in the new attribute, it ORs in the attribute bits
already stored for that entry.

## BSSID

When the BSSID changes (wl: on join, cleared on leave):

1. Entry 62 = BSSID, attribute `0x8006` (infrastructure), or `0` if the
   BSSID is all zero.
2. Template RAM (`0x130` = byte address, `0x134` = 32-bit data,
   auto-increment) at byte `0x30`, 20 bytes:
   BSSID, own address, BSSID, two bytes 0. These are addresses 1–3 of the
   header the microcode uses for frames it builds itself.

## Filters (MAC control `0x120`)

| Situation | wl value | Notes |
|---|---|---|
| station, running | `0x44020403` | infrastructure, no promiscuous bits |
| scanning | + `0x00100000` | accept beacons and probe responses of all networks |
| at association | + `0x10000000` once | adopt the TSF of the network's next beacon |
| monitor ([rx.md](rx.md)) | + `0x01400000` | promiscuous, keep control frames |

## Open driver behaviour

- Station interface: frames are built and encrypted by mac80211; no
  hardware keys.
- Rates: the rate chosen by mac80211's rate control for the first
  attempt; the microcode retries at the same rate. Frame status reports
  the attempt count and whether an acknowledgement arrived
  ([tx.md](tx.md) "TX status").
- Not yet: TSF adoption, beacon interval and DTIM in shared memory, power
  save, short slot and preamble settings, the peer entry 0.

## Verification

2026-12-11, MacBookPro11,1, NetworkManager with wpa_supplicant, 5 GHz
WPA2 (CCMP) network, `tx=1 txpc=1`: the address read from the SPROM is
the one wl uses; authentication, association and the 4-way handshake
completed within 0.05 s, DHCPv4 and DHCPv6 obtained leases, and the
connection held until the test ended it after about 90 s.
