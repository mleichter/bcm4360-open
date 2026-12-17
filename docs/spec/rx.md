# Receive path

Status: derived from the reference driver's behaviour and its register
accesses during reception. Verified on hardware (2026-12-11, polling, 2 s
per channel, promiscuous): channel 1 22 frames, channel 44 115 frames,
channel 104 210 frames, every FCS valid, the RX header's chanspec equal to
the tuned channel. Interrupt-driven reception through mac80211 (monitor
interface, channels 1 and 44, 5 s each): 68 and 155 frames, none with a
bad FCS. Register offsets are
D11 core registers unless noted. The RX DMA engine and its ring are set up
in bring-up phase 8c ([bring-up.md](bring-up.md)).

## RX DMA engine

Registers of RX FIFO 0:

| Offset | Name (ours) | Use |
|---|---|---|
| `0x220` | control | see below |
| `0x224` | pointer | low 32 address bits of the first descriptor *not* handed to the hardware |
| `0x228` / `0x22c` | ring address low / high | bring-up phase 8c |
| `0x230` | status 0 | bits 0–12: low address bits of the descriptor the hardware fills next; bits 28–31: engine state (`1` = active) |

Control word (wl writes `0x036c0851`):

| Bits | Meaning |
|---|---|
| 0 | enable |
| 1–7 | RX offset in bytes (`40`): where the received data starts in each buffer, after the RX header (below) |
| 10 | continue a frame in the next buffer when it does not fit (wl: 0) |
| 11 | descriptor parity check disabled (wl: 1) |
| 16–17 | address extension (kept as read) |
| 18–25 | burst length and prefetch settings (wl's value used as a whole) |

### Descriptors

The ring is an array of 16-byte descriptors (little-endian 32-bit words),
aligned to 8 KiB:

| Word | RX use |
|---|---|
| 0 | flags: bit 28 = end of table (set in the last descriptor of the ring; the hardware continues at the first one) |
| 1 | bits 0–14: buffer size in bytes; bits 16–17: address extension (0); bit 18: parity (only with parity checking enabled) |
| 2 | buffer bus address, low 32 bits |
| 3 | buffer bus address, high word: `0x80000000` (as for the ring, phase 8c) |

Posting: write descriptors for free buffers in ring order, then set the
pointer register to the address of the descriptor after the last one
posted. The ring is empty when pointer and the status position are equal,
so at most ring size − 1 buffers are posted at a time (wl: 256 of 512).
wl zeroes the first 4 bytes of each buffer before posting it.

Completion: the hardware fills buffers in ring order. All descriptors from
the driver's read position up to (excluding) the one given by status 0
hold received data. After processing, a buffer is posted again.

### Buffer contents

| Offset | Content |
|---|---|
| `0x00` | 16-bit length *n*: the number of bytes after the RX offset |
| `0x00`–`0x17` | RX header written by the hardware (below) |
| `0x18`–`0x27` | not written by the hardware (rest of the 40-byte RX offset; wl keeps its own data there) |
| 40 | received data: 2 pad bytes if RX status 1 bit 2 is set, then the 6-byte PLCP header, then the 802.11 frame including its 4-byte FCS |

The 802.11 frame is *n* − pad − 6 bytes long. The data occupies RX
offset + *n* bytes; if that exceeds the buffer size,
the frame continues in the following buffers (wl discards such frames
unless control bit 10 is set).

## RX header

16-bit little-endian fields at byte offsets from the buffer start
(D11 revision 42; names are descriptive):

| Offset | Field | Use |
|---|---|---|
| `0x00` | length | see above |
| `0x04` | PHY RX status 0 | bits 0–1: frame type; wl discards frames with bit 4, 8 or 9 set |
| `0x06`–`0x0e` | PHY RX status 1–5 | PHY-specific, todo; bytes `0x09`–`0x0b`: signal per receive core in dBm (signed; see "Rate and signal") |
| `0x10` | RX status 1 | bit 0: frame discarded by wl (bad FCS); bit 2: 2 pad bytes precede the frame |
| `0x12` | RX status 2 | bit 0: part of an A-MSDU; bits 1–2: its position |
| `0x14` | receive time | low 16 bits of the TSF timer ([station.md](station.md) "Beacon timing") when the frame was received (measured: a beacon's timestamp minus this field is −20 to 92 µs once the TSF is adopted) |
| `0x16` | chanspec | channel the frame was received on ([chanspec.md](chanspec.md)) |
| `0x18`–`0x1b` | — | not written by the hardware; wl stores its own receive timestamp here |

## MAC control bits for reception

MAC control register `0x120`, bits used by wl around reception:

| Bit(s) | Meaning |
|---|---|
| `0x00000001` | MAC enabled (receive and transmit) |
| `0x00020000` | infrastructure mode (cleared for IBSS) |
| `0x00040000` | access-point mode |
| `0x00100000` | accept beacons of all networks (set while scanning) |
| `0x00400000` | keep control frames |
| `0x01000000` | promiscuous: accept frames for any address |
| `0x04000000` | keep the microcode awake |
| `0x10000000` | set while the TSF and TBTT registers are written ([station.md](station.md) "Beacon timing") |

wl's running value is `0x44020403`; in monitor mode it sets `0x01400000`.

To enable the MAC: set bit 0, then write 1 to the MAC interrupt status
`0x128` (acknowledging "MAC suspended") and read it back.

## Host interrupt routing

The device raises the legacy PCI interrupt (INTx; wl uses it, not MSI).
The PCIe Gen2 core forwards a backplane core's interrupt when that core's
bit is set in PCI configuration register `0x94`: bit 8 + *core index*
(index in enumeration order, bring-up phase 2). wl sets it while bringing
the interface up; for the D11 core (index 1 here) that is bit 9. Verified:
after wl is unloaded the register still reads `0x00000200`, and with the
bit set the driver receives by interrupt.

## Receive interrupt

MAC interrupt status `0x128` bit 15 signals a DMA interrupt. The FIFO-0
interrupt status at `0x20` then has bit 16 set for received data; writing
the bit back clears it. wl then reads status 0 and processes the filled
buffers. A polling driver can read status 0 directly.

Masks: FIFO-0 interrupt mask `0x24` = `0x00010000` (set in bring-up);
MAC interrupt mask `0x12c` (wl's running value `0xb0e7a860`, which
includes bit 15). wl's handler writes 0 to the MAC mask, handles the
causes, and writes the mask back.

## Rate and signal

PHY RX status 0 (RX header `0x04`) bits 0–1 give the frame format: 0 CCK,
1 OFDM, 2 HT, 3 VHT (wl's receive rate computation). The 6-byte PLCP
header in front of the frame is then (IEEE 802.11):

- CCK: first byte = rate in units of 100 kbit/s.
- OFDM: bits 0–3 of the first byte = rate code of the SIGNAL field.
- HT: the HT-SIG fields: byte 0 bits 0–6 = MCS, bit 7 = 40 MHz; byte 3
  bit 7 = short guard interval, bit 6 = LDPC, bits 4–5 = STBC.
- VHT: the VHT-SIG-A fields (todo).

Observed on hardware (open driver, 2.4 and 5 GHz): only the first subframe
of a received A-MPDU carries the HT-SIG; the later subframes have the
PLCP bytes zeroed (format bits still say HT). A real HT-SIG never has a zero
length field, so a frame whose PLCP bytes 0–2 are all zero takes the rate
of the last HT-SIG seen.

RX header bytes `0x09`–`0x0b`: one signed value per receive core in dBm;
the strongest is used as the frame's signal level. Checked against wl: for
two networks on channel 44 wl reports −51 dBm, the open driver measured
−52 to −51 dBm over 5 s.
