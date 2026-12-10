#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract the BCM4360 D11 firmware from your own copy of Broadcom's wl driver.

This tool contains no firmware. It looks up the firmware images by symbol name
in the proprietary driver object you already have installed, checks them
against known SHA-256 checksums, and writes them as separate files for the
bcm4360-open driver.

Supported input: the object shipped by broadcom-wl 6.30.223.271
(`wlc_hybrid.o_shipped`, e.g. /usr/lib/broadcom-wl-dkms/wlc_hybrid.o_shipped)
or an uncompressed wl.ko built from it.
"""

import argparse
import hashlib
import os
import struct
import sys

DEFAULT_INPUTS = [
    "/usr/lib/broadcom-wl-dkms/wlc_hybrid.o_shipped",
]

# symbol name -> (output file, expected size, sha256)
IMAGES = {
    "d11ucode42": (
        "ucode42.bin", 43400,
        "22cf38bc3bf3b974397368ad1552885ec4482e3c83286621b7c1adbfee3d1a73"),
    "d11ac1initvals42": (
        "initvals42.bin", 4888,
        "b5a2735d89aab8d230297779004c2b989f6dc4e7c2e19902a173efea5983d938"),
    "d11ac1bsinitvals42": (
        "bsinitvals42.bin", 592,
        "e81a645c79f55557c87f4662702d7c57599918c9b2340bc4e440ce1bdbd014da"),
}

SHT_SYMTAB = 2
SHT_RELA = 4
SHT_NOBITS = 8


class ElfError(Exception):
    pass


def read_sections(elf):
    if elf[:4] != b"\x7fELF":
        raise ElfError("not an ELF file")
    if elf[4] != 2 or elf[5] != 1:
        raise ElfError("only 64-bit little-endian ELF is supported")
    shoff, = struct.unpack_from("<Q", elf, 0x28)
    shentsize, shnum = struct.unpack_from("<HH", elf, 0x3a)
    sections = []
    for i in range(shnum):
        (name, stype, flags, addr, offset, size, link, info, align,
         entsize) = struct.unpack_from("<IIQQQQIIQQ", elf, shoff + i * shentsize)
        sections.append(dict(type=stype, offset=offset, size=size, link=link,
                             info=info, entsize=entsize))
    return sections


def find_symbols(elf, sections, wanted):
    found = {}
    for sec in sections:
        if sec["type"] != SHT_SYMTAB:
            continue
        strtab = sections[sec["link"]]
        for i in range(sec["size"] // 24):
            name_off, info, other, shndx, value, size = struct.unpack_from(
                "<IBBHQQ", elf, sec["offset"] + i * 24)
            start = strtab["offset"] + name_off
            name = elf[start:elf.index(b"\0", start)].decode("ascii", "replace")
            if name in wanted:
                found[name] = (shndx, value, size)
    return found


def relocations_overlap(elf, sections, shndx, start, end):
    """True if a relocation patches bytes inside [start, end) of section shndx."""
    for sec in sections:
        if sec["type"] != SHT_RELA or sec["info"] != shndx:
            continue
        for i in range(sec["size"] // 24):
            r_offset, = struct.unpack_from("<Q", elf, sec["offset"] + i * 24)
            if start <= r_offset < end:
                return True
    return False


def extract(path):
    with open(path, "rb") as f:
        elf = f.read()
    sections = read_sections(elf)
    symbols = find_symbols(elf, sections, IMAGES.keys())
    images = {}
    for name, (outname, size, digest) in IMAGES.items():
        if name not in symbols:
            raise ElfError(f"symbol {name} not found")
        shndx, value, symsize = symbols[name]
        if symsize != size:
            raise ElfError(f"{name}: size {symsize}, expected {size}")
        sec = sections[shndx]
        if sec["type"] == SHT_NOBITS:
            raise ElfError(f"{name}: no data in file")
        if relocations_overlap(elf, sections, shndx, value, value + size):
            raise ElfError(f"{name}: data is patched by relocations")
        data = elf[sec["offset"] + value:sec["offset"] + value + size]
        got = hashlib.sha256(data).hexdigest()
        if got != digest:
            raise ElfError(f"{name}: checksum mismatch (unsupported driver version)")
        images[outname] = data
    return images


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("input", nargs="?",
                    help="wlc_hybrid.o_shipped or an uncompressed wl.ko "
                         "(default: search known locations)")
    ap.add_argument("-o", "--out", default="firmware",
                    help="output directory (default: ./firmware)")
    args = ap.parse_args()

    candidates = [args.input] if args.input else DEFAULT_INPUTS
    path = next((p for p in candidates if p and os.path.isfile(p)), None)
    if path is None:
        sys.exit("No input found. Install broadcom-wl (or broadcom-wl-dkms) "
                 "or pass the path to wlc_hybrid.o_shipped.")

    try:
        images = extract(path)
    except (ElfError, struct.error) as e:
        sys.exit(f"{path}: {e}")

    os.makedirs(args.out, exist_ok=True)
    for outname, data in images.items():
        with open(os.path.join(args.out, outname), "wb") as f:
            f.write(data)
        print(f"wrote {os.path.join(args.out, outname)} ({len(data)} bytes)")
    print("\nInstall with:\n"
          f"  sudo install -Dm644 -t /lib/firmware/bcm4360-open {args.out}/*.bin")


if __name__ == "__main__":
    main()
