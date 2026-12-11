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

16-bit reads from the SPROM shadow at BAR0 `0x3800`. The content is
board-specific: board and subsystem IDs, the MAC address and calibration data.
A driver must read and parse it at runtime: revision 11, 234 words, layout
and CRC in [srom.md](srom.md).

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

## Phase 8: buffer memory, MAC settings and DMA (observed)

Runs after the initial values. Register names in this phase are ours unless
noted; shared-memory addresses are given as **byte offsets**, as the
microcode sees them. The control word for shared memory uses the 32-bit word
index (`byte offset >> 2`); bit 1 of the byte offset selects the low
(`0x164`) or high (`0x166`) half.

### 8a. TX buffer memory (D11 revision ≥ 40)

1. Read `0x15c` (hardware capabilities; `0xb0518c05` here). Buffer size in
   units = `(value >> 1) & 0xffc` (`0x600` here).
2. `0x542` = buffer size; `0x540` = `0x0005`; poll `0x540` until bit 0 clears
   (10 µs steps, at most about 200 µs).
3. Configure seven FIFOs, FIFO 7 first, then FIFOs 0–5. Per FIFO *f*, in this
   order:

   | Register | FIFO 7 | FIFOs 0–5 |
   |---|---|---|
   | `0x54a` | `0x002a` | buffer size − `0x2a` (`0x05d6`) |
   | `0x54c` | `0x002a` | `0x0020` |
   | `0x520` | `0x002a` | `0x000b` |
   | `0x54e` | `0x262a` | `0x1216` |
   | `0x550` | `0x740c` | `0x740c` |
   | `0x548` | `0x0010 \| f` (commit) | `0x0010 \| f` |

   The `0x2a`, `0x0b` and `0x0020` values are specific to D11 revision 42;
   `0x54e` = `((y − 4) << 8) \| y`, with *y* = `0x2a` for FIFO 7 and
   2 × the `0x520` value for the others.
4. Then 42 entries *i* = 0…41: `0x534` = *i*, `0x536` = min(*i* + 2, 41),
   `0x532` = min(*i* + 2, 41) + 1 − *i*, `0x530` = `0x8007 \| (i << 4)`; wait
   until bit 15 of `0x530` clears. (The proprietary driver waits for the whole
   register to read `0`, which never happens because the low bits stay set; it
   therefore always waits its full 200 µs timeout. Polling bit 15 is enough.)

### 8b. MAC settings

1. Shared memory byte `0x80` = `0x0008`, byte `0x5c` = `0x000a`.
2. `0x100` = `0x01000000` (receive interrupt after every frame; inferred).
3. MAC control: set `0x40000000` and `0x00020000`, clear `0x00040000` →
   `0x44020402`. The proprietary driver applies this to the value it last
   wrote (`0x04020402` from phase 7), not to a read-back: bit 31, which the
   microcode sets on its own, is therefore written as 0.
4. `0x188` = `0x80000000`, `0x18c` = `0x02000000`.
5. Interrupt reason: write `0x00004000` (clears that bit).
6. `0x024` = `0x00010000`.
7. D11 wrapper I/O control |= `0x0010` (MAC-PHY clock enable): `0x2145` →
   `0x2155`.
8. `0x6a8` = fast power-up delay in µs (`0x05dc` = 1500 here; derived from
   the PMU, todo).
9. Shared memory: byte `0x16` = D11 revision (`0x002a`); bytes `0xc0`/`0xc2` =
   low/high half of the `0x15c` value.
10. Scratch words 6 and 7 = `7` and `6`: short and long retry limit (wl's
    retry-limit update writes these two words).
11. Shared memory byte `0x44` = `0x0003`, byte `0x46` = `0x0002`: fallback
    thresholds: transmissions at rate entry 0 before the fallback entry
    (3 observed; which frames use 2 is open, [tx.md](tx.md) "Rate entry").
12. `0x688` &= `0x0fff`; `0x69c` = `0x0001`.

### 8c. DMA engines

64-bit descriptor engines, one register block per engine:

| Engine | Control | Ring address low / high | RX pointer |
|---|---|---|---|
| TX FIFO 0 | `0x200` | `0x208` / `0x20c` | |
| TX FIFO 1 | `0x240` | `0x248` / `0x24c` | |
| TX FIFO 2 | `0x280` | `0x288` / `0x28c` | |
| TX FIFO 3 | `0x2c0` | `0x2c8` / `0x2cc` | |
| RX FIFO 0 | `0x220` | `0x228` / `0x22c` | `0x224` |

- TX, per engine: control = `0x03780040`; ring address low = bus address of
  the descriptor ring; ring address high = `0x80000000`; control =
  `0x03780841` (enable).
- RX: ring address low/high as above; control = `0x036c0851` (enable);
  RX pointer = ring address low + `0x1000` (end of the posted descriptors:
  256 descriptors of 16 bytes).
- Rings are aligned to at least 8 KiB (observed addresses).
- Bit 31 of the high address word: inferred PCIe address-space flag. Bit
  meanings of the control words: todo (raw values are sufficient to start).

### 8d. Clock and remaining shared memory (partly todo)

1. Read shared memory byte `0x92` (`0x0acc`: base of a Bluetooth-coexistence
   parameter block; on this board no parameters are written) and write
   bytes `0x78c`/`0x78e`/`0x790` = the device's own MAC address as three
   16-bit words, first octet in the low byte of the first word (for
   `00:11:22:33:44:55`: `0x1100`, `0x3322`, `0x5544`). Read byte `0x8e`.
2. Read PMU PLL control registers 2 and 3 (through `0x660`/`0x664`) and
   program `0x62e` = `0x614b`, `0x630` = `0x0006` (MAC clock fraction;
   formula todo, values observed here).
3. Host flags of the 2.4 GHz band: shared memory bytes `0x5e` = `0x0110`,
   `0x60`/`0x62` = `0x0000`/`0x1140`, `0x78` = `0x0000`, `0xd4` = `0x0081`
   ([chanset.md](chanset.md#host-flags)).

Then the band-specific initial values are written (firmware.md), followed by
phase 9.

## Phase 9: radio power-up and RC calibration (observed)

Runs after the band-specific initial values. Radio registers are those of the
2069 radio revision 4 (`radio[0]` = `0x0004`, `radio[1]` = `0x2069`). Per-core
radio registers repeat every `0x200` (core *c* at `r | c << 9`); "per core"
below means cores 0–2. `|=` and `&=` are read-modify-write.

### 9a. Preamble (meaning todo)

1. Shared memory byte `0xa0` = `0x1001`.
2. `0x3e6` = `0x0000`.
3. BAR0 offset `0x3144` (ChipCommon window, register `0x144`), bracketed
   by writing `0x0` and then `0x40000000` to `0x3140`: first `0x1000`, then,
   in a second bracket, `0x1200`.

### 9b. Power-up sequence

1. Save `PHY[0x728]` (*o*) and `PHY[0x408]` (*c* = value `& 0xfc38`).
2. `PHY[0x415]` = 0, `PHY[0x40e]` = 0, `PHY[0x40c]` = `0x2000`,
   `PHY[0x408]` = *c*, `PHY[0x417]` = 0, `PHY[0x416]` = `0x000d`,
   `PHY[0x728]` = *o* `& 0x7e7f`, `PHY[0x720]` |= `0x0180`.
3. Reset pulse: `PHY[0x408]` = *c*, then *c* `| 1`, wait 1 µs, then *c*.
4. Power-up defaults for radio revision 4, written in this order (24
   writes; the trace shows a posted-write flush read before `0x885`, which
   is not part of the sequence):

   | # | Register | Value |
   |---|---|---|
   | 1 | `0x63a` | `0x0000` |
   | 2 | `0x63d` | `0x000f` |
   | 3 | `0x645` | `0x3000` |
   | 4 | `0x646` | `0x0303` |
   | 5 | `0x647` | `0x36e2` |
   | 6 | `0x649` | `0x6000` |
   | 7 | `0x64a` | `0x0003` |
   | 8 | `0x65e` | `0x0ff4` |
   | 9 | `0x666` | `0x0b2d` |
   | 10 | `0x667` | `0x03ff` |
   | 11 | `0x115` | `0x3337` |
   | 12 | `0x117` | `0x1337` |
   | 13 | `0x718` | `0x7777` |
   | 14 | `0x71c` | `0x1000` |
   | 15 | `0x726` | `0x0100` |
   | 16 | `0x727` | `0x0002` |
   | 17 | `0x761` | `0x0100` |
   | 18 | `0x407` | `0x8382` |
   | 19 | `0x55e` | `0x0020` |
   | 20 | `0x885` | `0x0700` |
   | 21 | `0x8e9` | `0x01ce` |
   | 22 | `0x8ea` | `0x00ff` |
   | 23 | `0x8ec` | `0x06ff` |
   | 24 | `0x972` | `0x0600` |

5. If *boardflags* bit 1 is set ([srom.md](srom.md)): `radio[0x8ea]` |= `0x0100`.
   Not set on the MacBookPro11,1.
6. `radio[0x96b]` |= `0x0800`, `|= 0x4000`; `radio[0x96c]` |= `0x0800`;
   `radio[0x96b]` |= `0x8000`, `|= 0x1000`, `|= 0x0004`
   (→ `0xd804`).
7. `radio[0x407]` |= `0x0002`; `radio[0x55e]` |= `0x0010`.
8. Per core: `radio[0x126]` bits 8–9 = 1; `radio[0x127]` bits 0–1 = 2;
   `radio[0x06f]` &= ~`0x0007` (three single-bit clears: `0x4`, `0x1`, `0x2`);
   `radio[0x065]` &= ~`0x0001`.
9. `radio[0x40c]` &= ~`0x0010`; `PHY[0x408]` = *c* `| 6`; wait 100 µs;
   `radio[0x40c]` |= `0x0010`.
10. `PHY[0x417]` = `0x000d`; `PHY[0x408]` = *c* `| 2`; `PHY[0x728]` = *o*
    `| 0x0180`; wait 100 µs; `PHY[0x417]` = `0x0004`; `PHY[0x728]` = *o*
    `& 0xfeff`.
11. `PHY[0x16b]` &= ~`0x0400`; wait 3 µs; `PHY[0x175]` = 0; wait 3 µs.

### 9c. Radio regulator start (meaning inferred)

1. `radio[0x8ea]` |= `0x0040`, `|= 0x0080`; `radio[0x8ed]` &= ~`0x0600`,
   `&= ~0x1800`.
2. `radio[0x548]` |= `0x0001`; `radio[0x549]` … `radio[0x54c]` = 0.
3. `radio[0x40b]` &= ~1; wait 1 µs; `radio[0x40b]` |= 1.
4. Poll `radio[0x40b]` bit 3 every 10 µs, at most 100 times (observed:
   `0x0189` on the first read).
5. `radio[0x548]` &= ~1; `radio[0x8ea]` &= ~`0x0040`, `&= ~0x0080`;
   `radio[0x40b]` &= ~1.

### 9d. RC calibration (three passes)

Before the passes: `radio[0x8ea]` |= `0x0080`; `radio[0x8ed]` bits 9–10 = 2.

| Pass | `radio[0x410]` bit 12 | `radio[0x410]` bits 3–4 | `radio[0x411]` bits 8–15 | `radio[0x412]` |
|---|---|---|---|---|
| 0 | 1 | 0 | `0x1c` | `0x014a` |
| 1 | 0 | 2 | `0x70` | `0x0101` |
| 2 | 0 | 1 | `0x40` | `0x011a` |

Each pass:

1. Set the fields in the table. Pass 2 only: per core `radio[0x11d]` &=
   ~`0x0004`, `radio[0x171]` |= `0x2000`.
2. `radio[0x410]` &= ~1; wait 1 µs; `radio[0x410]` |= 1; wait 35 µs;
   `radio[0x411]` |= 1.
3. Poll `radio[0x413]` bit 4 every 100 µs, at most 100 times (observed: done
   after five reads).
4. `radio[0x411]` &= ~1.
5. Result, if done:
   - pass 0: (`radio[0x415]` − `radio[0x414]`) × `0xc1` >> 8, kept in
     software (observed `0xb86` − `0xaac` → 164; use todo);
   - pass 1: *r* = `radio[0x416]` & `0x1f` (observed 10); per core
     `radio[0x126]` bits 0–4 = *r* and `radio[0x043]` bits 0–4 = *r*;
   - pass 2: (`radio[0x416]` >> 5) & `0x1f` kept in software (observed 15);
     per core `radio[0x171]` &= ~`0x2000`.
6. `radio[0x410]` &= ~1.

After the passes: `radio[0x8ea]` &= ~`0x0080`.

The constant `0xc1` and the table above are for radio revision 4; for other
revisions the proprietary driver uses `0xa0`, or `0x9e` with a 37.4 MHz
crystal and different `0x412` values (`0x22d`, `0x0f0`, `0x10a`).

### 9e. Radio power-down

The radio-off path of the same function, used before a reset or on unload:

1. `PHY[B|0x73e]` = `0x1c00`, `PHY[B|0x739]` = 0, `PHY[B|0x73a]` = 0,
   `PHY[B|0x725]` = `0x1fff`, `PHY[B|0x729]` = 0, `PHY[B|0x721]` = `0xffff`,
   `PHY[B|0x728]` = 0, `PHY[B|0x720]` = `0x03ff` (`B` = broadcast bit
   `0x1000`, see [phy-init.md](phy-init.md)).
2. `PHY[0x408]` &= ~`0x0002`; `PHY[0x417]` = 0; `PHY[0x416]` = `0x0001`.

The trace shows this exact sequence during attach, before phase 7.

### 9f. End

The trace continues with `PHY[0x1b0]` |= `0x8000` and PMU regulator control
register 0 bits 20–24 = 2, which are steps 1–2 of the AC-PHY initialisation
([phy-init.md](phy-init.md)).

## Open points

- Which core each window access targets (config-space writes are not traced;
  needs static analysis or a config-space trace).
- PMU and PLL values and their meaning.
- SPROM layout.
- MAC control and interrupt bits.
