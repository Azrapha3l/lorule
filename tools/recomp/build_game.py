#!/usr/bin/env python3
"""Recompiler phase 3: the whole game code recompiled from the ROM's .code, linked with the native
platform layer only (docs/RECOMPILER_DESIGN.md).

  python tools/recomp/build_game.py [--keep DIR_OR_FILE ...] [--jobs N]
      -> build/recomp/game/*.o  (link: tools/link_pe.py --recomp build/recomp/game)

Every known function (ARM and Thumb, tools/recomp/coverage.py's list) is translated unless a kept
native source defines it (default: native/sdk, audio, runtime, render, platform and the startup
replacement native/game/func_00100F68.c). Generated per function:
  f_<ADDR>(Ctx *)        the translated body
  func_<ADDR>(...)       a C entry with the decomp prototype (native code and the startup table
                         call game functions by these names; pointers to them sit in the game data)
Calls from translated code to a kept native function go through a bridge built from its C
prototype. Indirect calls (blx reg) look the host pointer up in a sorted table {&func_X -> f_X} and
run the translated body directly; other pointers (native functions) get a generic r0-r3 bridge.
Memory layout of the current build: game .rodata / .data / .bss at the 0x30000000 copy; pool words
pointing there are remapped, pool words that are function addresses become &func_<ADDR>.
"""
import argparse
import bisect
import concurrent.futures as cf
import json
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, HERE)
import gamecode  # noqa: E402
from translate import Code, Fn, Unsupported  # noqa: E402
from thumb import ThumbFn  # noqa: E402
from swap import arm_slots, proto, remap_word, CTY, RO, END  # noqa: E402
import targets  # noqa: E402

OUT = os.path.join(ROOT, "build", "recomp", "game")
TOOLCHAIN = os.path.join(ROOT, "build", "toolchains", "llvm-mingw-20261117-ucrt-x86_64", "bin")
DEFAULT_KEEP = ["native/sdk", "native/audio", "native/runtime", "native/render", "native/platform",
                "native/core/crt_thumb.c"]   # C library helpers whose start-up (locale, ctype) the entry does not run
RTY = {"v": "void", "w": "uint32_t", "f": "float", "d": "double", "q": "uint64_t"}


def ptr_params(src, addr):
    """Which parameters of the C definition of func_<addr> are pointers (None if not found)."""
    m = re.search(r'(?<!\w)func_%08X\s*\(([^;{)]*)\)\s*\{' % addr, src)
    if not m:
        return None
    ps = m.group(1).strip()
    return [] if ps in ("", "void") else ["*" in x or "[" in x for x in ps.split(",")]


def param_names(src, addr):
    """Parameter names of the C definition of func_<addr> (None if not found)."""
    m = re.search(r'(?<![0-9A-Za-z_])func_%08X\s*[(]([^;{)]*)[)]\s*[{]' % addr, src)
    if not m:
        return None
    ps = m.group(1).strip()
    return [] if ps in ("", "void") else [re.findall(r"[A-Za-z_][A-Za-z_0-9]*", x)[-1] for x in ps.split(",")]


def pair_slots(kinds, names):
    """AAPCS slots when the native splits a 64-bit argument into x_lo, x_hi (32-bit words): the pair is
    8-aligned (even register, or 8-aligned stack offset; a pair that does not fit in r0-r3 goes to the
    stack and so does every later word). None if the native has no such pair (use arm_slots)."""
    if not names or len(names) != len(kinds) or any(k in (6, 7) for k in kinds):
        return None
    if not any(a.endswith("_lo") and b == a[:-3] + "_hi" for a, b in zip(names, names[1:])):
        return None
    out, nr, st, i = [], 0, 0, 0
    while i < len(kinds):
        if i + 1 < len(kinds) and names[i].endswith("_lo") and names[i + 1] == names[i][:-3] + "_hi":
            nr += nr & 1
            if nr + 2 <= 4:
                out += [("r", nr), ("r", nr + 1)]
                nr += 2
            else:
                nr = 4
                st = (st + 7) & ~7
                out += [("stk", st), ("stk", st + 4)]
                st += 8
            i += 2
            continue
        if nr < 4:
            out.append(("r", nr))
            nr += 1
        else:
            out.append(("stk", st))
            st += 4
        i += 1
    return out


NOBJ = targets.nobj_dir("windows")   # native objects of the last link (main() sets it per target)


def native_defs(keep):
    """address -> (source text) of every func_<ADDR> a kept native source defines."""
    out = {}
    files = []
    for k in keep:
        p = os.path.join(ROOT, k)
        if os.path.isdir(p):
            files += [os.path.join(p, f) for f in sorted(os.listdir(p)) if f.endswith(".c")]
        elif os.path.isfile(p):
            files.append(p)
    from coff_sym import Coff
    for f in files:
        text = open(f, errors="replace").read()
        for m in re.finditer(r"^[A-Za-z_][\w \t\*]*\bfunc_([0-9A-F]{8})\s*\([^;{]*\)\s*\{", text, re.M):
            out.setdefault(int(m.group(1), 16), text)
        # alias declarations (runtime/cxxabi.c: func_00100110 = __aeabi_vec_ctor_nocookie_nodtor)
        for m in re.finditer(r"\bfunc_([0-9A-F]{8})\s*\([^;{]*\)\s*__attribute__\s*\(\(\s*alias", text):
            out.setdefault(int(m.group(1), 16), text)
        # + what the compiled object really defines (macro-made definitions, e.g. runtime/cxxabi.c);
        # their prototypes may not be parseable: generic bridges
        rel = os.path.relpath(f, ROOT).replace("\\", "/")
        o = os.path.join(NOBJ, rel[:-2] + ".o")
        if os.path.exists(o) and NOBJ == targets.nobj_dir("windows"):
            for n, (i, k) in Coff(o).externals().items():
                m = re.match(r"^_func_([0-9A-F]{8})$", n)
                if m and k == "T":
                    out.setdefault(int(m.group(1), 16), text)
        elif os.path.exists(o):   # ELF objects (the Linux link)
            r = subprocess.run([targets.tool("llvm-nm"), "--defined-only", o], capture_output=True, text=True)
            for m in re.finditer(r" T func_([0-9A-F]{8})$", r.stdout, re.M):
                out.setdefault(int(m.group(1), 16), text)
    return out, files


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="append", default=None)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--per-file", type=int, default=100)
    ap.add_argument("--target", choices=("windows", "linux"), default="windows",
                    help="build/recomp/game (Windows PE) or build/recomp/game-linux (32-bit Linux ELF)")
    ap.add_argument("--starts", choices=("rom", "decomp"), default="rom",
                    help="function starts: found from the code (rom, discover.py) or the decomp's list")
    a = ap.parse_args()
    keep = a.keep or DEFAULT_KEEP
    global OUT, NOBJ
    OUT, NOBJ = targets.out_dir(a.target), targets.nobj_dir(a.target)
    t0 = time.time()
    os.makedirs(OUT, exist_ok=True)
    code = Code(open(os.path.join(ROOT, "build", "rom", "usa_code.bin"), "rb").read())
    dec = os.path.abspath(os.path.join(ROOT, "decomp"))
    if a.starts == "rom":
        # function starts found from the code itself (discover.py); no decompilation input
        import discover
        d_arm, d_thumb = discover.function_starts(code.data)
        fn_of = {s: "func_%08X" % s for s in d_arm + d_thumb}
        fixes, jobs = {}, {}
    else:
        # recompiled entries are named by their USA address (a few decomp names are relocated starts)
        fn_of = {s: "func_%08X" % s for s in gamecode.function_symbols("usa", dec)}
        fixes = gamecode.usa_start_fixes(dec)
        jobs = {int(x[0], 16): p for p, x in json.load(open(os.path.join(dec, "jobs.json"))) if len(x) == 1}
        d_thumb = []
    stale = {g for r, (e, g) in fixes.items() if g != r}
    native, native_files = native_defs(keep)
    if a.starts == "rom":
        # game functions only native code calls (memory.c -> func_001013C4): the code has no reference
        # the scan could see, so every func_<ADDR> a kept native source names is a start too
        for f in native_files:
            for m in re.finditer(r"\bfunc_([0-9A-F]{8})\b", open(f, errors="replace").read()):
                x = int(m.group(1), 16)
                if 0x100000 <= x < 0x693000 and x not in fn_of and x not in native:
                    fn_of[x] = "func_%08X" % x
                    if x % 4:
                        d_thumb.append(x)
        # natively replaced functions (SDK wrappers around svc, ...) end the function before them
        for x in native:
            if 0x100000 <= x < 0x693000 and x not in fn_of:
                fn_of[x] = "func_%08X" % x
    starts = sorted(s for s in fn_of if 0x100000 <= s < 0x693000 and s not in stale and s not in d_thumb)

    def decomp_src(addr):
        p = jobs.get(addr)
        try:
            return open(os.path.join(ROOT, "build", "decomp-windows", p), errors="replace").read() if p else ""
        except OSError:
            return ""

    # translate: ARM first, Thumb callees after (coverage.py's rules)
    bodies, calls_of, failed, thumb_seeds = {}, {}, {}, set(d_thumb)
    # Thumb functions referenced from the game data (callbacks, tables): odd code addresses there
    for p in range(0x693000, 0x6FF000 + 0x289F0, 4):
        w = code.word(p)
        if w & 1 and 0x100000 <= w < 0x693000:
            h = code.data[(w & ~1) - 0x100000] | code.data[(w & ~1) - 0x100000 + 1] << 8
            if (h >> 9) == 0x5A or h == 0x4770:   # starts with a Thumb push, or is `bx lr` (empty function)
                thumb_seeds.add(w & ~1)

    def translate(s, end, cls):
        fn = cls(code, s, end)
        body = fn.translate()
        # odd code addresses in the literal pool are Thumb entry points (veneers: ldr ip, =X|1; bx ip)
        for p in fn.pool:
            w = code.word(p)
            if w & 1 and 0x100000 <= w < 0x693000:
                fn.thumb_calls.add(w & ~1)
            elif w in fn_of and 0x100000 <= w < 0x693000 and p not in fn.table_words:
                # a function pointer (callback, constructor): it needs a body even if nothing calls it
                h = code.data[w - 0x100000] | code.data[w - 0x100000 + 1] << 8
                if (code.word(w) >> 28) != 0xE and (h == 0x4770 or (h >> 9) == 0x5A):
                    fn.thumb_calls.add(w)
                else:
                    fn.calls.add(w)
        for p in sorted(fn.pool - fn.table_words):
            w = code.word(p)
            r = remap_word(w, fn_of)
            if r:
                body = body.replace("0x%08Xu;" % w, r + ";")
        # every function whose address the code takes (pool words, adr) needs a body
        for x in {int(v, 16) for v in re.findall(r"&func_([0-9A-F]{8})", body)}:
            if 0x100000 <= x < 0x693000 and x != s:
                h = code.data[x - 0x100000] | code.data[x - 0x100000 + 1] << 8
                if (code.word(x) >> 28) != 0xE and (h == 0x4770 or (h >> 9) == 0x5A or (h >> 8) == 0xB5):
                    fn.thumb_calls.add(x)
                else:
                    fn.calls.add(x)
        return body, fn
    def translate_ext(s, end, cls, bounds):
        """translate(); a guessed start inside the function cuts it short: extend past its jump table"""
        for _ in range(256):
            try:
                return translate(s, end, cls)
            except Unsupported as e:
                m = re.search(r"jump table entry \d+ -> ([0-9A-F]{8}) outside the function", str(e))
                tgt = int(m.group(1), 16) if m else 0
                if not (end <= tgt < 0x693000):
                    # starts found from the code may miss the next function's start, so the range runs
                    # on into data: end the function after its last return / branch before the failure
                    at = re.match(r"([0-9A-F]{8}):", str(e))
                    x = int(at.group(1), 16) if at else 0
                    if a.starts != "rom" or cls is not Fn or not (s < x <= end):
                        raise
                    t = (x - 4) & ~3
                    while t >= s and not discover._term(code.word(t)):
                        t -= 4
                    if t < s or t + 4 >= end:
                        raise
                    end = t + 4
                    continue
                j = bisect.bisect_right(bounds, tgt)
                end = bounds[j] if j < len(bounds) else 0x693000
        raise Unsupported("jump table: function end not found")

    for i, s in enumerate(starts):
        if s in native:
            continue
        end = starts[i + 1] if i + 1 < len(starts) else 0x693000
        try:
            body, fn = translate_ext(s, end, Fn, starts)
        except Unsupported as e:
            try:
                if re.search(r"coprocessor (?!1[01]\b|15\b)\d+|unconditional-space|ldm/stm with \^|to pc", str(e)):
                    body, fn = translate(s, end, ThumbFn)
                else:
                    raise
            except Unsupported as e2:
                failed[s] = str(e)
                continue
        bodies[s], calls_of[s] = body, fn.calls
        thumb_seeds |= fn.thumb_calls
    # call targets the function list does not know (reached only by bl): ARM functions of their own,
    # translated in turn until no new callee appears
    arm_seen = set()
    loose = set()
    if a.starts == "rom":
        # every other address a word points at that could start a function: translated too, so a pointer
        # gen_data.py leaves raw (it looked like a constant) still has a body (discover.loose_targets)
        loose = {x for x in discover.loose_targets(code.data) if not x & 1} - set(fn_of) - set(native)
        calls_of[-1] = loose
    while True:
        known = set(bodies) | set(failed) | set(native) | thumb_seeds
        new = sorted({c for cs in calls_of.values() for c in cs} - known - arm_seen)
        if not new:
            break
        allb = sorted(set(starts) | set(new))
        for s in new:
            arm_seen.add(s)
            k = bisect.bisect_right(allb, s)
            try:
                body, fn = translate_ext(s, allb[k] if k < len(allb) else 0x693000, Fn, allb)
                bodies[s], calls_of[s] = body, fn.calls
                thumb_seeds |= fn.thumb_calls
            except Unsupported as e:
                if s not in loose:   # a loose target that does not translate was most likely no function
                    failed[s] = str(e)
    calls_of.pop(-1, None)
    print("loose pointer targets: %d, translated %d" % (len(loose), len(loose & set(bodies))))
    bounds = sorted(set(starts) | thumb_seeds)
    # Thumb evidence (blx targets, odd pointers) wins over a failed ARM attempt at a guessed start
    thumb_failed = set()
    while thumb_seeds - set(bodies) - thumb_failed - set(native):
        s = min(thumb_seeds - set(bodies) - thumb_failed - set(native))
        k = bisect.bisect_right(bounds, s)
        try:
            body, fn = translate_ext(s, bounds[k] if k < len(bounds) else 0x693000, ThumbFn, bounds)
            bodies[s], calls_of[s] = body, fn.calls
            failed.pop(s, None)
            thumb_seeds |= fn.thumb_calls
        except Unsupported as e:
            thumb_failed.add(s)
            failed.setdefault(s, str(e))
    # native wrappers (native/wraps.txt) call the original body as func_<X>__decomp: translate it as fd_<X>
    wrapped = {}
    for line in open(os.path.join(ROOT, "native", "wraps.txt")):
        mm = re.match(r"\s*func_([0-9A-F]{8})\b", line)
        if not mm or int(mm.group(1), 16) not in native:
            continue
        s = int(mm.group(1), 16)
        k = bisect.bisect_right(starts, s)
        try:
            body, fn = translate_ext(s, starts[k] if k < len(starts) else 0x693000, Fn, starts)
        except Unsupported as e:
            print("wrapped body %08X not translated: %s" % (s, e))
            continue
        wrapped[s] = body.replace("void f_%08X(Ctx *ctx) {" % s, "void fd_%08X(Ctx *ctx) {" % s, 1)
        calls_of[0x80000000 | s] = fn.calls
    callees = set().union(*calls_of.values()) if calls_of else set()
    bridged = {c for c in callees if c in native}
    missing = sorted(c for c in callees if c not in bodies and c not in native)
    print("translated %d, failed %d, native %d (%d called), callees without a body %d   (%.0f s)"
          % (len(bodies), len(failed), len(native), len(bridged), len(missing), time.time() - t0))

    # prototypes: natives for bridges, decomp for entries
    bridges, nobridge = [], []
    for c in sorted(bridged):
        pr = proto(native[c], c)
        if pr:
            pr = pr + (ptr_params(native[c], c), param_names(native[c], c))
        (bridges if pr else nobridge).append((c, pr))
    # native code calls game functions through its own declarations ("int16_t *func_003D4C40(int16_t *,
    # int16_t *, int16_t *, int x, int y);"): when the decomp has no prototype, the entry takes the native
    # one, or a call with a 5th / float argument would lose it (the circle pad Y of 003D3800)
    decl_of = {}
    rx_decl = re.compile(r"^[ \t]*(?:extern\s+)?((?:const\s+)?[A-Za-z_][\w \t\*]*?\bfunc_([0-9A-F]{8})\s*\([^;{)]*\))\s*;", re.M)
    hdrs = []
    for d in ["native/include"] + [k for k in keep if os.path.isdir(os.path.join(ROOT, k))]:
        for base, _, fs in os.walk(os.path.join(ROOT, d)):
            hdrs += [os.path.join(base, f) for f in fs if f.endswith(".h")]
    for f in native_files + hdrs:
        for m in rx_decl.finditer(open(f, errors="replace").read()):
            decl_of.setdefault(int(m.group(2), 16), m.group(1) + " {")
    entries, generic, from_native = [], 0, 0
    for s in sorted(bodies):
        pr = proto(decomp_src(s), s)
        if (not pr or arm_slots(pr[0]) is None) and s in decl_of:
            pr = proto(decl_of[s], s)
            from_native += 1 if pr and arm_slots(pr[0]) is not None else 0
        if not pr or arm_slots(pr[0]) is None:
            pr, generic = ([0, 0, 0, 0], "w"), generic + 1
        entries.append((s, pr))
    print("bridges %d (no prototype: %d -> generic), entries %d (generic: %d, native declaration: %d)"
          % (len(bridges), len(nobridge), len(entries), generic, from_native))

    # ---------------------------------------------------------------- emit
    for f in os.listdir(OUT):
        if f.endswith((".c", ".o")):
            os.remove(os.path.join(OUT, f))
    allf = sorted(bodies)
    decl = "".join("void f_%08X(Ctx *ctx);\n" % f for f in sorted(set(allf) | bridged | set(missing)))
    head = '#include "recomp_rt.h"\n#include <stdlib.h>\n#include <string.h>\n' + decl
    files = []
    for k in range(0, len(allf), a.per_file):
        chunk = allf[k:k + a.per_file]
        p = os.path.join(OUT, "g%04d.c" % (k // a.per_file))
        with open(p, "w") as fh:
            fh.write(head)
            syms = set()
            for s in chunk:
                for w in re.findall(r"&(func_[0-9A-F]{8})", bodies[s]):
                    syms.add(w)
            fh.write("".join("void %s(void);\n" % s for s in sorted(syms)))
            for s in chunk:
                fh.write("\n" + bodies[s])
        files.append(p)
    if wrapped:
        p = os.path.join(OUT, "gwrap.c")
        with open(p, "w") as fh:
            fh.write(head)
            syms = {w for b in wrapped.values() for w in re.findall(r"&(func_[0-9A-F]{8})", b)}
            fh.write("".join("void %s(void);\n" % s for s in sorted(syms)))
            for s in sorted(wrapped):
                fh.write("\n" + wrapped[s])
        files.append(p)
    # bridges, entries, dispatch table, runtime
    out = [head, RUNTIME]
    # pointer arguments into the .code image (raw 3DS addresses) become host addresses for native code
    for c, pr in bridges + [(c, ([0, 0, 0, 0], "w", [True] * 4, None)) for c, _ in nobridge]:
        kinds, rk, ptrs, names = pr
        ptrs = ptrs or [False] * len(kinds)
        slots = pair_slots(kinds, names) or arm_slots(kinds)
        out.append("%s func_%08X(%s);" % (RTY[rk], c, ", ".join(CTY[x] for x in kinds) or "void"))
        args = []
        for i, (x, (sl, n)) in enumerate(zip(kinds, slots)):
            if x == 0 and i < len(ptrs) and ptrs[i]:
                v = "ctx->r[%d]" % n if sl == "r" else "RT_LD32(ctx->r[13] + %d)" % n
                args.append("(%s)RT_HOST(%s)" % (CTY[x], v))
            elif sl == "stk":
                args.append({6: "rt_f32(RT_LD32(ctx->r[13] + %d))" % n, 7: "rt_f64(ctx->r[13] + %d)" % n}.get(
                    x, "(%s)RT_LD32(ctx->r[13] + %d)" % (CTY[x], n)))
            elif sl == "r":
                args.append("(%s)ctx->r[%d]" % (CTY[x], n))
            elif sl == "s":
                args.append("ctx->fp.f[%d]" % n)
            else:
                args.append("ctx->fp.d[%d]" % n)
        call = "func_%08X(%s)" % (c, ", ".join(args))
        ret = {"v": "%s;" % call, "w": "ctx->r[0] = (uint32_t)%s;" % call, "f": "ctx->fp.f[0] = %s;" % call,
               "d": "ctx->fp.d[0] = %s;" % call,
               "q": "{ uint64_t q_ = %s; ctx->r[0] = (uint32_t)q_; ctx->r[1] = (uint32_t)(q_ >> 32); }" % call}[rk]
        out.append("void f_%08X(Ctx *ctx) { ctx->tail = 0; %s }" % (c, ret))
    for m in missing:   # called but neither translated nor native: report by address when reached
        out.append("void f_%08X(Ctx *ctx) { rt_missing(ctx, 0x%08Xu); }" % (m, m))
    for s in sorted(wrapped):
        pr = proto(decomp_src(s), s)
        if not pr or arm_slots(pr[0]) is None:
            pr = ([0, 0, 0, 0], "w")
        out.append("void fd_%08X(Ctx *ctx);" % s)
        entries.append((s, pr, "func_%08X__decomp" % s, "fd_%08X" % s))
    for e_ in entries:
        s, (kinds, rk) = e_[0], e_[1]
        ename, bname = (e_[2], e_[3]) if len(e_) > 2 else ("func_%08X" % s, "f_%08X" % s)
        slots = arm_slots(kinds)
        stk = max([n + (8 if x == 7 else 4) for x, (sl, n) in zip(kinds, slots) if sl == "stk"] or [0])
        stk = (stk + 7) & ~7
        params = ", ".join("%s a%d" % (CTY[x], i) for i, x in enumerate(kinds)) or "void"
        sets = ["c->r[13] -= %du;" % stk] if stk else []
        for i, (x, (sl, n)) in enumerate(zip(kinds, slots)):
            if sl == "stk":
                sets.append("memcpy((void *)(uintptr_t)(c->r[13] + %d), &a%d, sizeof a%d);" % (n, i, i))
            else:
                sets.append({"r": "c->r[%d] = (uint32_t)a%d;" % (n, i), "s": "c->fp.f[%d] = a%d;" % (n, i),
                             "d": "c->fp.d[%d] = a%d;" % (n, i)}[sl])
        get = {"v": "", "w": "return c->r[0];", "f": "return c->fp.f[0];", "d": "return c->fp.d[0];",
               "q": "return (uint64_t)c->r[1] << 32 | c->r[0];"}[rk]
        out.append("%s %s(%s) { Ctx *c = rt_enter(); t_entry = 0x%08Xu; %s %s(c); %s rt_leave(c); %s }"
                   % (RTY[rk], ename, params, s, " ".join(sets), bname, ("c->r[13] += %du;" % stk) if stk else "", get))
    # dispatch: host entry address -> translated body (sorted at start-up)
    out.append("static struct { uint32_t host; void (*fn)(Ctx *); } g_disp[] = {")
    out += ["  {(uint32_t)(uintptr_t)func_%08X, f_%08X}," % (s, s) for s in allf]
    out.append("};")
    # guest addresses (raw ARM / Thumb code addresses in registers or data) -> translated body
    out.append("static const struct { uint32_t addr; void (*fn)(Ctx *); } g_guest[] = {")
    out += ["  {0x%08Xu, f_%08X}," % (s, s) for s in allf]
    out.append("};")
    # misplaced decomp starts (gamecode.usa_start_fixes): data and natives still name func_<guess>
    for r, (e, g) in sorted(fixes.items()):
        if g != r and r in bodies and g not in bodies and g not in native:
            out.append('__asm__(".globl _func_%08X" "\\n" ".set _func_%08X, _func_%08X");' % (g, g, r))
    out.append(DISPATCH)
    p = os.path.join(OUT, "glue.c")
    open(p, "w").write("\n".join(out) + "\n")
    files.append(p)
    json.dump({"failed": {"%08X" % k: v for k, v in failed.items()}, "missing": ["%08X" % m for m in missing],
               "renames": {"%08X" % g: "%08X" % r for r, (e, g) in fixes.items() if g != r},
               "native_files": [os.path.relpath(f, ROOT).replace("\\", "/") for f in native_files],
               # every function with an entry (translated or native): gen_data.py --starts turns data
               # words holding one of these addresses into function pointers
               "starts": ["%08X" % s for s in sorted(set(bodies) | {n for n in native if 0x100000 <= n < 0x693000})]},
              open(os.path.join(OUT, "manifest.json"), "w"), indent=1)

    # ---------------------------------------------------------------- compile
    cc = targets.cc(a.target) + ["-O1", "-w", "-I", HERE,
                                 "-msse2", "-mfpmath=sse", "-ffp-contract=off", "-fpcc-struct-return"]

    def one(f):
        r = subprocess.run(cc + ["-c", f, "-o", f[:-2] + ".o"], capture_output=True, text=True)
        return f, r.returncode, r.stderr[-1500:]
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        res = list(ex.map(one, files))
    bad = [r for r in res if r[1]]
    for f, _, err in bad[:3]:
        sys.stderr.write("%s:\n%s\n" % (f, err))
    print("compiled %d files, %d failed   (total %.0f s)" % (len(res), len(bad), time.time() - t0))
    sys.exit(1 if bad else 0)


RUNTIME = r'''
static inline float rt_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline double rt_f64(uint32_t a) { double d; memcpy(&d, (void *)(uintptr_t)a, 8); return d; }
/* per thread: the guest context and a guest stack; nested entries (native -> game -> native -> game)
 * continue below the outer frame's sp (r13 is live in the shared Ctx) */
#define GSTACK (1024 * 1024)
static _Thread_local Ctx *t_ctx;
static _Thread_local uint32_t t_entry;   /* the game function last entered from C (diagnostics) */
uint32_t albw_tls(void);
void runtime_fatal(const char *fmt, ...);
static Ctx *rt_enter(void) {
    if (!t_ctx) {
        t_ctx = calloc(1, sizeof *t_ctx);
        uint8_t *stk = malloc(GSTACK);
        if (!t_ctx || !stk) runtime_fatal("recomp: no memory for a thread context");
        t_ctx->r[13] = (uint32_t)(uintptr_t)(stk + GSTACK - 64);
    }
    t_ctx->r[14] = 0xFEEDF00Du;   /* return to the C entry */
    t_ctx->tls = albw_tls();
    return t_ctx;
}
static void rt_leave(Ctx *c) { (void)c; }
void (*rt_guest_fn(uint32_t addr))(Ctx *);
void rt_jump(Ctx *ctx) {
    /* an indirect tail jump (bx rX / ldr pc / mov pc, rX to another function): run it, the caller
     * then returns to its own caller with lr unchanged */
    void (*f)(Ctx *) = rt_guest_fn(ctx->r[15]);
    if (f) { f(ctx); return; }
    if (ctx->r[15] < 0x01000000u)
        runtime_fatal("recomp: indirect jump to %08X (no translated function there; lr %08X, entered from C at %08X)",
                      ctx->r[15], ctx->r[14], t_entry);
    rt_call_indirect(ctx, ctx->r[15]);   /* a host function pointer (entry or native) */
}
uint64_t albw_os_system_tick(void);   /* native/sdk/os.c */
void rt_svc(Ctx *ctx, uint32_t n) {
    if (n == 0x28) {   /* GetSystemTick -> r0:r1 */
        uint64_t t = albw_os_system_tick();
        ctx->r[0] = (uint32_t)t; ctx->r[1] = (uint32_t)(t >> 32);
        return;
    }
    runtime_fatal("recomp: svc 0x%X reached in game code (lr %08X)", n, ctx->r[14]); }
void rt_missing(Ctx *ctx, uint32_t addr) {
    runtime_fatal("recomp: function %08X has no translation and no native replacement (lr %08X)", addr, ctx->r[14]);
}
'''

DISPATCH = r'''
static int disp_cmp(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}
static int g_disp_sorted;
void (*rt_guest_fn(uint32_t addr))(Ctx *) {
    addr &= ~1u;   /* Thumb bit */
    size_t lo = 0, hi = sizeof g_guest / sizeof *g_guest;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (g_guest[m].addr < addr) lo = m + 1; else hi = m;
    }
    return lo < sizeof g_guest / sizeof *g_guest && g_guest[lo].addr == addr ? g_guest[lo].fn : 0;
}
void rt_call_indirect(Ctx *ctx, uint32_t target) {
    size_t n = sizeof g_disp / sizeof *g_disp;
    if (!g_disp_sorted) { qsort(g_disp, n, sizeof *g_disp, disp_cmp); g_disp_sorted = 1; }
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (g_disp[m].host < target) lo = m + 1; else hi = m;
    }
    if (lo < n && g_disp[lo].host == target) { g_disp[lo].fn(ctx); return; }
    if (target < 0x01000000u) {   /* a raw 3DS code address */
        void (*f)(Ctx *) = rt_guest_fn(target);
        if (!f) runtime_fatal("recomp: indirect call to %08X (no translated function there; lr %08X)", target, ctx->r[14]);
        f(ctx);
        return;
    }
    /* a native function: r0-r3 + 4 stack words, result in r0 */
    uint32_t (*fn)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = (void *)(uintptr_t)target;
    uint32_t sp = ctx->r[13];
    ctx->r[0] = fn(ctx->r[0], ctx->r[1], ctx->r[2], ctx->r[3], RT_LD32(sp), RT_LD32(sp + 4), RT_LD32(sp + 8), RT_LD32(sp + 12));
}
'''

if __name__ == "__main__":
    main()
