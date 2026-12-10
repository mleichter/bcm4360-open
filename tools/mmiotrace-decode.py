#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Decode an mmiotrace log of wl into PHY/radio register operations.

Only BAR0 window 0 (core window) accesses to the D11 PHY/radio ports are
decoded; everything else is printed raw with its BAR0 offset.
"""
import sys

BAR0 = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0xb0600000

def main(path):
    phy_sel = None      # PHY reg selected via 16-bit write to 0x3fc
    rad_sel = None      # radio reg selected via 0x3d8
    for line in open(path):
        p = line.split()
        if not p:
            continue
        if p[0] == 'MARK':
            print('#', ' '.join(p[2:]))
            continue
        if p[0] not in ('R', 'W'):
            continue
        op, width, ts, addr, val = p[0], int(p[1]), p[2], int(p[4], 16), int(p[5], 16)
        off = addr - BAR0
        if off == 0x3fc and op == 'W' and width == 4:
            reg, v = val & 0xffff, val >> 16
            phy_sel = reg
            print(f'{ts} PHY  W {reg:04x} = {v:04x}')
        elif off == 0x3fc and op == 'W' and width == 2:
            phy_sel = val
        elif off == 0x3fe:
            print(f'{ts} PHY  {op} {phy_sel:04x} {"=" if op == "W" else "->"} {val:04x}')
        elif off == 0x3d8 and op == 'W':
            rad_sel = val
        elif off == 0x3da:
            print(f'{ts} RAD  {op} {rad_sel:04x} {"=" if op == "W" else "->"} {val:04x}')
        else:
            print(f'{ts} MMIO {op}{width} {off:05x} {"=" if op == "W" else "->"} {val:x}')

main(sys.argv[1])
