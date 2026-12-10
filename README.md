# bcm4360-open

An open-source Linux driver for the Broadcom BCM4360 802.11ac WLAN chip
(PCI ID `14e4:43a0`), as found in the MacBookPro11,1 and other machines.

**Status: research.** Nothing here can drive the hardware yet. Today, the only
working driver for this chip is Broadcom's proprietary `wl` (broadcom-wl).

## Why

- Neither of the open drivers (`b43`, `brcmsmac`/`brcmfmac`) supports the BCM4360.
  `b43` has a stub for the AC-PHY that is marked BROKEN.
- `wl` is unmaintained, closed, and loses the connection when roaming between
  access points.

## Approach

- A **SoftMAC driver on top of mac80211**, written in C, in the style of `b43`
  and `brcmsmac`.
- **Clean-room process.** The hardware behaviour is documented in `docs/spec/`
  in our own words: registers, values, sequences. The driver is written from
  that specification only. No code, decompiler output or binary data from
  Broadcom's driver enters this repository. See [docs/clean-room.md](docs/clean-room.md).

## Layout

| Path | Content |
|---|---|
| `docs/spec/` | Hardware specification (the only input for driver code) |
| `docs/clean-room.md` | Rules for contributions |
| `driver/` | Kernel module (out-of-tree for now) |
| `tools/` | Firmware extractor, mmiotrace decoder |

## Firmware

The chip needs Broadcom's microcode, which cannot be distributed here. Extract
it from your own copy of the `wl` driver:

```sh
tools/bcm4360-fwcutter.py -o firmware
sudo install -Dm644 -t /lib/firmware/bcm4360-open firmware/*.bin
```

See [docs/spec/firmware.md](docs/spec/firmware.md).

## Building

```sh
make -C driver
```

The module is a bring-up tool, not a usable driver yet: it cannot connect to
a network. Its `stage` parameter selects how far it takes the hardware
(see the comment at the top of `driver/main.c` and
[docs/spec/bring-up.md](docs/spec/bring-up.md)); `tools/hwtest.sh` swaps it in
for `wl` for a few seconds and records the kernel log. Never load it while
`wl` drives the card.

## License

GPL-2.0-only, see [LICENSE](LICENSE).
