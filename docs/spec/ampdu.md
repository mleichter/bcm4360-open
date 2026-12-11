# A-MPDU (aggregation)

Status: draft. Receive side from the proprietary driver's block-ack
receive code; transmit side todo.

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

## Transmit

todo: TX header `0x64`–`0x7b`, statuses covering several MPDUs
([tx.md](tx.md) "TX status": package 1 word 0 bits 8–14).
