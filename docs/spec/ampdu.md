# A-MPDU (aggregation)

Status: draft. Receive side from the proprietary driver's block-ack
receive code; transmit side from its A-MPDU send and TX status code;
both verified on hardware.

## Receive

wl accepts a block-ack session (ADDBA request from the peer) entirely in
software: it checks the TID (0–7) and its own settings, allocates a
reorder buffer, and answers with an ADDBA response. No register or
shared-memory write is part of accepting a session or of handling a
block-ack request (BAR) from the peer: the microcode sends the block
acknowledgements by itself.

Reordering (wl): frames of a session are held until the sequence number
window is complete; a timer releases waiting frames after 100 ms; a BAR
moves the window start to its starting sequence number.

Parameters wl uses on D11 revision 42 (its defaults):

| Parameter | Value |
|---|---|
| receive window (buffer size answered in ADDBA) | 64 frames |
| maximum A-MPDU length exponent (HT capabilities) | 3 (65535 bytes) |
| minimum MPDU start spacing (HT capabilities) | 5 (4 µs) |

wl writes the peer's address into entry 0 of the receive address match
table (attribute `0x8004`, [station.md](station.md)) just before it
associates. Whether the microcode needs that entry for block
acknowledgements is not determined (inferred as likely: the entry is the
only per-peer state the hardware gets).

### Verification

2026-12-11, 5 GHz, HT MCS 7, 20 MHz, receive sessions accepted (TIDs 0,
1, 2, 5, window 64), 30 s download with control frames kept for counting:
of 65739 received HT data frames 42855 (65 %) carried the same RX header
receive time (`0x14`) as the frame before, i.e. arrived in A-MPDUs
(about three frames each); the access point sent only 9 block-ack
requests: the microcode acknowledges the aggregates by itself. RX status
2 (`0x12`) of these frames had bits 0–7 = `0x06` and varying bits 8–15
(meaning todo). Throughput (about 24 Mbit/s) was limited by the transmit
side (about 1100 frames/s, mostly TCP acknowledgements, queued 10–100 ms),
not by reception.

## Transmit

On this MAC (D11 revision 42) the microcode builds the aggregates itself:
the driver queues the MPDUs of a block-ack session one by one in a TX FIFO,
each with its own descriptor and TX header, marked as A-MPDU members, and
the microcode combines consecutive marked frames of the FIFO. One TX status
then covers the whole aggregate. Host flag word 2 bit 6 (`0x0040`, shared
memory byte `0x62`) selects this mode; it is part of the initial host
flags of both bands ([chanset.md](chanset.md) "Host flags").

### Session

The originator sends ADDBA request and receives the response (window size
*W* = buffer size of the response, at most 64). Nothing is written to the
hardware for a session.

### Marking a frame

Only QoS data frames of a session at an HT (or VHT) rate. Changes to the
frame's TX header ([tx.md](tx.md) "TX header"):

| Offset | Value |
|---|---|
| `0x02` | MAC TX control bit 6 set: A-MPDU member |
| `0x04` | bit 2 clear (wl sets it for frames of a session it does not aggregate) |
| `0x66`, `0x67` | byte each: maximum number of MPDUs in one aggregate (both the same) |
| `0x68` | bits 0–3: MPDU density code (below); bits 4–15: `0x152` (wl's constant; meaning todo, probably a maximum aggregate duration) |
| `0x6a` | byte: *W* − 1 |

Maximum MPDUs per aggregate (wl's defaults for this MAC): 64 for a peer
with three or more spatial streams, 48 with two, 32 otherwise; never more
than *W*. MPDU density: the larger of the peer's minimum MPDU start
spacing (HT capabilities, A-MPDU parameters bits 2–4) and 5 (4 µs).

**Epoch.** Byte 2 bit 1 of the offload header ([tx.md](tx.md) "Offload
header") is the frame's epoch. The microcode puts only frames with the
same epoch into one aggregate. The driver keeps the current epoch per FIFO
and toggles it before queueing a member whose aggregation parameters differ
from the previous member's in that FIFO: other receiver or TID, other rate
encoding, or another first rate (HT: PLCP bytes 0 and 3; VHT: bytes 0–4).

wl protects every aggregate sent at an HT or VHT rate with RTS/CTS
(rate-entry flags, [tx.md](tx.md) "Entry flags").

### Status

The status names the frame ID of the aggregate's first MPDU; package 1
word 0 bits 8–14 give the number *N* of MPDUs it covers, which are the
next *N* frames of that FIFO in queue order. Package 2 words 1 and 2 are a
64-bit acknowledgement bitmap: bit *i* (word 1 bits 0–31, then word 2) is
set when MPDU *i* of the aggregate was acknowledged by the block ack.
Package 1 word 2 counts per rate entry as for single frames, but in MPDUs:
byte 0 MPDUs sent, byte 1 MPDUs acknowledged with that entry.

wl does not queue unacknowledged MPDUs again (unless the status reports
suppression): it frees them and, when the receiver's window would stall,
sends a block-ack request to move it on.

### Verification (transmit)

2026-12-11, 5 GHz, HT MCS 7, 20 MHz, 30 s download (the station's TCP
acknowledgements form the aggregates): session on TID 0 (window 64, at
most 32 MPDUs, density 5). 4557 statuses covered 37406 MPDUs; aggregate
sizes 1 / 2–3 / 4–7 / 8–15 / 16+ MPDUs: 1687 / 153 / 276 / 1059 / 1382;
4546 of the statuses reported a block ack. Compared with sending the same
frames singly, the queue-to-status delay fell from mostly 10–100 ms
(max about 120 ms) to under 10 ms for 70 % of the statuses (max 23 ms), and
the transmit ring no longer overflowed. Throughput rose only slightly
(26.5 Mbit/s), now limited by reception at one stream, 20 MHz.
