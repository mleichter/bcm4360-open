# Register access

PHY and radio registers are not memory-mapped directly. They are reached
through an address/data pair in the MMIO space of the 802.11 MAC core ("D11
core"). All offsets below are relative to the D11 core's register window.

Which backplane address the D11 core has, and how BAR0 is pointed at it, is
standard BCMA enumeration (see the kernel's `bcma` driver) and still has to be
confirmed on the BCM4360.

## PHY registers

| Offset | Width | Name (ours) |
|---|---|---|
| `0x3fc` | 16/32 | PHY address |
| `0x3fe` | 16 | PHY data |

- **Write:** one 32-bit write to `0x3fc` with `(value << 16) | reg`. Address and
  data land in one bus cycle.
- **Read:** 16-bit write of `reg` to `0x3fc`, then 16-bit read from `0x3fe`.
- **Modify (mask, value):** select `reg` via `0x3fc`, read `0x3fe`, write back
  `(old & ~mask) | (value & mask)` to `0x3fe`.

## Radio registers

Two register pairs exist; the choice depends on the D11 core revision:

| D11 core revision | Address | Data |
|---|---|---|
| < 24 (0x18), or exactly 27 (0x1b) | `0x3f6` | `0x3fa` |
| all others | `0x3d8` | `0x3da` |

Revision 22 (0x16) is an exception that uses the second pair unless the PHY
is of an older type; irrelevant for the BCM4360.

The BCM4360's D11 core revision is 42, so the `0x3d8`/`0x3da` pair applies
(confirmed on hardware).

## PHY version register

D11 offset `0x3e0` (16 bit, read-only) returns the PHY version, the same value
as `PHY[0x000]`: bits 12–15 analog revision, bits 8–11 PHY type (11 = AC-PHY),
bits 0–7 PHY revision.

- **Write:** 16-bit write of `reg` to the address register, then 16-bit write
  of the value to the data register.
- **Read:** 16-bit write of `reg` to the address register, then 16-bit read
  from the data register. On the AC-PHY no read flag is ORed into `reg` (older
  PHY types set bits `0x40`, `0x80`, `0x100` or `0x200` for reads).
- **Modify (mask, value):** read, then write `(old & ~mask) | (value & mask)`.

## Posted-write flushing (PCI only)

On PCI the driver counts consecutive register writes. When the count reaches a
configurable limit, it performs a dummy read to flush posted writes, then
resets the counter. Any register read also resets the counter.

- before a PHY write: dummy 16-bit read of offset `0x3e0`
- before a radio write: dummy 32-bit read of offset `0x120`

The limit value is still unknown; flushing after every write is a safe start.

## PHY tables

PHY tables are written through PHY registers:

| PHY reg | Purpose |
|---|---|
| `0x00d` | table ID |
| `0x00e` | start offset (entry index; advances automatically) |
| `0x00f` | data, low 16 bits |
| `0x010` | data, high 16 bits (32-bit entries) |
| `0x011` | data port for entries wider than 32 bits |

Write sequence: `PHY[0x00d]` = table ID, `PHY[0x00e]` = start offset, then per
entry:

| Entry width | Writes |
|---|---|
| 8 or 16 bit | `PHY[0x00f]` = value |
| 32 bit | `PHY[0x010]` = bits 16–31, then `PHY[0x00f]` = bits 0–15 |
| 48 bit | `PHY[0x011]` = word 0, then words 1 and 2 as plain 16-bit writes to the PHY data register (`0x3fe`), which still points at `0x011` |
| 60/64 bit | like 48 bit with four 16-bit words, low word first (order of the first word assumed, to be confirmed) |

Read sequence: `PHY[0x00d]` = table ID, `PHY[0x00e]` = offset, then read
`PHY[0x00f]` (16-bit entries; observed in the trace). Reads of wider entries:
todo.

The table ID and entry width come from the table definition; IDs used so far:
table 3 (32-bit, one entry per core) during channel set.
