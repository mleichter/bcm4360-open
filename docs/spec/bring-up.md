# Bring-up: from PCI probe to PHY init

Order of operations the proprietary driver performs when it loads, as
observed with mmiotrace on a MacBookPro11,1 (see [hardware.md](hardware.md)).
This is an outline: each phase still needs its own detailed section.

Certainty: **observed** = seen in the trace with values; **inferred** = meaning
derived from register layout conventions shared with the open `bcma`/`b43`
drivers, still to be checked. "Observed" refers to the accesses and values;
register names follow `bcma`/`b43` conventions unless stated otherwise.

## BAR0 layout (inferred)

| BAR0 offset | Content |
|---|---|
| `0x0000–0x0fff` | Window onto one core's registers, selected through PCI config space (not visible in mmiotrace) |
| `0x1000–0x1fff` | The same core's wrapper (agent) registers |
| `0x2000–0x2fff` | PCIe Gen2 core registers |
| `0x3000–0x3fff` | ChipCommon registers (fixed); SPROM shadow at `0x3800` |

## Phase 1: chip identification (observed)

1. With the core window at the backplane base (`0x18000000`), read
   ChipCommon offset `0x000`: `0x15034360` (chip `0x4360`, revision 3).
2. Read ChipCommon offset `0x0fc`: address of the enumeration ROM
   (`0x1810a000`).
3. Walk the enumeration ROM (standard BCMA format) to find cores and their
   register and wrapper addresses.

## Phase 2: ChipCommon and PMU capabilities (observed)

Reads of ChipCommon `0x02c` (chip status), `0x004` (capabilities,
`0x58680001`), `0x0ac` (extended capabilities, `0x3`) and PMU capabilities
`0x604` (`0x10a22b11`).

## Phase 3: SPROM (observed)

128 16-bit reads from BAR0 `0x3800–0x38fe` (256 bytes). The content is
board-specific: board and subsystem IDs, the MAC address and calibration data.
A driver must read and parse it at runtime. The layout (SPROM revision) is
todo.

## Phase 4: PMU, PLL and clocks (observed, meaning todo)

- PMU resource table: select via `0x620`, write timer via `0x628`.
- PLL control: two writes through the indirect pair `0x660`/`0x664`.
- Max resource mask `0x61c` = `0x1ff`.
- Clock control/status registers (`0x1e0` of a core) are polled and the
  force-HT bit (bit 1) is set where the core needs the fast clock.

Exact values belong to a PMU section (todo).

## Phase 5: core resets (observed)

Standard wrapper sequence, repeated for several cores. Wrapper offsets are
relative to BAR0 `0x1000`:

| Offset | Register |
|---|---|
| `0x408` | I/O control (core flags in bits 2+, bit 0 clock enable, bit 1 force gated clock) |
| `0x500` | I/O status |
| `0x800` | reset control (bit 0 = in reset) |
| `0x804` | reset status |

Enable sequence: I/O control = flags | `0x3`, reset control = 1, reset
control = 0, I/O control = flags | `0x1`. For the D11 core the flags are `0x4`
(written as `0x7`, then `0x5`); inferred meaning: PHY clock enable. A second
core uses flags `0x20` (`0x23`, then `0x21`).

After a D11 reset the driver sets bit 1 (force HT) in the core's clock
control/status register `0x1e0`.

## Phase 6: PHY and radio identification (observed)

Read the PHY version (`0x3e0` → `0xcb01`) and `radio[0x000]`/`radio[0x001]`
(revision 4, ID `0x2069`). A first set of PHY register defaults is written
here (`PHY[0x173e]`, `0x1720`, … and `PHY[0x408]`); details todo.

## Phase 7: microcode upload and start (observed)

D11 registers (names as in `b43`):

| D11 offset | Register |
|---|---|
| `0x120` | MAC control (MACCTL) |
| `0x128` | interrupt reason |
| `0x12c` | interrupt mask |
| `0x130` / `0x134` | template RAM address / data |
| `0x160` | shared-memory control: `(routing << 16) \| offset` |
| `0x164` / `0x166` | shared-memory data (low / high 16 bit) |

Shared-memory routing values: `0` microcode, `1` shared, `2` scratch,
`3` hardware, `4` receive address match table; plus `0x100` auto-increment
on write and `0x200` auto-increment on read.

MAC control bits used here: `0x00000002` PSM run, `0x00000004` PSM jump to 0,
`0x00000400` IHR enabled, `0x00020000` infrastructure mode, `0x04000000`
awake, `0x40000000` discard power-management queue.

D11 wrapper I/O control bits (core flags): `0x0004` PHY clock enable,
`0x0008` PHY reset, `0x0010` MAC-PHY clock control enable, `0x00c0` PHY
bandwidth (`0x40` = 20 MHz), `0x0300` DAC mode, `0x2000` G-mode (2.4 GHz).

### Sequence

The proprietary driver resets the D11 core several times before the upload;
the last pass before the upload is:

1. Core enable: I/O control = `0x007`, reset control = 1, reset control = 0,
   I/O control = `0x005`.
2. I/O control = `0x105`, `0x101`, `0x105` (DAC mode 1; PHY clock off and on).
3. MAC control = `0x04000400` (awake, IHR).
4. Clock control/status `0x1e0` |= force HT.
5. PHY reset pulse through I/O control: `0x14f` (clock, force gated clock,
   PHY clock, PHY reset, 20 MHz, DAC 1), then `0x141`, then `0x145`.
6. 16-bit write of `0` to D11 offset `0x3e6` (meaning todo); interrupt mask
   = 0.
7. I/O control = `0x2145` (adds G-mode).
8. MAC control = `0x04000404` (awake, IHR, PSM jump to 0).
9. Shared-memory control = `0x03000000` (microcode, auto-increment), then
   the microcode image as 32-bit words to `0x164`.
10. Interrupt reason = `0xffffffff`; MAC control = `0x04020402` (awake,
    infrastructure, IHR, PSM run).
11. Poll interrupt reason until bit 0 (MAC suspended) is set. Observed after
    about 150 µs.

Steps 1–8 take about 0.3 ms in total; consecutive writes are about 10 µs
apart. The driver also writes ChipCommon and PMU registers in between
(ChipCommon `0x130`–`0x14c`, `0x1c4`–`0x1dc`, `0x1e0`, PMU regulator control
`0x658`/`0x65c`). They are not required for the microcode to start (tested
with the open driver, see hardware.md); whether later phases need them is
todo.

### After the start

1. Clear the receive address match table: for each word *n* = 0…127,
   shared-memory control = `(4 << 16) | n`, then write `0` to `0x164`.
2. (Read scratch word 9; `0x5778` here. Not needed, meaning todo.)
3. Write the initial-values image (firmware.md), all 610 entries in order.

Everything else in this stretch of the trace comes from the initial-values
image itself: 416 of its entries are shared-memory writes through
`0x160`/`0x164`/`0x166` (MAC parameters), and its `0x130`/`0x134` entries
fill the template RAM. A driver adds nothing of its own here.

The band-specific initial values are written later, after phase 8.

## Phase 8: MAC configuration and DMA (observed)

- MAC control = `0x44020402`; interrupt masks and timers.
- Wrapper I/O control of the D11 core changes from `0x2145` to `0x2155`.
- Shared-memory writes of MAC parameters (routing `0x1` and `0x2`).
- DMA engines (64-bit descriptors), one block of `0x40` bytes per FIFO from
  D11 offset `0x200`: TX FIFO *n* at `0x200 + 0x40·n` (n = 0…3) with control
  at +0, ring address low at +8, ring address high at +0xc; RX at +0x20 of
  the first block. Sequence per engine: control = `0x03780040`, address low =
  ring bus address, address high = `0x80000000`, control |= `0x801`
  (enable). Bit 31 of the high address word: inferred PCIe address
  translation flag.

## Phase 9: radio power-up (observed, details todo)

- PHY: clear a set of RF overrides (`PHY[0x415]`, `0x728`, …), `PHY[0x720]`
  = `0x03ff`.
- Radio: 19 writes of power-up defaults starting at `radio[0x63a]`, then a
  step sequence on `radio[0x96b]` (`0x0800`, `0x4800`, `0xc800`, `0xd800`,
  `0xd804`) and per-core register groups at `0x0xx`, `0x2xx`, `0x4xx`.

Then the AC-PHY initialisation runs ([phy-init.md](phy-init.md)).

## Open points

- Which core each window access targets (config-space writes are not traced;
  needs static analysis or a config-space trace).
- PMU and PLL values and their meaning.
- SPROM layout.
- MAC control and interrupt bits.
- What the repeated reads of D11 `0x530` after the initial values do
  (44 groups of 22 reads with an index advancing by `0x10`).
