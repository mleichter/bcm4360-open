#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract the BCM4360 firmware and data tables from your own copy of Broadcom's wl driver.

This tool contains no firmware or table data. It looks up the images by
symbol name in the proprietary driver object you already have installed,
checks them against known SHA-256 checksums, and writes them as separate
files for the bcm4360-open driver:

- D11 microcode and initial values (docs/spec/firmware.md)
- 2069 radio channel tuning records (docs/spec/radio-2069-tuning.md)
- AC-PHY initial table set (docs/spec/phy-tables.md), assembled from the
  driver's table list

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
    "chan_tuning_2069rev4": (
        "chan-tuning-2069r4.bin", 8932,
        "aa1f77b7c3ba74afc03e447ea60cd7d5ec088d1c8d15c68836fd8e6e5cb985f1"),
    "rx_farrow_tbl": ("rx-farrow.bin", 4428,
        "2d67fa8e0ec24c204129e9f184f84317785e9be532d7f63c319cf0ead5a425bc"),
    "tx_farrow_dac1_tbl": ("tx-farrow-dac1.bin", 4428,
        "9c4936a513e487615348dd85b408f53f0b9de9cd8947a66c13658087e0e1b70b"),
}

# Unnamed static data: output file -> (section, offset, size, sha256)
RAW_IMAGES = {
    # TSSI detector bias by pdgain setting and frequency range (chanset.md 5.5)
    "acphy-pdgain-bias.bin": (".rodata", 0x2cd480, 600,
        "42a5c4872cf938e43378b4c23e36bfe2fc7d51b6191e3328cbc3c95060370209"),
}

# table list symbol, entry-count symbol -> (output file, sha256)
TABLE_SETS = {
    ("acphytbl_info_rev0", "acphytbl_info_sz_rev0"): (
        "acphy-tables-rev0.bin",
        "a00292fd6cb9b71581d5567f3f6e1a61976b0bf017444f4139a39669c610fb7d"),
}
TABLE_MAGIC = 0x54504341	# "ACPT", little-endian
TABLE_ENTRY = 24		# u64 data pointer, u32 count, id, offset, width

# Constant PHY table writes of the channel set (docs/spec/chanset.md), in the
# order the driver uses them. Source: (symbol, byte offset) or
# (section name, byte offset) for unnamed static data of this driver build;
# the digest below pins the build.
# file -> (sha256, [(source, table id, width, start offset, entries)])
CHANSET_SETS = {
    "acphy-chanset-rev0.bin": (
        "35538d6ce7d004b0e01055fc6e23b13d298216f9cf2eafca9feaa28e9b1ceb57", [
        ((".rodata", 0x2ccba0), 0x0a, 8, 0x020, 32),	# FEM control, femctrl 2/1
        ((".data", 0xd9f70), 0x07, 16, 0x020, 16),
        ((".data", 0xd9f90), 0x07, 16, 0x090, 16),
        ((".data", 0xd9fb0), 0x07, 16, 0x121, 2),
        ((".data", 0xd9fb0), 0x07, 16, 0x131, 2),
        ((".data", 0xd9fb4), 0x07, 16, 0x124, 2),
        ((".data", 0xd9fb4), 0x07, 16, 0x137, 2),
        ((".data", 0xda000), 0x07, 16, 0x000, 16),	# phyrev 0/1
        (("acphy_txv_for_spexp", 0), 0x10, 32, 0x4c4, 243),
        ((".data", 0xda080), 0x07, 16, 0x030, 8),	# 20/40 MHz
        ((".data", 0xda090), 0x07, 16, 0x0a0, 8),
        ((".data", 0xda0a0), 0x07, 16, 0x040, 8),
        ((".data", 0xda0b0), 0x07, 16, 0x0b0, 8),
        ((".data", 0xda0c0), 0x07, 16, 0x050, 8),
        ((".data", 0xda0d0), 0x07, 16, 0x0c0, 8),
        ((".data", 0xda020), 0x07, 16, 0x030, 8),	# 80 MHz
        ((".data", 0xda030), 0x07, 16, 0x0a0, 8),
        ((".data", 0xda040), 0x07, 16, 0x040, 8),
        ((".data", 0xda050), 0x07, 16, 0x0b0, 8),
        ((".data", 0xda060), 0x07, 16, 0x050, 8),
        ((".data", 0xda070), 0x07, 16, 0x0c0, 8),
        ((".data", 0xda0e0), 0x07, 16, 0x010, 16),
        ((".data", 0xda100), 0x07, 16, 0x080, 16),
        ((".rodata", 0x2cc790), 0x11, 48, 0x000, 12),	# reciprocity, fixed part
    ]),
    # TX gain tables, radio rev 4, external PA (chanset.md step 5.3)
    "acphy-txgain-2069r4.bin": (
        "26a2624d0fd3a227404dc48ee0d78fc90e19038c38715756de6d922bdcd32ddd", [
        (("acphy_txgain_epa_2g_2069rev4", 0), 0x20, 48, 0x000, 128),
        (("acphy_txgain_epa_5g_2069rev4", 0), 0x20, 48, 0x000, 128),
    ]),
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
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", elf, 0x3a)
    sections = []
    for i in range(shnum):
        (name, stype, flags, addr, offset, size, link, info, align,
         entsize) = struct.unpack_from("<IIQQQQIIQQ", elf, shoff + i * shentsize)
        sections.append(dict(type=stype, offset=offset, size=size, link=link,
                             info=info, entsize=entsize, name_off=name))
    strs = sections[shstrndx]["offset"]
    for sec in sections:
        start = strs + sec["name_off"]
        sec["name"] = elf[start:elf.index(b"\0", start)].decode("ascii", "replace")
    return sections


def all_symbols(elf, sections):
    """List of (name, shndx, value, size), indexed like the symbol table."""
    for sec in sections:
        if sec["type"] != SHT_SYMTAB:
            continue
        strtab = sections[sec["link"]]
        syms = []
        for i in range(sec["size"] // 24):
            name_off, info, other, shndx, value, size = struct.unpack_from(
                "<IBBHQQ", elf, sec["offset"] + i * 24)
            start = strtab["offset"] + name_off
            name = elf[start:elf.index(b"\0", start)].decode("ascii", "replace")
            syms.append((name, shndx, value, size))
        return syms
    raise ElfError("no symbol table")


def find_symbols(elf, sections, wanted):
    return {name: (shndx, value, size)
            for name, shndx, value, size in all_symbols(elf, sections)
            if name in wanted}


def relocations(elf, sections, shndx):
    """r_offset -> (symbol index, addend) for relocations patching section shndx."""
    rel = {}
    for sec in sections:
        if sec["type"] != SHT_RELA or sec["info"] != shndx:
            continue
        for i in range(sec["size"] // 24):
            r_offset, r_info, r_addend = struct.unpack_from(
                "<QQq", elf, sec["offset"] + i * 24)
            rel[r_offset] = (r_info >> 32, r_addend)
    return rel


def check_digest(name, data, digest):
    got = hashlib.sha256(data).hexdigest()
    if digest is not None and got != digest:
        raise ElfError(f"{name}: checksum mismatch (unsupported driver version)")
    return got


def build_table_set(elf, sections, syms, list_name, count_name):
    """Assemble the tables a table list points to into one file.

    Output: le32 magic, le32 count, then per table le16 id, le16 width in
    bits, le32 start offset, le32 entry count, data (little-endian entries),
    padded to 4 bytes. See docs/spec/phy-tables.md.
    """
    by_name = {s[0]: s for s in syms}
    for n in (list_name, count_name):
        if n not in by_name:
            raise ElfError(f"symbol {n} not found")
    _, lsh, lval, lsize = by_name[list_name]
    _, csh, cval, _ = by_name[count_name]
    count, = struct.unpack_from("<I", elf, sections[csh]["offset"] + cval)
    if count * TABLE_ENTRY != lsize:
        raise ElfError(f"{list_name}: {count} entries do not fill {lsize} bytes")
    rel = relocations(elf, sections, lsh)
    out = [struct.pack("<II", TABLE_MAGIC, count)]
    for k in range(count):
        entry = lval + k * TABLE_ENTRY
        if entry not in rel:
            raise ElfError(f"{list_name}[{k}]: data pointer not relocated")
        symidx, addend = rel[entry]
        _, dsh, dval, _ = syms[symidx]
        n, tid, toff, width = struct.unpack_from(
            "<IIII", elf, sections[lsh]["offset"] + entry + 8)
        if width not in (8, 16, 32) or n == 0 or n > 4096:
            raise ElfError(f"{list_name}[{k}]: implausible table {tid}")
        start = dval + addend
        nbytes = n * width // 8
        if relocations_overlap(elf, sections, dsh, start, start + nbytes):
            raise ElfError(f"{list_name}[{k}]: data is patched by relocations")
        data = elf[sections[dsh]["offset"] + start:
                   sections[dsh]["offset"] + start + nbytes]
        out.append(struct.pack("<HHII", tid, width, toff, n) + data +
                   bytes(-nbytes % 4))
    return b"".join(out)


def build_chanset_set(elf, sections, syms, records):
    """Assemble listed constant table writes into one file (table-set format)."""
    by_name = {sy[0]: sy for sy in syms}
    out = [struct.pack("<II", TABLE_MAGIC, len(records))]
    for (src, off), tid, width, toff, n in records:
        nbytes = n * width // 8
        if src in by_name:
            _, shndx, value, size = by_name[src]
            if off + nbytes > size:
                raise ElfError(f"{src}: {nbytes} bytes at {off:#x} exceed the symbol")
            start = value + off
        else:
            idx = [i for i, sec in enumerate(sections) if sec["name"] == src]
            if len(idx) != 1:
                raise ElfError(f"section or symbol {src} not found")
            shndx, start = idx[0], off
        sec = sections[shndx]
        if sec["type"] == SHT_NOBITS or start + nbytes > sec["size"]:
            raise ElfError(f"{src}+{off:#x}: no data in file")
        if relocations_overlap(elf, sections, shndx, start, start + nbytes):
            raise ElfError(f"{src}+{off:#x}: data is patched by relocations")
        data = elf[sec["offset"] + start:sec["offset"] + start + nbytes]
        out.append(struct.pack("<HHII", tid, width, toff, n) + data +
                   bytes(-nbytes % 4))
    return b"".join(out)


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
    syms = all_symbols(elf, sections)
    symbols = {name: (shndx, value, size) for name, shndx, value, size in syms
               if name in IMAGES}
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
        got = check_digest(name, data, digest)
        if digest is None:
            print(f"{outname}: sha256 {got} (not pinned)")
        images[outname] = data
    for outname, (secname, off, size, digest) in RAW_IMAGES.items():
        idx = [i for i, sec in enumerate(sections) if sec["name"] == secname]
        if len(idx) != 1:
            raise ElfError(f"section {secname} not found")
        sec = sections[idx[0]]
        if sec["type"] == SHT_NOBITS or off + size > sec["size"]:
            raise ElfError(f"{outname}: no data in file")
        if relocations_overlap(elf, sections, idx[0], off, off + size):
            raise ElfError(f"{outname}: data is patched by relocations")
        data = elf[sec["offset"] + off:sec["offset"] + off + size]
        got = check_digest(outname, data, digest)
        if digest is None:
            print(f"{outname}: sha256 {got} (not pinned)")
        images[outname] = data
    for (list_name, count_name), (outname, digest) in TABLE_SETS.items():
        data = build_table_set(elf, sections, syms, list_name, count_name)
        check_digest(list_name, data, digest)
        images[outname] = data
    for outname, (digest, records) in CHANSET_SETS.items():
        data = build_chanset_set(elf, sections, syms, records)
        got = check_digest(outname, data, digest)
        if digest is None:
            print(f"{outname}: sha256 {got} (not pinned)")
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
