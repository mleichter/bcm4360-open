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
| at association | + `0x10000000` briefly | brackets the TSF and TBTT register writes ("Beacon timing") |
| monitor ([rx.md](rx.md)) | + `0x01400000` | promiscuous, keep control frames |

## Beacon timing

Source: wl's join and join-complete code and the trace of an association
(the values below are from that trace where given).

Registers (32 bit):

| Register | Content |
|---|---|
| `0x180` / `0x184` | TSF timer, low / high 32 bits, in µs (read and write) |
| `0x188` | bits 16–31: beacon interval in TU (equivalently, the interval in µs shifted left by 6); `0x80000000` after init ([bring-up.md](bring-up.md) 8b step 4) |
| `0x18c` | low 32 bits of the TSF at the next target beacon transmission time (TBTT) |
| `0x612` (16 bit) | pre-TBTT time in µs (inferred: how early the microcode prepares for a beacon) |

**At join** (before authentication): pre-TBTT time *p* = `0x400`
(1024 µs, wl's value for an AC-PHY station; 2 for an ad hoc network):
`0x612` = *p* and shared memory byte `0x96` = *p*.

**At association**, with the timestamp *T* (64 bit, µs) and the beacon
interval *BI* (TU; 0 counts as 1024) of the network's beacon or probe
response (wl uses the one it stored during the scan):

1. MAC control |= `0x10000000`.
2. `0x180` = low 32 bits of *T*, `0x184` = high 32 bits.
3. `0x188` = *BI* << 16 (100 TU: `0x00640000`).
4. `0x18c` = next TBTT: with *I* = *BI* · 1024 and *o* = *T* mod *I* (the
   time since the network's last TBTT), low 32 bits of
   *T* − *o* + *I* · ⌊(*o* + `0x18fff` + *I*) / *I*⌋. For *BI* = 100 this is
   two intervals after the last TBTT. Checked: reproduces wl's value in
   the trace.
5. MAC control &= ~`0x10000000`.
6. If the frame has a TIM element: shared memory byte `0x12` = its DTIM
   period (byte 3 of the element).

wl writes `0x18c` with the same formula once more just before step 1
(its TBTT alignment), without the bracket in step 1/5.

The beacon listen interval for power save is shared memory byte `0xb6`
(0 at init: wake for every beacon); not used without power save.

## Open driver behaviour

- Station interface: frames are built and encrypted by mac80211; no
  hardware keys.
- Rates: the rate chosen by mac80211's rate control for the first
  attempt; the microcode retries at the same rate. Frame status reports
  the attempt count and whether an acknowledgement arrived
  ([tx.md](tx.md) "TX status").
- Beacon timing as above, from the timestamp and interval mac80211 hands
  over at association (the beacon or probe response it used).
- Response rates and slot time follow the network ([tx.md](tx.md)
  "Response rates", "Slot time").
- Not yet: power save, preamble settings, the peer
  entry 0.

## Verification

2026-12-11, MacBookPro11,1, NetworkManager with wpa_supplicant, 5 GHz
WPA2 (CCMP) network, `tx=1 txpc=1`: the address read from the SPROM is
the one wl uses; authentication, association and the 4-way handshake
completed within 0.05 s, DHCPv4 and DHCPv6 obtained leases, and the
connection held until the test ended it after about 90 s.

Beacon timing (same day, 5 GHz network, beacon interval 100 TU, DTIM
period 3): the TSF taken from mac80211's association data was adopted;
over 588 beacons of the network the beacon timestamp minus the TSF
register read when the driver handled the beacon stayed between −786
and −567 µs (the handling delay): the timer runs in step with the
network.

Longer run with roaming (same day, hardware power control): about
1000 s associated (5946 beacons, timestamp minus TSF −848 to −560 µs
throughout), then four roams through wpa_supplicant between the 5 GHz
and the 2.4 GHz network of one access point, each completed in 0.03 to
0.26 s with the TSF adopted anew. On 2.4 GHz the offset is a steady
about −2.1 ms (1 Mbit/s beacons take longer on air before the driver
sees them); RX header `0x14` then trails the timestamp by about 197 µs
instead of −20 to 92 µs. Of 5235 data and management frames 5063 were
acknowledged at the first transmission. mac80211's message "No basic
rates, using min rate instead" for the 2.4 GHz network comes from the
access point: its Supported Rates elements mark no rate as basic (a scan
with wl shows the same); mac80211 then takes the lowest rate as basic.
Not a driver issue.

## Counters

The MAC keeps 64 16-bit counters at shared memory bytes `0xe0`–`0x15f`
(wl copies the block in its periodic statistics update and accumulates
the differences, so the counters wrap). Meanings established on hardware
so far (2026-12-11, downloads on 2.4 and 5 GHz):

| Index | Observed meaning |
|---|---|
| 25 | frames received without error (equals the number of received HT frames delivered to the driver) |
| 48 | not a counter (changes by multiples of 65536 between reads) |

Counter 59 ran at about 10 % of counter 25 in every download; it is a
candidate for frames received with a bad checksum (unconfirmed).
Counters 21, 23, 33, 36 and 60 grow strongly on a busy 2.4 GHz channel.
The others are todo.
