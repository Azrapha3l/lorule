#!/usr/bin/env python3
"""Function starts of the USA .code, found from the code itself (no decompilation input).

  python tools/recomp/discover.py [--code build/rom/usa_code.bin] [--compare decomp]

Seeds for tools/recomp/build_game.py, which translates them and adds every function the translated
code reaches (bl / blx targets, tail branches, pointers in literal pools) until nothing new appears:
  - the entry point 0x00100000;
  - every ARM `bl` / `blx` target (a linear sweep of .text; an `0xEBxxxxxx` word in a literal pool
    would add a stray start, which only splits a function: fall-through into the next start is a
    tail call);
  - every word anywhere in the image (literal pools, .rodata, .data) whose value is an address in
    .text that looks like a function start: a `push {.., lr}`, or an unconditional ARM instruction
    right after the end of other code (a return, an unconditional branch, a pool word, padding);
  - odd words (Thumb pointers) whose target starts with a Thumb `push` or is `bx lr`;
  - native/extra_functions.json: starts identified by hand for the native layer.
--compare DIR scores the result against the decomp's list in DIR (development aid).
"""
import argparse
import json
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TEXT, RO, DATA = 0x00100000, 0x00693000, 0x006FF000
END = DATA + 0x289F0   # end of .data (.bss has no words)


def _term(x):
    """ARM word that ends a run of code (nothing falls through it)."""
    if x in (0xE12FFF1E, 0, 0xE1A00000):              # bx lr, zero padding, nop
        return True
    if x >> 28 != 0xE:
        return False
    return ((x & 0x0FFF8000) == 0x08BD8000            # pop {.., pc}
            or (x & 0x0F000000) == 0x0A000000          # b
            or (x & 0x0FFFFFF0) == 0x012FFF10          # bx rN
            or (x & 0x0E10F000) == 0x0410F000)         # ldr pc, [..]


def startup_tables(code):
    """Functions of the start-up tables the entry point runs (as tools/gen_data.py init_tables): the
    Thumb runner reached by `blx` at entry+0x10 walks self-relative offsets, the ARM runner reached
    by `bl` at entry+0x14 walks absolute pointers."""
    rd = lambda a: struct.unpack_from("<I", code, a - TEXT)[0]
    h = lambda a: struct.unpack_from("<H", code, a - TEXT)[0]
    sx = lambda x: (x & 0xFFFFFF) - (0x1000000 if x & 0x800000 else 0)
    out = []
    try:
        blx = rd(TEXT + 0x10)
        t = TEXT + 0x10 + 8 + sx(blx) * 4 + ((blx >> 23) & 2)
        lit = lambda a, hw: rd(((a + 4) & ~3) + (hw & 0xFF) * 4)
        tb = (lit(t + 2, h(t + 2)) + t + 8) & 0xFFFFFFFF
        te = (lit(t + 6, h(t + 6)) + t + 12) & 0xFFFFFFFF
        out += [(rd(e) + e) & 0xFFFFFFFF for e in range(tb, te, 4)]
        r = TEXT + 0x14 + 8 + sx(rd(TEXT + 0x14)) * 4
        pool = lambda a: rd(a + 8 + (rd(a) & 0xFFF))
        out += [rd(e) for e in range(pool(r + 4), pool(r + 8), 4)]
    except struct.error:
        pass
    return out


class Scan:
    """The code image with what the rules below need: literal-pool words, switch tables."""

    def __init__(self, code):
        self.code = code
        n = len(code)
        self.end = min(END, TEXT + n - n % 4)
        w = self.w
        # literal-pool words: what pc-relative loads read (ldr rX, =...; vldr sN/dN, =...)
        self.pools = set()
        for a in range(TEXT, RO, 4):
            x = w(a)
            if (x & 0x0F7F0000) == 0x051F0000:                     # ldr rX, [pc, #+-imm12]
                self.pools.add(a + 8 + ((x & 0xFFF) if x & 0x800000 else -(x & 0xFFF)))
            elif (x & 0x0F3F0E00) == 0x0D1F0A00:                   # vldr [pc, #+-imm8*4]
                p = a + 8 + ((x & 0xFF) * 4 if x & 0x800000 else -(x & 0xFF) * 4)
                self.pools.update((p, p + 4) if x & 0x100 else (p,))
        # switch tables `ldr pc, [pc, rM, lsl #2]` + case addresses: those words are code labels inside
        # the function, not function pointers
        self.table = set()
        for a in range(TEXT, RO, 4):
            if (w(a) & 0x0FFFFFF0) == 0x079FF100:
                b = a + 8   # the table starts after the next word (pc reads 8 ahead)
                while b < RO and TEXT <= w(b) < RO and abs(w(b) - a) < 0x10000:
                    self.table.add(b)
                    b += 4

    def w(self, a):
        return struct.unpack_from("<I", self.code, a - TEXT)[0]

    def h(self, a):
        return struct.unpack_from("<H", self.code, a - TEXT)[0]

    def push(self, t):
        return (self.w(t) & 0xFFFF0000) == 0xE92D0000             # push {.., lr}

    def arm_start(self, t, strict=False):
        """Could a function start at t: an unconditional instruction after code that ends, a literal pool
        or data word (strict: not after a conditional instruction, which may sit mid-function)."""
        if not (TEXT <= t < RO and t % 4 == 0) or self.w(t) >> 28 != 0xE:
            return False
        if self.push(t) or t == TEXT:
            return True
        p = self.w(t - 4)
        return _term(p) or (t - 4) in self.pools or TEXT <= p < self.end or (not strict and p >> 28 != 0xE)

    def thumb_start(self, t):
        if not TEXT <= t < RO:
            return False
        h = self.h(t)
        return (h >> 9) == 0x5A or h == 0x4770 or (h >> 8) == 0xB5

    def pointer_word(self, a):
        """Is the word at a (a literal pool word or a .rodata / .data word) a pointer to a function?
        A literal-pool word that code loads, a function start with a prologue, one of a run of code
        pointers (a vtable; {function, 0} member-pointer pairs 8 apart; a table read through adr), or
        a lone .rodata / .data word. A lone word whose low halfword is small (0x00200010, 0x003000E8)
        is a pair of 16-bit constants that happens to be a code address: compared with the decomp's
        list, 6 of 8 such constants had a low half below 0x100 and 410 of 412 real lone pointers had
        one above. gen_data.py --starts asks this per word, so a constant that equals a real
        function's address stays a constant."""
        if a in self.table:
            return False
        x, w = self.w(a), self.w
        if not TEXT <= x < RO:
            return False
        if x & 1:
            return self.thumb_start(x & ~1)
        if not self.arm_start(x):
            return False
        if (a < RO and a in self.pools) or (a < RO and self.push(x)):
            return True   # (a .rodata / .data word with a prologue target still needs its context below)
        small = lambda v: (v & 0xFFFF) < 0x100   # two small halfwords look like a code address too
        near = {n: w(n) for n in (a - 8, a - 4, a + 4, a + 8) if TEXT <= n < self.end}
        if any(TEXT <= v < RO and not (small(x) and small(v))
               and (self.thumb_start(v & ~1) if v & 1 else self.arm_start(v)) for v in near.values()):
            return True   # one of a run of code pointers (two small constants do not vouch for each other)
        # lone: a .rodata / .data word in a struct of pointers / zeros (not in packed numbers)
        return (a >= RO and not small(x) and self.arm_start(x, strict=True)
                and any(v == 0 or TEXT <= v < END + 0x87A44 for n, v in near.items() if abs(n - a) == 4))


def loose_targets(code, scan=None):
    """Every address any word points at that could start a function (ARM, or odd = Thumb), including
    the words pointer_word() rejects as likely constants. build_game.py translates these too (each as
    its own function, without cutting other functions short), so a real pointer left as a raw 3DS
    address still finds a translated body at run time (rt_jump's guest table)."""
    sc = scan or Scan(code)
    out = set()
    for a in range(TEXT, sc.end, 4):
        if a in sc.table:
            continue
        x = sc.w(a)
        if TEXT <= x < RO and ((x & 1 and sc.thumb_start(x & ~1)) or (not x & 1 and sc.arm_start(x))):
            out.add(x)
    return out


def function_starts(code, scan=None):
    """(arm, thumb): sorted start addresses found from the code bytes (code = the .code image)."""
    sc = scan or Scan(code)
    w = sc.w
    arm, thumb = {TEXT}, set()
    for a in range(TEXT, sc.end, 4):
        x = w(a)
        if a in sc.table:
            continue
        if a < RO and (x >> 24) == 0xEB:                       # bl
            t = a + 8 + ((((x & 0xFFFFFF) ^ 0x800000) - 0x800000) * 4)
            if TEXT <= t < RO:
                arm.add(t)
        elif a < RO and (x >> 25) == 0x7D:                     # blx imm -> Thumb
            t = a + 8 + ((((x & 0xFFFFFF) ^ 0x800000) - 0x800000) * 4) + ((x >> 24) & 1) * 2
            if sc.thumb_start(t):
                thumb.add(t)
        elif TEXT <= x < RO and sc.pointer_word(a):
            (thumb if x & 1 else arm).add(x & ~1)
    for f in startup_tables(code):   # static constructors / initialisers (self-relative and absolute tables)
        if TEXT <= f < RO:
            (thumb if f & 1 else arm).add(f & ~1)
    extra = os.path.join(ROOT, "native", "extra_functions.json")
    if os.path.isfile(extra):
        for k in json.load(open(extra)):
            try:
                a = int(k, 16)
            except (TypeError, ValueError):
                continue
            if TEXT <= a < RO:
                (thumb if a % 4 else arm).add(a & ~1)   # 2-aligned: Thumb
    return sorted(arm - thumb), sorted(thumb)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--code", default=os.path.join(ROOT, "build", "rom", "usa_code.bin"))
    ap.add_argument("--compare", help="decomp folder: score against its function list")
    a = ap.parse_args()
    arm, thumb = function_starts(open(a.code, "rb").read())
    print("ARM starts %d, Thumb starts %d" % (len(arm), len(thumb)))
    if a.compare:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import gamecode
        dec = {s for s in gamecode.function_symbols("usa", a.compare) if TEXT <= s < RO}
        found = set(arm) | set(thumb)
        print("decomp list %d: found %d (%.1f%%), not in it %d" % (len(dec), len(found & dec),
              100.0 * len(found & dec) / len(dec), len(found - dec)))


if __name__ == "__main__":
    main()
