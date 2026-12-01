#!/usr/bin/env python3
"""Recompiler differential test (phase 1): translated functions vs the compiled decomp, with
float / double arguments and results and with calls (each function tested with its whole callee
tree translated; the decomp side calls its own compiled callees).

  python tools/recomp/difftest.py [--max N] [--trials T] [--leaf-only] [--int-only]

Candidates: hand-matched decomp sources (not Ghidra-derived) whose function, and every function it
calls (transitively, at most --tree functions), translate, with <= 4 parameters (int / pointer /
narrow int / bool / float / double), no indirect calls and no literal-pool word that is a game
address. Arguments follow the ARM hard-float convention on the translated side (ints r0-r3, floats
s0-s15 with back-filling, doubles d0-d7) and are typed C arguments on the decomp side. Results:
integers by their width, float / double bitwise (any NaN equals any NaN). Both sides run with
flush-to-zero + denormals-are-zero (the 3DS runs the VFP in RunFast mode). Writes
build/recomp/difftest/ (C, exe, report.txt).
"""
import argparse
import bisect
import json
import os
import queue
import re
import subprocess
import sys
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, HERE)
import gamecode  # noqa: E402
from coff_sym import Coff  # noqa: E402
from translate import Code, Fn, Unsupported  # noqa: E402

OUT = os.path.join(ROOT, "build", "recomp", "difftest")
TOOLCHAIN = os.path.join(ROOT, "build", "toolchains", "llvm-mingw-20261117-ucrt-x86_64", "bin")
GAME_LO, GAME_HI = 0x100000, 0x7B0000
# parameter kinds: 0 word / pointer, 1 u8, 2 s8, 3 u16, 4 s16, 5 bool, 6 float, 7 double
CTYPE = {0: "uint32_t", 1: "uint8_t", 2: "int8_t", 3: "uint16_t", 4: "int16_t", 5: "_Bool", 6: "float", 7: "double"}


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


def signature(src, addr):
    """([param kinds], return kind) or None. Return kind: 0 void, 8/16/32 integer bits, 'f', 'd'."""
    a = "%08X" % addr
    rx = re.compile(r'^[ \t]*(?:static\s+|inline\s+|extern\s+"C"\s+)*((?:const\s+)?[A-Za-z_][\w\s\*&<>]*?)\s*\b([\w:<>]*?(?:%s|%s)\w*)\s*\(([^;{)]*)\)\s*(?:const\s*)?\{'
                    % (a, a.lstrip("0")), re.M | re.I)
    m = rx.search(src)
    if not m:
        return None
    ret, name, params = m.group(1).strip(), m.group(2), m.group(3).strip()
    plist = [] if params in ("", "void") else [x.strip() for x in params.split(",")]
    kinds = [ptype(p) for p in plist]
    if None in kinds:
        return None
    if "::" in name and not re.search(r"\bstatic\b", m.group(0)):
        kinds.insert(0, 0)
    rt = re.sub(r"\b(static|inline|extern|const|volatile|virtual|unsigned|signed)\b", " ", ret).split()
    if "&" in ret or "*" in ret:
        rk = 32
    elif not rt or rt[-1] == "void":
        rk = 0
    elif rt[-1] in ("float", "f32"):
        rk = "f"
    elif rt[-1] in ("double", "f64"):
        rk = "d"
    elif rt[-1] in ("bool", "u8", "s8", "char", "uint8_t", "int8_t", "byte", "undefined1"):
        rk = 8
    elif rt[-1] in ("u16", "s16", "short", "uint16_t", "int16_t", "ushort", "undefined2"):
        rk = 16
    elif re.match(r"^(u64|s64|int64_t|uint64_t|Vec\w*|Mtx\w*|Quat\w*|Color\w*)$", rt[-1]) or "long long" in ret:
        return None
    else:
        rk = 32
    if len([k for k in kinds if k != 7]) + 2 * kinds.count(7) > 8:
        return None
    return kinds, rk


def arm_slots(kinds):
    """AAPCS-VFP: ('r', n) / ('s', n) / ('d', n) per parameter, or None if it needs the stack."""
    out, nr, sfree = [], 0, [True] * 16
    for k in kinds:
        if k in (6, 7):
            if k == 6:
                i = next((i for i in range(16) if sfree[i]), None)
                if i is None:
                    return None
                sfree[i] = False
                out.append(("s", i))
            else:
                i = next((i for i in range(0, 16, 2) if sfree[i] and sfree[i + 1]), None)
                if i is None:
                    return None
                sfree[i] = sfree[i + 1] = False
                out.append(("d", i // 2))
        else:
            if nr >= 4:
                return None
            out.append(("r", nr))
            nr += 1
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--max", type=int, default=5000)
    ap.add_argument("--trials", type=int, default=128)
    ap.add_argument("--tree", type=int, default=40, help="most functions in a call tree")
    ap.add_argument("--leaf-only", action="store_true")
    ap.add_argument("--int-only", action="store_true")
    a = ap.parse_args()
    os.makedirs(OUT, exist_ok=True)
    code = Code(open(os.path.join(ROOT, "build", "rom", "usa_code.bin"), "rb").read())
    starts = sorted(gamecode.function_symbols("usa", os.path.join(ROOT, "decomp")))
    report = json.load(open(os.path.join(ROOT, "build", "decomp-windows", "report.json")))
    obj_by_path = {}
    for o in report["objects"]:
        m = re.search(r"obj[\\/](.+)\.final\.obj$", o)
        if m:
            obj_by_path[m.group(1).replace("\\", "/")] = o
    jobs = json.load(open(os.path.join(ROOT, "decomp", "jobs.json")))
    matched = {}   # addr -> (path, object)
    for path, addrs in jobs:
        if path.startswith("ghidra_fallback/") or "/nonmatching/" in path or len(addrs) != 1 or path not in obj_by_path:
            continue
        matched[int(addrs[0], 16)] = (path, obj_by_path[path])

    cache = {}

    def translated(addr):
        """(Fn, C text) or an error string, cached."""
        if addr in cache:
            return cache[addr]
        i = bisect.bisect_right(starts, addr)
        end = starts[i] if i < len(starts) else addr + 0x400
        fn = Fn(code, addr, end)
        try:
            body = fn.translate()
            res = (fn, body)
            if any(GAME_LO <= code.word(p) < GAME_HI for p in fn.pool - fn.table_words):
                res = "game address in its pool"
            elif "rt_call_indirect" in body:
                res = "indirect call"
        except Unsupported as e:
            res = "unsupported: " + re.sub(r"[0-9A-F]{8}", "X", str(e))[:60]
        cache[addr] = res
        return res

    def tree(root):
        """every function root reaches (root first) or an error string."""
        seen, todo = [], [root]
        while todo:
            f = todo.pop()
            if f in seen:
                continue
            t = translated(f)
            if isinstance(t, str):
                return "callee %s" % t if f != root else t
            if f != root and f not in matched:
                return "callee without a matched decomp object"
            seen.append(f)
            if len(seen) > a.tree:
                return "call tree too large"
            todo += sorted(t[0].calls)
        return seen

    picked, why = [], {}
    exports = {}
    for addr in sorted(matched):
        path, obj = matched[addr]
        try:
            src = open(os.path.join(ROOT, "build", "decomp-windows", path), errors="replace").read()
        except OSError:
            continue
        sig = signature(src, addr)
        slots = arm_slots(sig[0]) if sig else None
        if not sig or slots is None:
            why["signature"] = why.get("signature", 0) + 1
            continue
        if a.int_only and (sig[1] in ("f", "d") or any(k in (6, 7) for k in sig[0])):
            continue
        t = tree(addr)
        if isinstance(t, str):
            why[t] = why.get(t, 0) + 1
            continue
        if a.leaf_only and len(t) > 1:
            continue
        # the symbols each side calls: decomp exports func_X (or func_X__impl for returns-this)
        bad = False
        for f in t:
            o = matched[f][1]
            if o not in exports:
                exports[o] = Coff(o).externals()
            if "_func_%08X" % f not in exports[o]:
                bad = True   # returns-this (__impl) or missing: the decomp side cannot call it directly
        if bad:
            why["returns-this export in the tree"] = why.get("returns-this export in the tree", 0) + 1
            continue
        picked.append((addr, sig, slots, t, path))
        if len(picked) >= a.max:
            break
    print("candidates: %d (non-leaf %d, float %d)   skipped: %s" % (
        len(picked), sum(1 for p in picked if len(p[3]) > 1),
        sum(1 for p in picked if p[1][1] in ("f", "d") or any(k in (6, 7) for k in p[1][0])),
        ", ".join("%s %d" % kv for kv in sorted(why.items(), key=lambda x: -x[1])[:10])))

    funcs = sorted({f for p in picked for f in p[3]})
    with open(os.path.join(OUT, "recomp.c"), "w") as fh:
        fh.write('#include "recomp_rt.h"\n\n')
        fh.write("".join("void f_%08X(Ctx *ctx);\n" % f for f in funcs))
        for f in funcs:
            fh.write("\n" + cache[f][1])
    with open(os.path.join(OUT, "harness.c"), "w") as fh:
        fh.write(HEAD)
        for k, (addr, (kinds, rk), slots, t, path) in enumerate(picked):
            rty = {0: "void", 8: "uint32_t", 16: "uint32_t", 32: "uint32_t", "f": "float", "d": "double"}[rk]
            ptys = ", ".join(CTYPE[x] for x in kinds) or "void"
            fh.write("void f_%08X(Ctx *);\n" % addr)
            fh.write("%s func_%08X(%s);\n" % (rty, addr, ptys))
            args = []
            for i, x in enumerate(kinds):
                if x == 6:
                    args.append("rt_f32(ia[%d])" % (2 * i))
                elif x == 7:
                    args.append("rt_f64(ia[%d], ia[%d])" % (2 * i, 2 * i + 1))
                else:
                    args.append("(%s)ia[%d]" % (CTYPE[x], 2 * i))
            call = "func_%08X(%s)" % (addr, ", ".join(args))
            if rk == 0:
                body = "%s; *ret = 0;" % call
            elif rk == "f":
                body = "float r = %s; uint32_t u; memcpy(&u, &r, 4); *ret = u;" % call
            elif rk == "d":
                body = "double r = %s; memcpy(ret, &r, 8);" % call
            else:
                body = "*ret = (uint32_t)%s;" % call
            fh.write("static void dcall_%d(const uint32_t *ia, uint64_t *ret) { %s }\n" % (k, body))
            sets = []
            for i, (kind, n) in enumerate(slots):
                if kind == "r":
                    sets.append("c->r[%d] = ia[%d];" % (n, 2 * i))
                elif kind == "s":
                    sets.append("c->fp.u[%d] = ia[%d];" % (n, 2 * i))
                else:
                    sets.append("c->fp.u[%d] = ia[%d]; c->fp.u[%d] = ia[%d];" % (2 * n, 2 * i, 2 * n + 1, 2 * i + 1))
            get = {0: "0", 8: "c->r[0]", 16: "c->r[0]", 32: "c->r[0]", "f": "c->fp.u[0]",
                   "d": "((uint64_t)c->fp.u[1] << 32 | c->fp.u[0])"}[rk]
            fh.write("static void rset_%d(Ctx *c, const uint32_t *ia) { %s }\n" % (k, " ".join(sets)))
            fh.write("static uint64_t rget_%d(Ctx *c) { return %s; }\n" % (k, get))
        fh.write("static const Test tests[] = {\n")
        for k, (addr, (kinds, rk), slots, t, path) in enumerate(picked):
            kk = (kinds + [0, 0, 0, 0])[:4]
            rcode = {0: 0, 8: 8, 16: 16, 32: 32, "f": 100, "d": 101}[rk]
            fh.write('  {0x%08X, dcall_%d, f_%08X, rset_%d, rget_%d, %d, %d, %d, "%s", {%d, %d, %d, %d}},\n'
                     % (addr, k, addr, k, k, len(kinds), rcode, len(t), path, *kk))
        fh.write("};\n")
        fh.write(MAIN.replace("@TRIALS@", str(a.trials)))
    rsp = os.path.join(OUT, "objs.rsp")
    with open(rsp, "w") as fh:
        fh.write("\n".join('"%s"' % matched[f][1].replace("\\", "/") for f in funcs if f in matched))
    cc = [os.path.join(TOOLCHAIN, "clang.exe"), "--target=i686-w64-windows-gnu", "-O1", "-w", "-I", HERE,
          "-msse2", "-mfpmath=sse", "-ffp-contract=off"]
    # the decomp calls some callees by C++ / ad-hoc names: the link's aliases (tools/link_pe.py)
    with open(rsp, "a") as fh:
        seen = set()
        for f in ("native/symbol_aliases.txt", "native/symbol_aliases_manual.txt"):
            fp = os.path.join(ROOT, f)
            if os.path.exists(fp):
                for line in open(fp):
                    q = line.split("#", 1)[0].split()
                    if len(q) >= 2 and q[0] not in seen:
                        seen.add(q[0])
                        fh.write("\n-Wl,--Xlink=-alternatename:_%s=_%s" % (q[0], q[1]))
    exe = os.path.join(OUT, "difftest.exe")
    r = subprocess.run(cc + [os.path.join(OUT, "harness.c"), os.path.join(OUT, "recomp.c"), "@" + rsp, "-o", exe,
                             "-Wl,--Xlink=-force:unresolved", "-Wl,--allow-multiple-definition"],
                       capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr[-5000:])
        sys.exit("difftest: build failed")
    lines = run_restartable(exe, picked)
    open(os.path.join(OUT, "report.txt"), "w").write("\n".join(lines) + "\n")
    print("\n".join(l for l in lines if not l.startswith("ok ")))


def run_restartable(exe, picked, quiet=15):
    out, start = [], 0
    while start < len(picked):
        p = subprocess.Popen([exe, str(start)], stdout=subprocess.PIPE, text=True)
        q = queue.Queue()
        threading.Thread(target=lambda: [q.put(l) for l in p.stdout] + [q.put(None)], daemon=True).start()
        cur, side, done = start, "?", False
        while True:
            try:
                l = q.get(timeout=quiet)
            except queue.Empty:
                p.kill()
                out.append("HANG %08X %s (%s side first)" % (picked[cur][0], picked[cur][4],
                                                             "decomp" if side == "D" else "recompiled"))
                start = cur + 1
                break
            if l is None:
                done = True
                break
            l = l.rstrip("\n")
            if l.startswith("begin "):
                cur = int(l.split()[1])
            elif l in ("D", "R"):
                side = l
            else:
                out.append(l)
        if done:
            break
    ok = sum(1 for l in out if l.startswith("ok "))
    bad = [l for l in out if l.startswith("MISMATCH")]
    hung = sum(1 for l in out if l.startswith("HANG"))
    out = [l for l in out if not l.startswith("phase")]
    fl = sum(1 for l in bad if " float" in l)
    out.append("difftest: %d functions, %d match, %d mismatch (%d with float), %d hang"
               % (len(picked), ok, len(bad), fl, hung))
    return out


HEAD = r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
#include "recomp_rt.h"
typedef struct {
    uint32_t addr; void (*dcall)(const uint32_t *, uint64_t *); void (*r)(Ctx *);
    void (*rset)(Ctx *, const uint32_t *); uint64_t (*rget)(Ctx *);
    int nargs, ret, tree; const char *src; int kind[4];
} Test;
static inline float rt_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline double rt_f64(uint32_t lo, uint32_t hi) { uint64_t u = (uint64_t)hi << 32 | lo; double d; memcpy(&d, &u, 8); return d; }

static void *volatile g_jb[5];
static volatile int g_in, g_fault;
static LONG WINAPI veh(EXCEPTION_POINTERS *ep) {
    if (!g_in) return EXCEPTION_CONTINUE_SEARCH;
    g_fault = (int)ep->ExceptionRecord->ExceptionCode;
    g_in = 0;
    _mm_setcsr(_mm_getcsr() | 0x8040);
    __builtin_longjmp((void **)g_jb, 1);
}
void rt_jump(Ctx *ctx) { (void)ctx; g_fault = 0x4A4D5021; g_in = 0; __builtin_longjmp((void **)g_jb, 1); }
void rt_call_indirect(Ctx *ctx, uint32_t t) { (void)ctx; (void)t; g_fault = 0x43414C4C; g_in = 0; __builtin_longjmp((void **)g_jb, 1); }

#define BUF 0x10000
static uint8_t *buf, *snap, *after_d;
static uint8_t gstack[0x20000] __attribute__((aligned(16)));
static uint32_t rng = 12345;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static uint32_t rnd_float(void) {
    float f;
    switch (rnd() % 6) {
    case 0: f = 0.0f; break;
    case 1: f = (float)((int)(rnd() % 2001) - 1000) / 8.0f; break;
    case 2: f = (float)((int)(rnd() % 20001) - 10000) / 37.0f; break;
    case 3: f = 1.0f; break;
    case 4: { uint32_t u = rnd(); memcpy(&f, &u, 4); if (f != f) f = 2.5f; } break;
    default: f = (float)((int)(rnd() % 200001) - 100000) * 0.001f; break;
    }
    uint32_t u; memcpy(&u, &f, 4); return u;
}
'''

MAIN = r'''
static __attribute__((noinline)) int run_d(const Test *t, const uint32_t *ia, uint64_t *ret) {
    g_fault = 0;
    if (__builtin_setjmp((void **)g_jb) == 0) {
        g_in = 1;
        t->dcall(ia, ret);
        g_in = 0;
    }
    return g_fault;
}
static __attribute__((noinline)) int run_r(const Test *t, const uint32_t *ia, uint64_t *ret) {
    static Ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    for (int i = 4; i < 13; i++) ctx.r[i] = 0xBAD00000u + i;
    ctx.r[13] = (uint32_t)(uintptr_t)(gstack + sizeof gstack - 64);
    ctx.r[14] = 0xFEEDF00Du;
    t->rset(&ctx, ia);
    g_fault = 0;
    if (__builtin_setjmp((void **)g_jb) == 0) {
        g_in = 1;
        t->r(&ctx);
        g_in = 0;
        *ret = t->rget(&ctx);
    }
    return g_fault;
}
static int fsame(uint64_t a, uint64_t b, int dbl) {
    if (dbl) {
        int na = ((a >> 52) & 0x7FF) == 0x7FF && (a & 0xFFFFFFFFFFFFFull), nb = ((b >> 52) & 0x7FF) == 0x7FF && (b & 0xFFFFFFFFFFFFFull);
        return na && nb ? 1 : a == b;
    }
    uint32_t x = (uint32_t)a, y = (uint32_t)b;
    int na = (x & 0x7F800000u) == 0x7F800000u && (x & 0x7FFFFF), nb = (y & 0x7F800000u) == 0x7F800000u && (y & 0x7FFFFF);
    return na && nb ? 1 : x == y;
}

int main(int argc, char **argv) {
    AddVectoredExceptionHandler(1, veh);
    _mm_setcsr(_mm_getcsr() | 0x8040);   /* flush-to-zero + denormals-are-zero: the 3DS RunFast mode */
    int start = argc > 1 ? atoi(argv[1]) : 0;
    buf = VirtualAlloc(NULL, BUF, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    snap = malloc(BUF); after_d = malloc(BUF);
    int nt = (int)(sizeof tests / sizeof *tests);
    for (int k = start; k < nt; k++) {
        const Test *t = &tests[k];
        printf("begin %d\n", k); fflush(stdout);
        int bad = 0, crashes = 0;
        char first[300] = "";
        for (int trial = 0; trial < @TRIALS@; trial++) {
            for (int i = 0; i < BUF; i++) buf[i] = (uint8_t)rnd();
            if (trial % 4 == 1) for (int i = 0; i < BUF; i++) buf[i] = (uint8_t)(rnd() % 4);
            if (trial % 4 == 2) memset(buf, 0, BUF);
            if (trial % 4 == 3) for (int i = 0; i < BUF; i += 4) { uint32_t u = rnd_float(); memcpy(buf + i, &u, 4); }
            uint32_t ia[8];
            for (int i = 0; i < 4; i++) {
                uint32_t kind = (trial < 8) ? (uint32_t)(trial >> 1) % 3 : rnd() % 3;
                uint32_t v = kind == 0 ? (uint32_t)(uintptr_t)buf + 0x4000 + (rnd() % 0x4000 & ~3u)
                           : kind == 1 ? rnd() % 64 : rnd();
                switch (t->kind[i]) {
                case 1: v &= 0xFF; break;
                case 2: v = (uint32_t)(int32_t)(int8_t)v; break;
                case 3: v &= 0xFFFF; break;
                case 4: v = (uint32_t)(int32_t)(int16_t)v; break;
                case 5: v &= 1; break;
                case 6: v = rnd_float(); break;
                case 7: { double d = rt_f32(rnd_float()); uint64_t u; memcpy(&u, &d, 8); v = (uint32_t)u; ia[2 * i + 1] = (uint32_t)(u >> 32); } break;
                }
                ia[2 * i] = v;
                if (t->kind[i] != 7) ia[2 * i + 1] = 0;
            }
            memcpy(snap, buf, BUF);
            uint64_t rd = 0, rr = 0;
            printf("D\n"); fflush(stdout);
            int fd = run_d(t, ia, &rd);
            memcpy(after_d, buf, BUF);
            memcpy(buf, snap, BUF);
            printf("R\n"); fflush(stdout);
            int fr = run_r(t, ia, &rr);
            int retok;
            if (t->ret == 100 || t->ret == 101) retok = fsame(rd, rr, t->ret == 101);
            else {
                uint32_t mask = t->ret == 0 ? 0 : t->ret == 8 ? 0xFF : t->ret == 16 ? 0xFFFF : 0xFFFFFFFF;
                retok = ((uint32_t)rd & mask) == ((uint32_t)rr & mask);
            }
            int same = (fd != 0) == (fr != 0) && (fd || (retok && !memcmp(after_d, buf, BUF)));
            if (fd && fr) crashes++;
            if (!same) {
                if (!bad) {
                    int off = -1;
                    for (int i = 0; i < BUF && !fd && !fr; i++) if (after_d[i] != buf[i]) { off = i; break; }
                    snprintf(first, sizeof first, "args %08X %08X %08X %08X: decomp ret %08llX fault %X | recomp ret %08llX fault %X | mem diff at %d",
                             ia[0], ia[2], ia[4], ia[6], (unsigned long long)rd, fd, (unsigned long long)rr, fr, off);
                }
                bad++;
            }
        }
        int fl = t->ret >= 100 || t->kind[0] >= 6 || t->kind[1] >= 6 || t->kind[2] >= 6 || t->kind[3] >= 6;
        if (bad) printf("MISMATCH %08X %s%s tree %d (%d/%d trials) %s\n", t->addr, t->src, fl ? " float" : "", t->tree, bad, @TRIALS@, first);
        else printf("ok %08X tree %d%s\n", t->addr, t->tree, fl ? " float" : "");
        fflush(stdout);
    }
    return 0;
}
'''

if __name__ == "__main__":
    main()
