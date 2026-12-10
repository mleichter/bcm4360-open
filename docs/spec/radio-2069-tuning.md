# Tuning the 2069 radio

The BCM4360 pairs the AC-PHY with a radio identified as 2069. Several radio
revisions exist; which one the MacBookPro11,1 carries is **not yet known**.

## Per-channel tuning record

For radio revisions 3 to 8, tuning a channel writes a fixed set of 50 radio
registers. Each channel has a record of 58 16-bit words:

- word 0: channel number
- word 1: centre frequency in MHz
- words 2–51: values for the radio registers below, written in this order
- words 52–57: purpose unknown

| Word | Radio reg | Word | Radio reg | Word | Radio reg | Word | Radio reg |
|---|---|---|---|---|---|---|---|
| 2 | 0x8e0 | 15 | 0x8da | 28 | 0x894 | 41 | 0x11a |
| 3 | 0x8e1 | 16 | 0x8d7 | 29 | 0x895 | 42 | 0x11b |
| 4 | 0x8dd | 17 | 0x885 | 30 | 0x896 | 43 | 0x719 |
| 5 | 0x8dc | 18 | 0x886 | 31 | 0x897 | 44 | 0x630 |
| 6 | 0x8e6 | 19 | 0x887 | 32 | 0x899 | 45 | 0x65c |
| 7 | 0x8e7 | 20 | 0x8d9 | 33 | 0x89a | 46 | 0x662 |
| 8 | 0x8c4 | 21 | 0x8d8 | 34 | 0x89b | 47 | 0x66d |
| 9 | 0x8c5 | 22 | 0x8c9 | 35 | 0x89c | 48 | 0x893 |
| 10 | 0x8e5 | 23 | 0x8ca | 36 | 0x112 | 49 | 0x145 |
| 11 | 0x8eb | 24 | 0x8cc | 37 | 0x629 | 50 | 0x146 |
| 12 | 0x8d6 | 25 | 0x8c7 | 38 | 0x65b | 51 | 0x723 |
| 13 | 0x113 | 26 | 0x8c8 | 39 | 0x65e | | |
| 14 | 0x8db | 27 | 0x892 | 40 | 0x668 | | |

Register numbers with bit `0x800` set address a second register bank (meaning
of the bit to be confirmed in register-access.md).

The per-channel values themselves are **not** part of this specification yet;
see clean-room rule 3.

## Sequence around tuning (outline)

1. Detect band and bandwidth changes; on a bandwidth change, reprogram the MAC
   bandwidth and wait 2 µs.
2. Set PHY reg `0x003` bit 8 according to band (see chanspec.md).
3. Hold the PHY in carrier search.
4. Pulse PHY reg `0x728` bit 8 (set, wait 1 µs, clear) when band or bandwidth
   changed.
5. Write the 50 radio registers from the tuning record.
6. Fine-tune the RF PLL (details todo).
7. Channel-dependent PHY setup, TX power control re-init, RX core setup
   (details todo).
8. Release carrier search.
