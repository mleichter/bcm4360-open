# Transmit path

Status: draft, from the proprietary driver's transmit code (D11 core
revision 42 branch) and the mmiotrace of a scan. Verified on hardware on
2.4 and 5 GHz (see "Verification"). Builds on [rx.md](rx.md) (DMA descriptors, interrupts) and
[bring-up.md](bring-up.md) phase 8c (ring allocation, engine enable).

## Overview

A frame is queued by writing a 4-byte offload header, a 124-byte TX
header and the 802.11 frame (without FCS; the hardware appends it) into a DMA buffer, describing
the buffer in the ring of one of the TX FIFOs and advancing that engine's
pointer. The microcode transmits it and reports the result in a TX status
FIFO read through MAC registers `0x170`–`0x17c`.

## TX FIFOs and engines

D11 revision 42 uses 64-bit DMA engines. TX engine *n* has its registers
at `0x200` + `0x40`·*n*:

| Offset | Register |
|---|---|
| `+0x00` | control |
| `+0x04` | pointer: bus address (low 32 bits) of the descriptor after the last one posted |
| `+0x08` / `+0x0c` | ring address low / high (bring-up phase 8c) |
| `+0x10` | status 0: bits 0–12 offset of the current descriptor in the ring |
| `+0x14` | status 1 |

Control word fields (wl's TX init writes them before the enable bit):
bits 6–7, 18–20, 21–23, 24–25 are engine parameters; bit 11 disables the
descriptor parity check; bit 0 enables the engine. The observed running
value is `0x03780841` (as phase 8c). wl rewrites the same value after a
channel change (read-modify-write that leaves it unchanged here).

FIFO use observed in the trace: management frames of a scan (probe
requests) go to FIFO 3 (`0x2c0`); data frames to FIFO 1 (`0x240`). wl's
FIFO to access-category map is (FIFO 0…3) → (BK, BE, VI, VO).

## Descriptors

16 bytes, the same layout as RX ([rx.md](rx.md)):

| Word | Content |
|---|---|
| 0 | flags: bit 31 start of frame, bit 30 end of frame, bit 29 interrupt on completion, bit 28 end of table (last descriptor of the ring; the engine wraps to the first) |
| 1 | buffer length, bits 0–14 |
| 2 | buffer bus address, low word |
| 3 | buffer bus address, high word: `0x80000000` |

A frame in one buffer uses one descriptor with bits 31, 30 and 29 set.
After writing the descriptor, write the TX pointer register with the bus
address of the next free descriptor (ring base + 16 × index). The engine
transmits descriptors until its current position reaches the pointer; an
engine whose pointer equals the ring base after enable is empty.

## Offload header (4 bytes)

wl puts a TCP-offload header in front of the TX header (its TX path adds it
when the offload engine is present, as on this chip). Bit 0 of byte 0
selects the long form (16 bytes) instead of the short one (4 bytes). wl
uses the short form with byte 0 = `0x02` and bytes 1–3 = 0. The hardware
always expects it: without it the TX header is read 4 bytes too far on
(observed: TX status with frame ID 0 and suppression reason 4).

## TX header (124 bytes)

Little-endian 16-bit fields unless noted. Everything not listed is 0.

| Offset | Field |
|---|---|
| `0x00` | 0 |
| `0x02` | MAC TX control (below) |
| `0x04` | bit 1: fixed rate, one rate entry (wl: management frames, EAPOL and any frame with an explicitly set rate); 0 for frames whose rates come from rate selection, which carry two rate entries (four with a microcode feature wl checks); bit 2 is added for VHT rates |
| `0x06` | chanspec the frame is sent on (the current one) |
| `0x08` | byte: length of the 802.11 MAC header: control frames 16, management 24, data 24 (30 with four addresses), +2 for QoS data |
| `0x0a` | frame length including the 4-byte FCS |
| `0x0c` | frame ID: bits 0–2 TX FIFO, bits 5–8 fragment number, bits 9–14 a sequence counter chosen by the driver; returned in the TX status |
| `0x0e` | copy of the frame's sequence control field |
| `0x10` | lifetime-related value, used only with MAC TX control bit 12 |
| `0x14`–`0x63` | rate entries, up to four of 20 bytes, tried in order; entry 0 at `0x14` |
| `0x64`–`0x7b` | A-MPDU related, 0 otherwise |

MAC TX control (`0x02`):

| Bit | Meaning |
|---|---|
| 7 | expect an acknowledgement: set for frames whose receiver address is unicast, unless the frame asks for no ACK |
| 9 | beacon (wl sets it when frame control byte 0 is `0x80`) |
| 11 | the hardware assigns the sequence number (wl: all frames except QoS data and control frames; the frame's sequence number field then holds only the fragment number) |
| 12 | value at `0x10` valid |
| 14 | first fragment of the frame (wl sets it for fragment 0) |

Rate entry (offsets relative to the entry):

| Offset | Field |
|---|---|
| `+0x00` | PHY TX control 0 (below) |
| `+0x02` | PHY TX control 1 |
| `+0x04` | PHY TX control 2 |
| `+0x06` | PLCP header, 6 bytes (below) |
| `+0x0e` | rate in units of 500 kbit/s |
| `+0x10` | entry flags (below) |

Entry flags (`+0x10`):

| Bits | Meaning |
|---|---|
| 0 | protection frame (RTS or CTS) is sent at an OFDM rate; 0 for CCK |
| 2 | precede the frame with RTS/CTS |
| 3 | precede the frame with CTS-to-self (instead of bit 2) |
| 4 | CCK protection rate other than 1 Mbit/s, sent with short preamble (inferred from the peer's preamble setting wl checks) |
| 5 | last entry used (set on the last entry only) |
| 8–11 | low four bits of the protection rate's PLCP SIGNAL value: for OFDM the rate code ([PLCP header](#plcp-header)), for CCK the rate in units of 100 kbit/s (`0x0a`, `0x14`, `0x37`, `0x6e`) |

All flags 0 means no protection. The header has no RTS frame or
duration field: the microcode builds the protection frame itself. wl sets
the protection bits on every rate entry of a frame, each with the
protection rate derived from that entry's rate (a basic rate of the
band). It protects a frame with RTS/CTS when it is a data or management
frame to a unicast receiver and longer than the RTS threshold or marked
for RTS, and, with its default setting, every A-MPDU sent at an HT or VHT
rate. CTS-to-self is used for OFDM rates while 2.4 GHz protection is on.

Entry 1 is the fallback for the retries after those at entry 0. wl
writes two fallback thresholds to shared memory ([bring-up.md](bring-up.md)
8b, step 11): byte `0x44` = 3 and byte `0x46` = 2, and the retry limits
7 and 6 to scratch words 6 and 7. Observed on hardware: frames from the
open driver switch to entry 1 after 3 transmissions at entry 0, with and
without RTS/CTS, for up to 4 more at entry 1. wl's trace also has
frames that switch after 2; all of them are rate-selected data frames
sent through its A-MPDU path at HT/VHT rates (and protected by RTS).
Which property selects the threshold of 2 is open: not RTS/CTS alone,
and the TX header has no other per-frame bit wl sets for it.
The open driver puts the first two rates of
mac80211's retry chain into entries 0 and 1 (entry 0 twice if the chain
has one usable rate).

## PHY TX control words (AC-PHY)

**Control 0:**

| Bits | Meaning |
|---|---|
| 0–1 | frame format: 0 CCK, 1 OFDM, 2 HT, 3 VHT |
| 2 | always 1 |
| 3 | transmit beamforming (wl then takes the core mask from its beamforming setting) |
| 4 | short preamble (wl sets it for CCK rates other than 1 Mbit/s when the peer uses short preambles) |
| 6–9 | mask of the transmit cores |
| 14–15 | frame bandwidth: 0 = 20, 1 = 40, 2 = 80, 3 = 160 MHz |

**Control 1:** bits 3–8 a per-rate power offset (0 = none), bits 0–2 the
position of the frame inside a wider channel: the chanspec's sideband
field (bits 8–10) shifted right by log2(frame width / 20 MHz). A 20 MHz
frame in a 20 MHz channel gets 0.

**Control 2:** for CCK the rate's index in (1, 2, 5.5, 11 Mbit/s); for
OFDM in (6, 9, 12, 18, 24, 36, 48, 54 Mbit/s); for HT the MCS; for VHT
(number of streams − 1) << 4 | MCS. Bit 6 = STBC. The guard interval is
not part of the control words; it is signalled in the PLCP header only.

## PLCP header

The six bytes at entry offset `+0x06` are the frame's PLCP header as
defined by IEEE 802.11, with fields the PHY computes left 0. *L* is the
frame length including FCS.

- **OFDM:** bits 0–3 the SIGNAL rate code (6, 9, 12, 18, 24, 36, 48,
  54 Mbit/s → `0xb`, `0xf`, `0xa`, `0xe`, `0x9`, `0xd`, `0x8`, `0xc`),
  bits 5–16 *L*; bytes 3–5 = 0.
- **CCK:** byte 0 SIGNAL = rate in units of 100 kbit/s; byte 1 SERVICE =
  `0x04` (locked clocks), plus `0x80` (length extension) at 11 Mbit/s when
  rounding added 8 or more bit-times; bytes 2–3 LENGTH = transmit time in
  µs (1 Mbit/s: 8·*L*; 2: 4·*L*; 5.5: ⌈16·*L*/11⌉; 11: ⌈8·*L*/11⌉);
  bytes 4–5 (CRC) = 0.
- **HT** (mixed format; the six bytes are the HT-SIG fields): byte 0 = MCS
  (bits 0–6), bit 7 = 40 MHz frame; bytes 1–2 = *L* (little-endian);
  byte 3 = `0x07` (smoothing, not sounding, reserved bit) plus `0x10` for
  STBC, `0x40` for LDPC coding, `0x80` for short guard interval (and bit 3
  in an A-MPDU); bytes 4–5 = 0 (CRC and tail are added by the PHY).

## HT rates

For an HT rate entry (wl's rate code with encoding 1, MCS 0–31):

- Control 0: frame format 2, bandwidth bits as for the frame's width.
- Control 2: the MCS (bit 6 for STBC).
- PLCP: the HT form above, with *L* = frame length including FCS.
- Rate `+0x0e`: the PHY rate in units of 500 kbit/s, rounded down (MCS 0–7
  at 20 MHz, long guard interval: 13, 26, 39, 52, 78, 104, 117, 130).
- The TX header has no further HT-specific field for a frame that is not
  part of an A-MPDU.

**Duration field.** wl writes the 802.11 duration of a unicast frame
itself: SIFS (16 µs on 5 GHz, 10 µs on 2.4 GHz) plus the transmit time of
a 14-byte acknowledgement at the response rate. The response rate is the
band's basic rate chosen for the data rate's *reference rate*: the rate
itself for CCK and OFDM; for HT the OFDM rate given by MCS mod 8 (and for
VHT by the MCS): 6, 12, 18, 24, 36, 48, 54, 54 Mbit/s (VHT MCS 8 and 9:
54). The open driver picks the highest basic rate of the network not above
the reference rate (the IEEE 802.11 control response rule; wl keeps a
table per band for this), or 6 Mbit/s if there is none.

## Response rates

The microcode sends acknowledgements, block acknowledgements and CTS
frames itself. It takes their rate from a map in shared memory: one
16-bit entry per receivable legacy rate, holding the shared-memory
address of the rate block it answers with. HT frames are answered by
way of their reference rate's OFDM entry (MCS mod 8: 6, 12, 18, 24, 36,
48, 54, 54 Mbit/s, as for the duration).

| Entries | Byte offset of the entry for rate *r* |
|---|---|
| OFDM | `0x1e0` + 2 × (the SIGNAL-field rate code of *r*: 6 `0xb`, 9 `0xf`, 12 `0xa`, 18 `0xe`, 24 `0x9`, 36 `0xd`, 48 `0x8`, 54 `0xc`) |
| CCK | `0x220` + 2 × (*r* in units of 100 kbit/s, low 4 bits: 1 `0xa`, 2 `0x4`, 5.5 `0x7`, 11 `0xe`) |

The initial values (`initvals42.bin`) leave every entry pointing at the
rate block of its own rate, so without further setup each frame is
answered at its own rate: a 54 Mbit/s or MCS 7/15/23 frame gets a 54
Mbit/s block acknowledgement. wl rewrites the entries of the band's
rates (the four CCK rates on 2.4 GHz only, all eight OFDM rates on both
bands) whenever the band or the network's rate set changes:

    entry(r) = initial value of entry(response(r))

where *response(r)* is the highest basic rate of the network of the same
modulation (CCK or OFDM) not above *r*, or, if there is none, the highest
mandatory rate of that modulation not above *r* (OFDM 6, 12, 24; CCK 1,
2, 5.5, 11). Before a network is known, the basic rates are the
mandatory ones.

Seen in the wl trace (2.4 GHz and 5 GHz, before and after joining):
OFDM 6 and 9 are answered at 6, 12 and 18 at 12, 24 to 54 at 24 Mbit/s;
each CCK rate at itself. The decompiled routine (`wlc_set_ratetable`)
looks *response(r)* up in a per-band table indexed by the reference rate
and falls back to the lowest rate of the rate set when the table holds
none; the rule above for networks whose basic rates are not the
mandatory ones is the IEEE 802.11 control response rule, inferred, not
traced.

## Slot time

5 GHz: always short ([chanset.md](chanset.md) "Band init sequence"). 2.4
GHz: long (`0x684` = `0x0212`, shared memory byte `0x10` = 20) until the
network announces short slot time, then short (`0x0207`, 9); wl writes
both with the MAC suspended, whenever the network's setting changes.

## Transmit cores

The microcode takes the RF cores a frame is sent on from five 16-bit
shared-memory words at bytes `0x5d4`, `0x5d6`, `0x5d8`, `0x5da`, `0x5dc`:
one per rate group, CCK, OFDM, HT/VHT one stream, two streams, three
streams. Bits 0–3 are the core mask; on the AC-PHY wl leaves the upper
byte 0 (it fills it only for the older HT-PHY).

The initial values (`initvals42.bin`) are `0x0001`, `0x0207`, `0x0207`,
`0x0307`, `0x0007`: CCK on core 0 only, the other groups with upper bytes
that wl never uses on this PHY. wl rewrites all five at every channel set
(and when its transmit-core settings change); on this board with three
transmit chains it writes `0x0007` for every group on both bands (trace,
2.4 and 5 GHz). On boards with subsystem vendor Apple (`0x106b`) and chip
4360 it also writes `0x5de`, observed `0x0000`.

The open driver keeps the initial values for now. It sends its own data
frames on core 0 only with transmit power controlled for that core;
writing `0x0007` for every group (so that the frames the microcode
builds itself, such as RTS, acknowledgements and block acknowledgements,
go out on all three cores) cut the upload on both bands from about 100
to 17 Mbit/s on hardware (2026-12-13). The table becomes usable together
with transmission on all cores.

## EDCA parameters

Per transmit queue *q* (FIFO 0…3 = BK, BE, VI, VO; WMM access category
ACI 0…3 = BE, BK, VI, VO maps to *q* = 1, 0, 2, 3) the microcode reads a
block of 16 words in shared memory at byte (*q* + `0x12`) · `0x20`
(`0x240`, `0x260`, `0x280`, `0x2a0`). wl writes it from the network's WMM
parameter record (with the MAC suspended):

| Word | Content |
|---|---|
| 0 | TXOP limit in µs (record value in units of 32 µs, shifted left by 5) |
| 1 | CWmin = 2^ECWmin − 1 |
| 2 | CWmax = 2^ECWmax − 1 |
| 3 | current contention window = CWmin |
| 4 | AIFSN (wl adds 1 for VI when its TXOP limit is 0) |
| 5 | initial backoff: random value (16-bit register `0x65a`) & CWmin |
| 6 | word 4 + word 5 |
| 7 | previous value of word 7 with bit 8 set (inferred: "parameters changed") |
| 8–15 | 0 |

wl skips a queue whose AIFSN is outside 1–15. Observed at join (wl's
station defaults, trace): BE (`0x260`) TXOP 0, CW 15/1023, AIFSN 3; BK
(`0x240`) 0, 15/1023, 7; VI (`0x280`) 3008 µs, 7/15, 2; VO (`0x2a0`)
1504 µs, 3/7, 2; word 7 = `0x0100` in each.

## TX status

MAC interrupt status (`0x128`) bit 29 signals TX status; writing the bit
back clears it (wl: mask `0x12c` written to 0 while handling, as for
receive). Each status is two packages of four words, read in the order
`0x170`, `0x174`, `0x178`, `0x17c`, twice. A package is valid when bit 0
of its first word is set; wl stops when the first word has bit 0 clear or
reads `0xffffffff`.

Package 1:

| Word | Bits | Meaning |
|---|---|---|
| 0 | 0 | valid |
| 0 | 2, 3 | status flags (wl's meaning not determined) |
| 0 | 4–7 | suppression reason (0 = not suppressed) |
| 0 | 8–14 | number of frames (MPDUs) the status covers: 1 for a single frame, more for an aggregate |
| 0 | 15 | a response (acknowledgement or block acknowledgement) was received; wl treats the frame as acknowledged if bits 8–14 are greater than 1 or bit 15 is set |
| 0 | 16–31 | frame ID from TX header `0x0c` |
| 1 | 0–15, 16–23 | further values (wl copies them; bits 0–15 count up per frame, inferred: the sequence number the hardware assigned) |
| 2, 3 | halves | one 16-bit half per rate entry: word 2 bits 0–15 entry 0, bits 16–31 entry 1, word 3 entries 2 and 3. In each half byte 0 = transmissions with that entry, byte 1 = frames that succeeded with it (for an aggregate: MPDUs sent and acknowledged) |

For a header with one rate entry (`0x04` bit 1) the microcode reports an
acknowledged frame as `0x00010001` in word 2: one transmission at entry 0,
and a 1 in the second half that is not a transmission (wl's fixed-rate
frames show the same pattern in the trace; wl's own sum counts it as a
retry). The success byte stays 0. With two entries an acknowledged first
transmission reads `0x00000101`, one retry `0x00000102`.

Package 2: word 0 bit 0 = valid, bits 16–23 RTS transmissions, bits 24–31
CTS responses to them (wl compares the first with its RTS retry limit
when the entry requests RTS); both 0 for frames without protection;
words 1–3 copied by wl.

In wl's trace (5 GHz, 403 statuses) its rate-selected data frames
(A-MPDUs, protected by RTS) report `0x00000101` / `0x01010001` (one RTS,
one CTS, one data transmission); those that fell back report
`0x01010002` / `0x03030001` (three RTS answered by CTS, two data
transmissions at entry 0 unacknowledged, the third at entry 1
acknowledged). Word 3 bits
0–15 are small for frames without acknowledgement (5–6) and larger
(about 0x90–0x230) for acknowledged ones; meaning todo.

Observed (scan, broadcast probe request in FIFO 3, frame ID 3): package 1
`0x00030103 0x00000001 0x00000001 0x00000000`, package 2 `0x00000001 0 0
0x99900006`: one transmission, no acknowledgement expected.

After a status the driver may reclaim the descriptors of that frame; the
TX engine's status 0 gives its current position.

## Transmit power

Without the per-rate power targets (SPROM and regulatory limits, not yet
specified) the open driver transmits with a fixed TX gain, as wl does for
its fixed-index test mode:

1. Disable hardware TX power control: `PHY[0x070]` bits 13–15 = 0
   ([chanset.md](chanset.md) step 5.13).
2. Set the TX gain by index for every core ([chanset.md](chanset.md) "TX
   gain by index") with the chosen index.

Higher indices mean lower gain: in both TX gain tables (2.4 and 5 GHz) the
gain fields and the baseband multiplier fall monotonically towards index
127. With power control on, wl's first transmission on channel 1 (a scan
probe request) uses base index 20 (`PHY[0x644]` = `0x14`; trace). A channel set must keep
power control off in this mode (step 5.15 restores it otherwise).

## Verification

2026-12-11, open driver stage 16 with `tx=1`, broadcast probe requests
(wildcard SSID) injected from a random locally administered address, 20
per step, one core, 6 Mbit/s OFDM on 5 GHz and 1 Mbit/s CCK on 2.4 GHz:

- TX status matches wl's form: package 1 word 0 = `0x00030103` +
  slot << 25 (the frame ID as written), word 1 counts 1, 2, 3, … (inferred:
  the sequence number the hardware assigned), one transmission per frame;
  package 2 word 3 low half `0x0006` as in wl's status.
- Channel 44: two access points answered with probe responses addressed
  to the test address at TX gain index 80 (80 responses to 20 requests;
  access points repeat unacknowledged responses), none at indices 96–127.
- Channel 1: no response at indices 64–127, neither at 1 Mbit/s CCK nor
  at 6 Mbit/s OFDM, although access points are received there at up to
  −48 dBm. TX status is the same as on 5 GHz (one transmission per frame),
  so the frames leave the MAC. Not the cause: transmit core (masks 1, 2,
  4, 7 at index 64), ChipCommon GPIO 0–2 in wl's state (outputs `0xa7`,
  pins 1 and 2 high).
- Channel 1, 1 Mbit/s CCK, stepping the gain index 56, 48, 40, 32, 24:
  first answer at index 24, from one access point received at −87 to
  −85 dBm (9 responses to 20 requests); the stronger access points on the
  channel did not answer. Transmission on 2.4 GHz therefore works; open
  whether those access points ignore CCK probe requests or whether the
  2.4 GHz gain at a given index is much lower than on 5 GHz.
- Same steps at 6 Mbit/s OFDM: again only the distant access point
  answered, at index 24 (2 responses, −88 to −87 dBm). The rate is not
  the reason.
- Receive-only check on channel 1: all three access points there are
  distant (beacons at −79 to −91 dBm, none with a hidden SSID); the
  strong signal seen earlier did not come from an access point. Compared
  with channel 44 (access points at about −57 dBm, first answer at index
  80), the access points on channel 1 are about 28 dB weaker and needed
  56 index steps more, consistent with about 0.5 dB per index step
  (inferred). Transmission on 2.4 GHz works; the 2.4 GHz gain table is
  not unusually weak.

Station session (2026-12-11, 5 GHz, 100 pings, open driver with two rate
entries for data frames): 693 of 700 statuses `0x00000101`, 4
`0x00000102` (one retry each), 3 management frames with one entry
`0x00010001`. With one entry for all frames (previous run) every
acknowledged frame read `0x00010001`.

Fallback (same day, fixed TX gain index 88 to provoke failures, rates
from mac80211's rate control): statuses `0x01010003` … `0x01040003`
(three failed transmissions at entry 0, then one to four at entry 1, the
last acknowledged) for 135 of 503 data frames, e.g. 54/12 Mbit/s: 9
frames, 27 transmissions at 54 and 9 at 12 Mbit/s, all acknowledged.
All data frames were acknowledged; rate control settled at 12–18 Mbit/s.

RTS/CTS (same day, same fixed index 88, RTS threshold 500 bytes, 100
pings of 1200 bytes): protected frames report package 2 `0x01010001`
(49 frames, one RTS and one CTS) and, after fallback, `0x01010003` with
package 2 `0x04040001` (35 frames: four RTS/CTS exchanges, three data
transmissions at entry 0, the fourth at entry 1 acknowledged). The
protection flags work; the fallback threshold stays 3.

HT (same day, 5 GHz, open driver with HT for MCS 0–7, 20 MHz, one
transmit core): the access point accepted the station as HT; both
directions ran at MCS 7 (65 Mbit/s). Of 805 frames sent at HT rates 801
were acknowledged at the first transmission (`0x00000101`), 4 after one
retry; 690 received frames had frame format 2 (HT). 100 pings: 0% loss,
1.3 ms average.
