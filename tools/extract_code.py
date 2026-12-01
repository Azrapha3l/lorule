#!/usr/bin/env python3
"""Extract the game's decompressed ExeFS .code from YOUR OWN decrypted EU/USA ROM dump.

  tools/extract_code.py <rom.3ds|rom.cci|rom.cxi> [-o build/rom/<region>_code.bin]

The build reads the game's data (strings, tables, vtables) from this file; nothing from it is ever
committed. The ROM must be decrypted (a plaintext ExeFS). The result is checked against the SHA-1
of a supported release. The recognized code hashes identify the exact supported game builds.
"""
import argparse
import hashlib
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EU_SHA1 = "2aeee593a695f2ce1196b844026567f227472f0b"
USA_SHA1 = "e6ab7d66ee62e879248b0660aaf38d22202e604b"
CODE_SHA1_TO_REGION = {EU_SHA1: "eu", USA_SHA1: "usa"}
UNIT = 0x200
COPY_CHUNK = 1024 * 1024


def copy_region(src, dst, offset, size):
    """Copy one ROM region without holding the whole image in memory."""
    src.seek(offset)
    remaining = size
    with open(dst, "wb") as out:
        while remaining:
            chunk = src.read(min(COPY_CHUNK, remaining))
            if not chunk:
                raise ValueError("ROM ended while copying %s" % dst)
            out.write(chunk)
            remaining -= len(chunk)


def blz_decompress(data):
    """Backward LZ77 (the ExeFS .code compression): decompresses from the end of the buffer."""
    word, extra = struct.unpack_from("<II", data, len(data) - 8)
    top, header = word & 0xFFFFFF, word >> 24
    out = bytearray(data) + bytearray(extra)
    src, dst, stop = len(data) - header, len(out), len(data) - top
    while src > stop:
        src -= 1
        flags = out[src]
        for _ in range(8):
            if src <= stop:
                break
            if flags & 0x80:
                src -= 2
                v = out[src] | out[src + 1] << 8
                n, back = (v >> 12) + 3, (v & 0xFFF) + 3
                for _ in range(n):
                    dst -= 1
                    out[dst] = out[dst + back]
            else:
                src -= 1
                dst -= 1
                out[dst] = out[src]
            flags = flags << 1 & 0xFF
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rom")
    ap.add_argument("-o", "--out", help="output path (default: build/rom/<region>_code.bin)")
    ap.add_argument("--region-out", help="write detected region ('eu' or 'usa') to this file")
    ap.add_argument("--game-dir", help="also extract exefs.bin, romfs.bin, and region into this folder")
    a = ap.parse_args()
    with open(a.rom, "rb") as f:
        head = f.read(0x200)
        if head[0x100:0x104] == b"NCCH":
            base = 0
        elif head[0x100:0x104] == b"NCSD":
            base = struct.unpack_from("<I", head, 0x120)[0] * UNIT   # partition 0: the game
        else:
            sys.exit("not a .3ds/.cci (NCSD) or .cxi (NCCH) file")
        f.seek(base)
        ncch = f.read(0x200)
        exheader = f.read(0x400)
        exefs = struct.unpack_from("<I", ncch, 0x1A0)[0] * UNIT
        exefs_size = struct.unpack_from("<I", ncch, 0x1A4)[0] * UNIT
        romfs_offset = struct.unpack_from("<I", ncch, 0x1B0)[0] * UNIT
        f.seek(base + exefs)
        table = f.read(0x200)
        code = None
        for i in range(10):
            name, off, size = struct.unpack_from("<8sII", table, i * 16)
            if name.rstrip(b"\0") == b".code":
                f.seek(base + exefs + 0x200 + off)
                code = f.read(size)
        if code is None:
            sys.exit("no plaintext .code in the ExeFS: the ROM is encrypted (decrypt your dump first)")
    if exheader[0xD] & 1:
        code = blz_decompress(code)
    sha = hashlib.sha1(code).hexdigest()
    region = CODE_SHA1_TO_REGION.get(sha)
    if region is None:
        sys.exit("unsupported game .code SHA-1 %s (supported EU: %s; USA: %s)" %
                 (sha, EU_SHA1, USA_SHA1))
    out = a.out or os.path.join(ROOT, "build", "rom", region + "_code.bin")
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "wb") as f:
        f.write(code)
    if a.region_out:
        os.makedirs(os.path.dirname(os.path.abspath(a.region_out)), exist_ok=True)
        with open(a.region_out, "w", encoding="ascii") as f:
            f.write(region + "\n")
    print("wrote %s (%d bytes, %s release)" % (out, len(code), region.upper()))

    if a.game_dir:
        game_dir = os.path.abspath(a.game_dir)
        os.makedirs(game_dir, exist_ok=True)
        with open(a.rom, "rb") as f:
            f.seek(base + romfs_offset)
            ivfc = f.read(0x60)
            if len(ivfc) != 0x60 or ivfc[:4] != b"IVFC":
                sys.exit("invalid RomFS: missing IVFC header")
            version, = struct.unpack_from("<I", ivfc, 0x04)
            if version != 0x10000:
                sys.exit("unsupported RomFS IVFC version 0x%08X" % version)
            master, = struct.unpack_from("<I", ivfc, 0x08)
            l3_size, = struct.unpack_from("<Q", ivfc, 0x44)
            l3_log2, = struct.unpack_from("<I", ivfc, 0x4C)
            if l3_log2 >= 63:
                sys.exit("invalid RomFS IVFC level-3 block size")
            blk = 1 << l3_log2
            l3 = (0x60 + master + blk - 1) & ~(blk - 1)
            romfs_data_offset = base + romfs_offset + l3
            f.seek(romfs_data_offset)
            if f.read(4) != struct.pack("<I", 0x28):
                sys.exit("invalid RomFS: level-3 data does not start with 0x28")
            f.seek(0, os.SEEK_END)
            rom_size = f.tell()
            if exefs_size <= 0 or base + exefs + exefs_size > rom_size:
                sys.exit("invalid ExeFS bounds in ROM")
            if l3_size <= 0 or romfs_data_offset + l3_size > rom_size:
                sys.exit("invalid RomFS level-3 bounds in ROM")
            copy_region(f, os.path.join(game_dir, "exefs.bin"), base + exefs, exefs_size)
            copy_region(f, os.path.join(game_dir, "romfs.bin"), romfs_data_offset, l3_size)
        with open(os.path.join(game_dir, "region"), "w", encoding="ascii") as f:
            f.write(region + "\n")
        print("wrote %s (%d bytes ExeFS, %d bytes RomFS level 3, %s release)" %
              (game_dir, exefs_size, l3_size, region.upper()))


if __name__ == "__main__":
    main()
