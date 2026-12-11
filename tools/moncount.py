#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Count frames on a monitor interface for a few seconds. Prints counts per
# frame type, FCS failures and the signal range only (no addresses).
# Usage (as root): moncount.py IFACE SECONDS
import socket, struct, sys, time

iface, secs = sys.argv[1], float(sys.argv[2])
s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3))
s.bind((iface, 0))
s.settimeout(0.2)
cnt = {}
bad = total = 0
sig = []
end = time.time() + secs
while time.time() < end:
    try:
        p = s.recv(65535)
    except socket.timeout:
        continue
    if len(p) < 8:
        continue
    rtlen = struct.unpack_from('<H', p, 2)[0]
    present = struct.unpack_from('<I', p, 4)[0]
    # walk the radiotap fields we need: flags (bit 1), dBm signal (bit 5)
    off = 8
    pr = present
    while pr & 0x80000000:          # extended present words
        pr = struct.unpack_from('<I', p, off)[0]
        off += 4
    fields = [(0, 8, 8), (1, 1, 1), (2, 1, 1), (3, 4, 2), (4, 2, 2), (5, 1, 1)]
    flags = dbm = None
    for bit, size, align in fields:
        if not present & (1 << bit):
            continue
        off = (off + align - 1) & ~(align - 1)
        if bit == 1:
            flags = p[off]
        if bit == 5:
            dbm = struct.unpack_from('b', p, off)[0]
        off += size
    total += 1
    if flags is not None and flags & 0x40:
        bad += 1
        continue
    if dbm is not None:
        sig.append(dbm)
    if len(p) < rtlen + 2:
        continue
    fc = p[rtlen]
    t = {0: 'mgmt', 1: 'ctrl', 2: 'data', 3: 'ext'}[(fc >> 2) & 3]
    if t == 'mgmt' and fc & 0xf0 == 0x80:
        t = 'beacon'
    cnt[t] = cnt.get(t, 0) + 1
print(f'{iface}: {total} frames in {secs:g} s, FCS failed {bad}, ' +
      ', '.join(f'{k} {v}' for k, v in sorted(cnt.items())) +
      (f'; signal {min(sig)}..{max(sig)} dBm' if sig else '; no signal values'))
