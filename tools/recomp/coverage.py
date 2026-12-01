#!/usr/bin/env python3
"""Recompiler coverage: translate every known function of the USA .code and rank what is missing.

  python tools/recomp/coverage.py [--emit DIR] [--per-file N]

Function starts: gamecode.function_symbols (decomp jobs + map + relocated starts); each function
ends at the next start. Prints how many translate and the unsupported reasons by frequency; with
--emit writes the translated C into DIR as N functions per file (for the compile-time measurement).
"""
import argparse
import bisect
import collections
import os
import re
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, HERE)
import gamecode  # noqa: E402
from translate import Code, Fn, Unsupported  # noqa: E402
from thumb import ThumbFn  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emit", default="")
    ap.add_argument("--per-file", type=int, default=100)
    a = ap.parse_args()
    code = Code(open(os.path.join(ROOT, "build", "rom", "usa_code.bin"), "rb").read())
    fixes = gamecode.usa_start_fixes(os.path.abspath(os.path.join(ROOT, "decomp")))
    stale = {guess for real, (eu, guess) in fixes.items() if guess != real}
    # the real starts of relocated functions replace their stale guessed starts (gamecode.usa_start_fixes)
    starts = sorted(s for s in gamecode.function_symbols("usa", os.path.join(ROOT, "decomp"))
                    if 0x100000 <= s < 0x693000 and s not in stale)
    t0 = time.time()
    ok, why, examples, out = 0, collections.Counter(), {}, []
    thumb_seeds, thumb_starts = set(), set()
    for i, s in enumerate(starts):
        end = starts[i + 1] if i + 1 < len(starts) else 0x693000
        if s & 3:
            why["Thumb entry (odd / 2-aligned start)"] += 1
            continue
        fn = Fn(code, s, end)
        try:
            body = fn.translate()
        except Unsupported as e:
            # ARM decoding of Thumb bytes ends in "garbage" (coprocessors other than VFP / cp15,
            # the unconditional space, ldm ^, writes to pc): a known start that decodes cleanly as
            # Thumb is a Thumb function (the C library at the start of .text, blocks near 0x300000)
            if re.search(r"coprocessor (?!1[01]\b|15\b)\d+|unconditional-space|ldm/stm with \^|to pc", str(e)):
                tf = ThumbFn(code, s, end)
                try:
                    body = tf.translate()
                    ok += 1
                    out.append((s, body, tf.calls))
                    thumb_seeds.update(tf.thumb_calls)
                    thumb_starts.add(s)
                    continue
                except Unsupported:
                    pass
            k = re.sub(r"\b[0-9A-F]{8}\b", "X", str(e))
            k = re.sub(r"instruction X$|X$", "", k).strip()
            k = re.sub(r"op \d+/\d+", "op N", k)
            why[k] += 1
            examples.setdefault(k, s)
            continue
        except Exception as e:   # a translator crash is a bug: count it separately
            k = "TRANSLATOR ERROR " + type(e).__name__
            why[k] += 1
            examples.setdefault(k, s)
            continue
        ok += 1
        out.append((s, body, fn.calls))
        thumb_seeds.update(fn.thumb_calls)
    # Thumb functions: the targets of BLX from ARM and BL / tail branches from Thumb, worked off in turn
    arm_ok = {s for s, _, _ in out}
    tdone, tok, tfail = set(), 0, collections.Counter()
    while thumb_seeds - tdone:
        s = min(thumb_seeds - tdone)
        tdone.add(s)
        if s in arm_ok:
            continue
        bounds = sorted(set(starts) | thumb_seeds)
        k = bisect.bisect_right(bounds, s)
        end = bounds[k] if k < len(bounds) else 0x693000
        fn = ThumbFn(code, s, end)
        try:
            body = fn.translate()
        except Unsupported as e:
            k2 = "Thumb: " + re.sub(r"[0-9A-F]{8}|[0-9A-F]{4}", "X", str(e))
            tfail[k2] += 1
            why[k2] += 1
            examples.setdefault(k2, s)
            continue
        tok += 1
        out.append((s, body, fn.calls))
        thumb_seeds.update(fn.thumb_calls)
    print("Thumb functions: %d translated, %d not" % (tok, sum(tfail.values())))
    dt = time.time() - t0
    print("functions: %d, translated: %d (%.1f%%), in %.1f s" % (len(starts), ok, 100.0 * ok / len(starts), dt))
    for k, n in why.most_common(30):
        print("%7d  %-75s e.g. %08X" % (n, k[:75], examples.get(k, 0)))
    if a.emit:
        os.makedirs(a.emit, exist_ok=True)
        have = {s for s, _, _ in out}
        for k in range(0, len(out), a.per_file):
            chunk = out[k:k + a.per_file]
            with open(os.path.join(a.emit, "r%04d.c" % (k // a.per_file)), "w") as fh:
                fh.write('#include "recomp_rt.h"\n')
                decl = sorted({c for _, _, cs in chunk for c in cs} | {s for s, _, _ in chunk})
                fh.write("".join("void f_%08X(Ctx *ctx);\n" % d for d in decl))
                for s, body, _ in chunk:
                    fh.write("\n" + body)
        missing = sorted({c for _, _, cs in out for c in cs} - have)
        with open(os.path.join(a.emit, "missing.c"), "w") as fh:   # callees not translated (yet): tripwires
            fh.write('#include "recomp_rt.h"\nvoid rt_missing(Ctx *ctx, uint32_t addr);\n')
            for m in missing:
                fh.write("void f_%08X(Ctx *ctx) { rt_missing(ctx, 0x%08Xu); }\n" % (m, m))
        print("emitted %d files to %s (%d callees not translated -> missing.c)" % ((len(out) + a.per_file - 1) // a.per_file, a.emit, len(missing)))


if __name__ == "__main__":
    main()
