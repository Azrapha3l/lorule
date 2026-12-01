#!/usr/bin/env python3
"""Recompiler phase 2: swap recompiled functions into the current (decomp-based) Windows build.

  python tools/recomp/swap.py ADDR [ADDR ...]   -> build/recomp/swap/swap.o (linked by link_pe.py --extra)

For each root address the call tree is translated (tools/recomp/translate.py, thumb.py). A callee
with a native implementation (native/*) is reached through a bridge (its C prototype: int / pointer
args in r0-r3, float s0-s15, double d0-d7, result from r0 / s0 / d0); a callee that cannot be
translated is reached through a bridge to its decomp function (decomp prototype); every other
callee is recompiled. Each root gets a C entry `func_<ADDR>` with the decomp prototype, a strong
definition that replaces the decomp's weak export for every caller.

The current build keeps the game's .rodata / .data / .bss copied to 0x30000000 / 0x30100000 /
0x30200000 (tools/gen_data.py --coff), not at their 3DS addresses: literal-pool words in those
ranges are remapped, and pool words that are function addresses become the host function
(&func_<ADDR>). Indirect calls (blx reg) call the host pointer with r0-r3 (generic bridge).
"""
import bisect
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, HERE)
import gamecode  # noqa: E402
import translate  # noqa: E402
from translate import Code, Fn, Unsupported  # noqa: E402



# argument kind of a C parameter declaration: 0 word, 1 u8, 2 s8, 3 u16, 4 s16, 5 bool, 6 float, 7 double;
# None = not passed in one word (64-bit, struct by value)
def ptype(prm):
    ty = re.sub(r"\b(const|volatile)\b", " ", prm).split()
    if "*" in prm or "&" in prm or not ty:
        return 0
    two, base = " ".join(ty[:2]), ty[0]
    if base in ("float", "f32"):
        return 6
    if base in ("double", "f64"):
        return 7
    if base == "bool":
        return 5
    if two == "signed char" or base in ("s8", "int8_t", "char"):
        return 2
    if two == "unsigned char" or base in ("u8", "uint8_t", "byte", "undefined1"):
        return 1
    if two == "unsigned short" or base in ("u16", "uint16_t", "ushort", "undefined2"):
        return 3
    if base in ("s16", "int16_t", "short"):
        return 4
    if base in ("long", "u64", "s64", "int64_t", "uint64_t") and "long long" in prm or base in ("u64", "s64", "int64_t", "uint64_t"):
        return None
    if re.match(r"^(Vec|Mtx|Quat|Color)", base):
        return None   # struct by value
    return 0

def arm_slots(kinds):
    """AAPCS-VFP slots: ('r', n) / ('s', n) / ('d', n) / ('stk', byte offset) per parameter."""
    out, nr, st, sfree = [], 0, 0, [True] * 16
    for k in kinds:
        if k == 6:
            i = next((i for i in range(16) if sfree[i]), None)
            if i is not None:
                sfree[i] = False
                out.append(("s", i))
                continue
        elif k == 7:
            i = next((i for i in range(0, 16, 2) if sfree[i] and sfree[i + 1]), None)
            if i is not None:
                sfree[i] = sfree[i + 1] = False
                out.append(("d", i // 2))
                continue
        elif nr < 4:
            out.append(("r", nr))
            nr += 1
            continue
        if k == 7:
            st = (st + 7) & ~7
        out.append(("stk", st))
        st += 8 if k == 7 else 4
    return out

OUT = os.path.join(ROOT, "build", "recomp", "swap")
TOOLCHAIN = os.path.join(ROOT, "build", "toolchains", "llvm-mingw-20261117-ucrt-x86_64", "bin")
RO, DATA, BSS, END = 0x693000, 0x6FF000, 0x6FF000 + 0x289F0, 0x6FF000 + 0x289F0 + 0x87A44
FIXED = {RO: 0x30000000, DATA: 0x30100000, BSS: 0x30200000}
NATIVE_DIRS = ["sdk", "audio", "runtime", "render", "game", "robust", "gameplay", "compilefix", "framework", "core", "route", "hot"]
CTY = {0: "uint32_t", 1: "uint8_t", 2: "int8_t", 3: "uint16_t", 4: "int16_t", 5: "_Bool", 6: "float", 7: "double"}


def remap_word(w, fn_of):
    for base, end in ((RO, DATA), (DATA, BSS), (BSS, END)):
        if base <= w < end:
            return "0x%08Xu" % (FIXED[base] + w - base)
    if w in fn_of:
        return "(uint32_t)(uintptr_t)&%s" % fn_of[w]
    return None


def proto(src, addr):
    """(param kinds, return kind) from a C definition of func_<addr> in src, or None."""
    a = "%08X" % addr
    m = re.search(r'^[ \t]*(?:static\s+|inline\s+|extern\s+"C"\s+)*((?:const\s+)?[A-Za-z_][\w\s\*]*?)\s*\bfunc_%s\s*\(([^;{)]*)\)\s*\{' % a,
                  src, re.M)
    if not m:
        return None
    ret, params = m.group(1).strip(), m.group(2).strip()
    plist = [] if params in ("", "void") else [x.strip() for x in params.split(",")]
    kinds = [ptype(p) for p in plist]
    if None in kinds or "..." in params:
        return None
    rt = re.sub(r"\b(static|inline|extern|const|volatile|unsigned|signed|struct)\b", " ", ret).split()
    if "*" in ret:
        rk = "w"
    elif not rt or rt[-1] == "void":
        rk = "v"
    elif rt[-1] in ("float", "f32"):
        rk = "f"
    elif rt[-1] in ("double", "f64"):
        rk = "d"
    elif rt[-1] in ("u64", "s64", "uint64_t", "int64_t", "undefined8", "ulonglong", "longlong") or "long long" in ret:
        rk = "q"
    elif re.match(r"^(Vec|Mtx|Quat|Color)", rt[-1]):
        return None
    else:
        rk = "w"
    return kinds, rk


def main():
    roots = [int(x, 16) for x in sys.argv[1:]]
    os.makedirs(OUT, exist_ok=True)
    code = Code(open(os.path.join(ROOT, "build", "rom", "usa_code.bin"), "rb").read())
    fn_of = gamecode.function_symbols("usa", os.path.join(ROOT, "decomp"))
    starts = sorted(fn_of)
    # native definitions: address -> source text
    native = {}
    for d in NATIVE_DIRS:
        base = os.path.join(ROOT, "native", d)
        for f in os.listdir(base) if os.path.isdir(base) else []:
            if f.endswith(".c"):
                text = open(os.path.join(base, f), errors="replace").read()
                for m in re.finditer(r"^[A-Za-z_][\w \t\*]*\bfunc_([0-9A-F]{8})\s*\([^;{]*\)\s*\{", text, re.M):
                    native.setdefault(int(m.group(1), 16), text)
    jobs = {int(a[0], 16): p for p, a in json.load(open(os.path.join(ROOT, "decomp", "jobs.json"))) if len(a) == 1}

    def decomp_src(addr):
        p = jobs.get(addr)
        try:
            return open(os.path.join(ROOT, "build", "decomp-windows", p), errors="replace").read() if p else ""
        except OSError:
            return ""

    orig_word = translate.Code.word
    recompiled, bridges, todo = {}, {}, list(roots)
    while todo:
        f = todo.pop()
        if f in recompiled or f in bridges:
            continue
        if f in native and f not in roots:
            bridges[f] = ("native", proto(native[f], f))
            continue
        i = bisect.bisect_right(starts, f)
        fn = Fn(code, f, starts[i] if i < len(starts) else f + 0x1000)
        try:
            body = fn.translate()
        except Unsupported as e:
            if f in roots:
                sys.exit("swap: root %08X does not translate: %s" % (f, e))
            bridges[f] = ("decomp", proto(decomp_src(f), f))
            continue
        # literal-pool words: remap game-data / function addresses for this build
        for p in sorted(fn.pool - fn.table_words):
            w = code.word(p)
            r = remap_word(w, fn_of)
            if r:
                body = body.replace("0x%08Xu;" % w, r + ";")
        recompiled[f] = (body, fn)
        todo += sorted(fn.calls)
    print("swap: %d recompiled, %d bridged (%s)" % (len(recompiled), len(bridges),
          ", ".join("%08X %s" % (k, v[0]) for k, v in sorted(bridges.items()))))
    bad = [k for k, v in bridges.items() if v[1] is None]
    if bad:
        sys.exit("swap: no usable prototype for bridged callee(s): %s" % " ".join("%08X" % k for k in bad))

    out = ['#include "recomp_rt.h"', "#include <stdlib.h>", "#include <string.h>", "",
           "/* phase 2 swap: generated by tools/recomp/swap.py */"]
    syms = set()
    for f in recompiled:
        for p in recompiled[f][1].pool:
            w = code.word(p)
            if w in fn_of and not (RO <= w < END):
                syms.add(fn_of[w])
    out += ["void %s(void);" % s for s in sorted(syms - {"func_%08X" % r for r in roots})]
    out += ["void f_%08X(Ctx *ctx);" % f for f in sorted(set(recompiled) | set(bridges))]
    # bridges: recompiled -> native / decomp C function
    for f, (kind, (kinds, rk)) in sorted(bridges.items()):
        slots = arm_slots(kinds)
        rty = {"v": "void", "w": "uint32_t", "f": "float", "d": "double", "q": "uint64_t"}[rk]
        out.append("%s func_%08X(%s);" % (rty, f, ", ".join(CTY[k] for k in kinds) or "void"))
        args = []
        nst = 0
        for k, (s, n) in zip(kinds, slots):
            if s == "stk":
                args.append({6: "rt_f32(RT_LD32(ctx->r[13] + %d))" % n, 7: "rt_f64(ctx->r[13] + %d)" % n}.get(
                    k, "(%s)RT_LD32(ctx->r[13] + %d)" % (CTY[k], n)))
            elif s == "r":
                args.append("(%s)ctx->r[%d]" % (CTY[k], n))
            elif s == "s":
                args.append("ctx->fp.f[%d]" % n)
            else:
                args.append("ctx->fp.d[%d]" % n)
        call = "func_%08X(%s)" % (f, ", ".join(args))
        ret = {"v": "%s;" % call, "w": "ctx->r[0] = (uint32_t)%s;" % call, "f": "ctx->fp.f[0] = %s;" % call,
               "d": "ctx->fp.d[0] = %s;" % call,
               "q": "{ uint64_t q_ = %s; ctx->r[0] = (uint32_t)q_; ctx->r[1] = (uint32_t)(q_ >> 32); }" % call}[rk]
        out.append("void f_%08X(Ctx *ctx) { %s }   /* -> %s */" % (f, ret, kind))
    # recompiled bodies
    for f in sorted(recompiled):
        out.append(recompiled[f][0])
    # entries: decomp prototype -> recompiled
    out.append(RUNTIME)
    for r in roots:
        pr = proto(decomp_src(r), r)
        if not pr:
            sys.exit("swap: no decomp prototype for root %08X" % r)
        kinds, rk = pr
        slots = arm_slots(kinds)
        rty = {"v": "void", "w": "uint32_t", "f": "float", "d": "double", "q": "uint64_t"}[rk]
        params = ", ".join("%s a%d" % (CTY[k], i) for i, k in enumerate(kinds)) or "void"
        stk = max([n + (8 if k == 7 else 4) for k, (s, n) in zip(kinds, slots) if s == "stk"] or [0])
        stk = (stk + 7) & ~7
        sets = ["c->r[13] -= %du;" % stk] if stk else []
        for i, (k, (s, n)) in enumerate(zip(kinds, slots)):
            if s == "stk":
                sets.append("memcpy((void *)(uintptr_t)(c->r[13] + %d), &a%d, sizeof a%d);" % (n, i, i))
                continue
            sets.append({"r": "c->r[%d] = (uint32_t)a%d;" % (n, i), "s": "c->fp.f[%d] = a%d;" % (n, i),
                         "d": "c->fp.d[%d] = a%d;" % (n, i)}[s])
        restore = ("c->r[13] += %du;" % stk) if stk else ""
        get = {"v": "", "w": "return c->r[0];", "f": "return c->fp.f[0];", "d": "return c->fp.d[0];",
               "q": "return (uint64_t)c->r[1] << 32 | c->r[0];"}[rk]
        out.append("%s func_%08X(%s) {\n  Ctx *c = rt_enter();\n  %s\n  f_%08X(c);\n  %s\n  rt_leave(c);\n  %s\n}"
                   % (rty, r, params, " ".join(sets), r, restore, get))
    open(os.path.join(OUT, "swap.c"), "w").write("\n".join(out) + "\n")
    cc = [os.path.join(TOOLCHAIN, "clang.exe"), "--target=i686-w64-windows-gnu", "-O1", "-w", "-I", HERE,
          "-msse2", "-mfpmath=sse", "-ffp-contract=off", "-fpcc-struct-return", "-c", os.path.join(OUT, "swap.c"),
          "-o", os.path.join(OUT, "swap.o")]
    r = subprocess.run(cc, capture_output=True, text=True)
    if r.returncode:
        sys.exit("swap: compile failed\n" + r.stderr[-3000:])
    print("swap: wrote %s" % os.path.join(OUT, "swap.o"))


RUNTIME = r'''
static inline float rt_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline double rt_f64(uint32_t a) { double d; memcpy(&d, (void *)(uintptr_t)a, 8); return d; }
/* per-thread context + guest stack; nested entries (native -> recompiled -> native -> recompiled)
 * continue below the outer frame's stack pointer */
#define GSTACK (256 * 1024)
static _Thread_local Ctx *t_ctx;
static _Thread_local int t_depth;
uint32_t albw_tls(void);
static Ctx *rt_enter(void) {
    if (!t_ctx) {
        t_ctx = calloc(1, sizeof *t_ctx);
        uint8_t *stk = malloc(GSTACK);
        t_ctx->r[13] = (uint32_t)(uintptr_t)(stk + GSTACK - 64);
    }
    t_depth++;
    t_ctx->r[14] = 0xFEEDF00Du;   /* return to the C entry */
    t_ctx->tls = albw_tls();
    return t_ctx;
}
static void rt_leave(Ctx *c) { (void)c; t_depth--; }
void rt_jump(Ctx *ctx) { (void)ctx; }
void rt_call_indirect(Ctx *ctx, uint32_t target) {
    /* a host function pointer (vtable / callback in the relocated game data): r0-r3 + 4 stack words */
    uint32_t (*fn)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = (void *)(uintptr_t)target;
    uint32_t sp = ctx->r[13];
    ctx->r[0] = fn(ctx->r[0], ctx->r[1], ctx->r[2], ctx->r[3], RT_LD32(sp), RT_LD32(sp + 4), RT_LD32(sp + 8), RT_LD32(sp + 12));
}
void rt_svc(Ctx *ctx, uint32_t n) { (void)ctx; (void)n; abort(); }
'''

if __name__ == "__main__":
    main()
