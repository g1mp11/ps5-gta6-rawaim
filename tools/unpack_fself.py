#!/usr/bin/env python3
"""Unpack unencrypted PS5 fSELF (eboot.bin) from backport zip into a flat ELF64."""
import struct
import sys
import zipfile
from pathlib import Path

ZIP_PATH = Path("/mnt/f/FW_11xx_+_PPSA38500_Grand_Theft_Auto_VI_01_002_001_backport_files.zip")
OUT_ELF = Path("/mnt/c/Users/meteh/source/repos/ps5-gta6-rawaim/work/eboot.elf")

PT_LOAD = 1

def main() -> int:
    OUT_ELF.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(ZIP_PATH, "r") as zf:
        data = zf.read("eboot.bin")

    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != 0x1D3D154F:
        print(f"Unexpected SELF magic: {magic:#x}", file=sys.stderr)
        return 1

    hdr_sz = struct.unpack_from("<H", data, 12)[0]
    seg_cnt = struct.unpack_from("<H", data, 24)[0]
    print(f"SELF hdr_sz={hdr_sz:#x}, raw seg_cnt={seg_cnt}")

    # Find embedded ELF64 header
    elf_off = None
    for off in range(0x20, min(hdr_sz, len(data)), 0x10):
        if data[off:off+4] == b"\x7fELF":
            elf_off = off
            break
    if elf_off is None:
        print("Could not locate embedded ELF header", file=sys.stderr)
        return 1

    real_seg_cnt = (elf_off - 0x20) // 32
    print(f"Embedded ELF at {elf_off:#x} (real_seg_cnt={real_seg_cnt})")

    self_segs = []
    for i in range(real_seg_cnt):
        fl, off, csz, dsz = struct.unpack_from("<QQQQ", data, 0x20 + i * 32)
        blk = (fl >> 11) & 1
        idx = (fl >> 20) & 0xFFF
        self_segs.append((i, fl, blk, idx, off, csz, dsz))
        print(f"  SELF seg[{i}]: idx={idx} blk={blk} off={off:#x} csz={csz:#x} dsz={dsz:#x}")

    e_phoff = struct.unpack_from("<Q", data, elf_off + 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, elf_off + 54)
    print(f"ELF64: e_phoff={e_phoff:#x} e_phentsize={e_phentsize} e_phnum={e_phnum}")

    # Map phdr index -> SELF blk==1 segment
    phdr_to_self = {}
    for s in self_segs:
        _, _, blk, idx, off, csz, dsz = s
        if blk == 1:
            phdr_to_self[idx] = (off, csz, dsz)

    # Determine output file size from ELF program headers
    max_end = e_phoff + e_phnum * e_phentsize
    phdrs = []
    for i in range(e_phnum):
        poff = elf_off + e_phoff + i * e_phentsize
        p_type, p_flags = struct.unpack_from("<II", data, poff)
        p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", data, poff + 8)
        phdrs.append((i, p_type, p_flags, p_offset, p_vaddr, p_filesz, p_memsz))
        if p_filesz > 0 and p_offset + p_filesz > max_end:
            max_end = p_offset + p_filesz

    print(f"Allocating ELF output buffer: {max_end / (1024*1024):.2f} MiB")
    out = bytearray(max_end)

    # Copy ELF header + program headers (and section headers if any, though usually stripped)
    hdr_end = e_phoff + e_phnum * e_phentsize
    out[0:hdr_end] = data[elf_off:elf_off + hdr_end]
    # Zero out e_shoff/e_shnum/e_shstrndx so readelf doesn't complain about missing sections
    struct.pack_into("<Q", out, 40, 0)
    struct.pack_into("<HHH", out, 58, 0, 0, 0)

    for i, p_type, p_flags, p_offset, p_vaddr, p_filesz, p_memsz in phdrs:
        print(f"  PHDR[{i}]: type={p_type:#x} flags={p_flags:#x} off={p_offset:#x} vaddr={p_vaddr:#x} filesz={p_filesz:#x} memsz={p_memsz:#x}")
        if p_filesz == 0:
            continue
        if i in phdr_to_self:
            soff, csz, dsz = phdr_to_self[i]
            copy_sz = min(p_filesz, csz)
            out[p_offset:p_offset + copy_sz] = data[soff:soff + copy_sz]
        else:
            print(f"    WARNING: no SELF blk=1 segment for PHDR[{i}]")

    OUT_ELF.write_bytes(out)
    print(f"Wrote {OUT_ELF} ({len(out)} bytes)")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
