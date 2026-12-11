#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Transmit test: inject broadcast probe requests (wildcard SSID) from a
# random locally administered address on a monitor interface and count
# the probe responses addressed to that address. A response proves that
# an access point received the request. Prints counts and the signal
# range only, no addresses or SSIDs.
# Usage (as root): txprobe.py IFACE CHANNEL COUNT
import os, socket, struct, sys, time

iface, ch, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
sa = bytearray(os.urandom(6))
sa[0] = (sa[0] & 0xfc) | 0x02          # locally administered, unicast
sa = bytes(sa)
bc = b'\xff' * 6
if ch <= 14:
    rates = bytes([0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24])
    ies = b'\x00\x00' + b'\x01' + bytes([len(rates)]) + rates + b'\x03\x01' + bytes([ch])
else:
    rates = bytes([0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c])
    ies = b'\x00\x00' + b'\x01' + bytes([len(rates)]) + rates
radiotap = struct.pack('<BBHI', 0, 0, 8, 0)

s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3))
s.bind((iface, 0))
s.settimeout(0.02)
resp = other = 0
responders = set()
sig = []
for i in range(count):
    seq = struct.pack('<H', (i & 0xfff) << 4)
    hdr = struct.pack('<HH', 0x0040, 0) + bc + sa + bc + seq
    s.send(radiotap + hdr + ies)
    end = time.time() + 0.1
    while time.time() < end:
        try:
            p = s.recv(65535)
        except socket.timeout:
            continue
        if len(p) < 8:
            continue
        rtlen, present = struct.unpack_from('<HI', p, 2)
        f = p[rtlen:]
        if len(f) < 24:
            continue
        if f[0] == 0x50 and f[4:10] == sa:
            resp += 1
            responders.add(f[10:16])
            # dBm signal: radiotap bit 5, after TSFT(8), flags(1), rate(1),
            # channel(4), FHSS(2) when present
            off, pr = 8, present
            while pr & 0x80000000:
                pr = struct.unpack_from('<I', p, off)[0]
                off += 4
            for bit, size, align in ((0, 8, 8), (1, 1, 1), (2, 1, 1), (3, 4, 2), (4, 2, 2), (5, 1, 1)):
                if present & (1 << bit):
                    off = (off + align - 1) & ~(align - 1)
                    if bit == 5:
                        sig.append(struct.unpack_from('b', p, off)[0])
                    off += size
        else:
            other += 1
print(f'{count} probe requests sent: {resp} probe responses to us from '
      f'{len(responders)} access point(s)' +
      (f', signal {min(sig)}..{max(sig)} dBm' if sig else '') +
      f'; {other} other frames')
