#!/usr/bin/env python3
"""Recompiler phase 0: differential test of translated functions against the decompiled ones.

  python tools/recomp/phase0.py [--max 200] [--trials 64]

Candidates: hand-matched decomp sources (not Ghidra-derived) of leaf functions (no calls), integer
only (VFP / Thumb / coprocessor -> translator refuses), <= 4 parameters, no literal-pool word that is
a game code / data address, at most 0x200 bytes. For each one the translated f_<ADDR> (this tool's
output) and the compiled decomp func_<ADDR> (build/decomp-windows objects) are called with the same
random arguments (integers, pointers into a scratch buffer) and the same buffer contents; return
value (by the source's return type) and the buffer afterwards must match, crashes included.
Needs: the Windows decomp objects (tools/build_decomp.py --arch windows --snapshot decomp) and
build/rom/usa_code.bin. Writes build/recomp/phase0/ (generated C, test exe, report.txt).
"""
import argparse
import bisect
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gamecode  # noqa: E402
from translate import Code, Fn, Unsupported  # noqa: E402
from coff_sym import Coff  # noqa: E402

OUT = os.path.join(ROOT, "build", "recomp", "phase0")
TOOLCHAIN = os.path.join(ROOT, "build", "toolchains", "llvm-mingw-20261117-ucrt-x86_64", "bin")
GAME_LO, GAME_HI = 0x100000, 0x7B0000


def signature(src_text, addr):
    """(nparams, retbits) from the matched source's definition of the function at addr, or None."""
    a = "%08X" % addr
    short = a.lstrip("0")
    rx = re.compile(r'^[ \t]*(?:static\s+|inline\s+|extern\s+"C"\s+)*((?:const\s+)?[A-Za-z_][\w\s\*&<>]*?)\s*\b([\w:<>]*?(?:%s|%s)\w*)\s*\(([^;{)]*)\)\s*(?:const\s*)?\{'
                    % (a, short), re.M | re.I)
    m = rx.search(src_text)
    if not m:
        return None
    ret, name, params = m.group(1).strip(), m.group(2), m.group(3).strip()
    if re.search(r"\b(float|double|f32|f64|Vec\w*|long\s+long|u64|s64|int64_t|uint64_t)\b", ret + " " + params):
        return None
    plist = [] if params in ("", "void") else [x.strip() for x in params.split(",")]
    kinds = []
    for prm in plist:   # how an ARM caller passes it: narrow integers zero / sign extended
        ty = re.sub(r"\b(const|volatile)\b", " ", prm).split()
        two = " ".join(ty[:2])
        base = ty[0] if ty and "*" not in prm and "&" not in prm else "ptr"
        if two == "signed char" or base in ("s8", "int8_t", "char"):
            kinds.append(2)
        elif base == "bool":
            kinds.append(5)
        elif two == "unsigned char" or base in ("u8", "uint8_t", "byte", "undefined1"):
            kinds.append(1)
        elif two == "unsigned short" or base in ("u16", "uint16_t", "ushort", "undefined2"):
            kinds.append(3)
        elif base in ("s16", "int16_t", "short"):
            kinds.append(4)
        else:
            kinds.append(0)
    if "::" in name and not re.search(r"\bstatic\b", m.group(0)):
        kinds.insert(0, 0)   # this
    n = len(kinds)
    rt = re.sub(r"\b(static|inline|extern|const|volatile|virtual|unsigned|signed)\b", " ", ret).split()
    if "&" in ret or "*" in ret:
        bits = 32
    elif not rt or rt[-1] == "void":
        bits = 0
    elif rt[-1] in ("bool", "u8", "s8", "char", "uint8_t", "int8_t", "byte", "undefined1"):
        bits = 8
    elif rt[-1] in ("u16", "s16", "short", "uint16_t", "int16_t", "ushort", "undefined2"):
        bits = 16
    else:
        bits = 32
    return (n, bits, kinds) if n <= 4 else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--max", type=int, default=200)
    ap.add_argument("--trials", type=int, default=64)
    a = ap.parse_args()
    os.makedirs(OUT, exist_ok=True)
    code = Code(open(os.path.join(ROOT, "build", "rom", "usa_code.bin"), "rb").read())
    starts = sorted(gamecode.function_symbols("usa", os.path.join(ROOT, "decomp")))
    report = json.load(open(os.path.join(ROOT, "build", "decomp-windows", "report.json")))
    obj_of = {}
    for o in report["objects"]:
        m = re.search(r"obj[\\/](.+)\.final\.obj$", o)
        if m:
            obj_of[m.group(1).replace("\\", "/")] = o
    jobs = json.load(open(os.path.join(ROOT, "decomp", "jobs.json")))
    picked, why = [], {}
    for path, addrs in jobs:
        if path.startswith("ghidra_fallback/") or "/nonmatching/" in path or len(addrs) != 1:
            continue
        if path not in obj_of:
            continue
        addr = int(addrs[0], 16)
        i = bisect.bisect_right(starts, addr)
        end = starts[i] if i < len(starts) else addr + 0x200
        if end - addr > 0x200:
            why["too long"] = why.get("too long", 0) + 1
            continue
        try:
            src = open(os.path.join(ROOT, "build", "decomp-windows", path), errors="replace").read()
        except OSError:
            continue
        sig = signature(src, addr)
        if not sig:
            why["signature (float / >4 params / not found)"] = why.get("signature (float / >4 params / not found)", 0) + 1
            continue
        fn = Fn(code, addr, end)
        try:
            body = fn.translate()
        except Unsupported as e:
            k = "unsupported: " + re.sub(r"[0-9A-F]{8}", "X", str(e))[:60]
            why[k] = why.get(k, 0) + 1
            continue
        if fn.calls:
            why["calls other functions"] = why.get("calls other functions", 0) + 1
            continue
        if any(GAME_LO <= code.word(p) < GAME_HI for p in fn.pool - fn.table_words):
            why["game address in its pool"] = why.get("game address in its pool", 0) + 1
            continue
        sym = "func_%08X" % addr
        exports = Coff(obj_of[path]).externals()
        if "_" + sym not in exports and "_" + sym + "__impl" in exports:
            sym += "__impl"   # returns-this export (tools/link.sh adds the thunk that returns arg 0)
        picked.append((addr, sig, body, obj_of[path], path, sym))
        if len(picked) >= a.max:
            break
    print("candidates: %d   skipped: %s" % (len(picked), ", ".join("%s %d" % kv for kv in sorted(why.items(), key=lambda x: -x[1])[:8])))

    with open(os.path.join(OUT, "recomp.c"), "w") as fh:
        fh.write('#include "recomp_rt.h"\n\n')
        for addr, sig, body, obj, path, sym in picked:
            fh.write("/* %s */\n%s\n" % (path, body))
    with open(os.path.join(OUT, "harness.c"), "w") as fh:
        fh.write(HARNESS_HEAD)
        for addr, sig, body, obj, path, sym in picked:
            fh.write("void f_%08X(Ctx *);\nuint32_t %s(uint32_t, uint32_t, uint32_t, uint32_t);\n" % (addr, sym))
        fh.write("static const Test tests[] = {\n")
        for addr, (n, bits, kinds), body, obj, path, sym in picked:
            # returns-this __impl: the ARM function returns its first argument (the thunk's job): memory only
            k4 = (kinds + [0, 0, 0, 0])[:4]
            fh.write('  {0x%08X, (DecompFn)%s, f_%08X, %d, %d, "%s", {%d, %d, %d, %d}},\n'
                     % (addr, sym, addr, n, 0 if sym.endswith("__impl") else bits, path, *k4))
        fh.write("};\n")
        fh.write(HARNESS_MAIN.replace("@TRIALS@", str(a.trials)))
    env = dict(os.environ, PATH=TOOLCHAIN + os.pathsep + os.environ.get("PATH", ""))
    rsp = os.path.join(OUT, "objs.rsp")
    with open(rsp, "w") as fh:
        fh.write("\n".join('"%s"' % o.replace("\\", "/") for o in sorted({p[3] for p in picked})))
    inc = os.path.dirname(os.path.abspath(__file__))
    cc = [os.path.join(TOOLCHAIN, "clang.exe"), "--target=i686-w64-windows-gnu", "-O1", "-w", "-I", inc, "-msse2", "-mfpmath=sse"]
    exe = os.path.join(OUT, "phase0.exe")
    r = subprocess.run(cc + [os.path.join(OUT, "harness.c"), os.path.join(OUT, "recomp.c"), "@" + rsp, "-o", exe,
                             "-Wl,--Xlink=-force:unresolved", "-Wl,--allow-multiple-definition"],
                       capture_output=True, text=True, env=env)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr[-4000:])
        sys.exit("phase0: build failed")
    lines = run_restartable(exe, picked)
    open(os.path.join(OUT, "report.txt"), "w").write("\n".join(lines) + "\n")
    print("\n".join(l for l in lines if not l.startswith("ok ")))


def run_restartable(exe, picked, quiet=15):
    """Run the test exe; when a function makes no progress for `quiet` seconds (an endless loop on
    some random input) kill it, record which side hung, go on with the next function."""
    import queue
    import threading
    out, start, hangs = [], 0, []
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
                addr, path = picked[cur][0], picked[cur][4]
                out.append("HANG %08X %s (%s side: %s)" % (addr, path, side,
                           "both? only the first side to hang is seen" if side == "D" else "recompiled only: mismatch"))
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
    nt = len(picked)
    ok = sum(1 for l in out if l.startswith("ok "))
    bad = sum(1 for l in out if l.startswith("MISMATCH"))
    hung = sum(1 for l in out if l.startswith("HANG"))
    out = [l for l in out if not l.startswith("phase0:")]
    out.append("phase0: %d functions, %d match, %d mismatch, %d hang" % (nt, ok, bad, hung))
    return out


HARNESS_HEAD = r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "recomp_rt.h"
typedef uint32_t (*DecompFn)(uint32_t, uint32_t, uint32_t, uint32_t);
typedef struct { uint32_t addr; DecompFn d; void (*r)(Ctx *); int nargs, bits; const char *src; int kind[4]; } Test;

static void *volatile g_jb[5];
static volatile int g_in, g_fault;
static LONG WINAPI veh(EXCEPTION_POINTERS *ep) {
    if (!g_in) return EXCEPTION_CONTINUE_SEARCH;
    g_fault = (int)ep->ExceptionRecord->ExceptionCode;
    g_in = 0;
    __builtin_longjmp((void **)g_jb, 1);
}
void rt_jump(Ctx *ctx) { (void)ctx; g_fault = 0x4A4D5021; g_in = 0; __builtin_longjmp((void **)g_jb, 1); }
void rt_call_indirect(Ctx *ctx, uint32_t t) { (void)ctx; (void)t; g_fault = 0x43414C4C; g_in = 0; __builtin_longjmp((void **)g_jb, 1); }

#define BUF 0x10000
static uint8_t *buf, *snap, *after_d;
static uint8_t gstack[0x10000] __attribute__((aligned(16)));
static uint32_t rng = 12345;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
'''

HARNESS_MAIN = r'''
static __attribute__((noinline)) int run_d(const Test *t, const uint32_t *a, uint32_t *ret) {
    g_fault = 0;
    if (__builtin_setjmp((void **)g_jb) == 0) {
        g_in = 1;
        *ret = t->d(a[0], a[1], a[2], a[3]);
        g_in = 0;
    }
    return g_fault;
}
static __attribute__((noinline)) int run_r(const Test *t, const uint32_t *a, uint32_t *ret) {
    static Ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    for (int i = 0; i < 4; i++) ctx.r[i] = a[i];
    for (int i = 4; i < 13; i++) ctx.r[i] = 0xBAD00000u + i;
    ctx.r[13] = (uint32_t)(uintptr_t)(gstack + sizeof gstack - 64);
    ctx.r[14] = 0xFEEDF00Du;
    g_fault = 0;
    if (__builtin_setjmp((void **)g_jb) == 0) {
        g_in = 1;
        t->r(&ctx);
        g_in = 0;
        *ret = ctx.r[0];
    }
    return g_fault;
}

int main(int argc, char **argv) {
    AddVectoredExceptionHandler(1, veh);
    int start = argc > 1 ? atoi(argv[1]) : 0;
    buf = VirtualAlloc(NULL, BUF, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    snap = malloc(BUF); after_d = malloc(BUF);
    int nt = (int)(sizeof tests / sizeof *tests), pass = 0, fail = 0;
    for (int k = start; k < nt; k++) {
        const Test *t = &tests[k];
        printf("begin %d\n", k); fflush(stdout);
        int bad = 0, crashes = 0;
        char first[256] = "";
        for (int trial = 0; trial < @TRIALS@; trial++) {
            for (int i = 0; i < BUF; i++) buf[i] = (uint8_t)rnd();
            /* some trials with small / structured buffer contents */
            if (trial % 4 == 1) for (int i = 0; i < BUF; i++) buf[i] = (uint8_t)(rnd() % 4);
            if (trial % 4 == 2) memset(buf, 0, BUF);
            uint32_t a[4];
            for (int i = 0; i < 4; i++) {
                uint32_t kind = (trial < 8) ? (uint32_t)(trial >> 1) % 3 : rnd() % 3;
                a[i] = kind == 0 ? (uint32_t)(uintptr_t)buf + 0x4000 + (rnd() % 0x4000 & ~3u)
                     : kind == 1 ? rnd() % 64 : rnd();
                switch (t->kind[i]) {   /* as an ARM caller passes a narrow parameter */
                case 1: a[i] &= 0xFF; break;
                case 2: a[i] = (uint32_t)(int32_t)(int8_t)a[i]; break;
                case 3: a[i] &= 0xFFFF; break;
                case 4: a[i] = (uint32_t)(int32_t)(int16_t)a[i]; break;
                case 5: a[i] &= 1; break;   /* bool: 0 / 1 */
                }
            }
            memcpy(snap, buf, BUF);
            uint32_t rd = 0, rr = 0;
            printf("D\n"); fflush(stdout);
            int fd = run_d(t, a, &rd);
            memcpy(after_d, buf, BUF);
            memcpy(buf, snap, BUF);
            printf("R\n"); fflush(stdout);
            int fr = run_r(t, a, &rr);
            uint32_t mask = t->bits == 0 ? 0 : t->bits == 8 ? 0xFF : t->bits == 16 ? 0xFFFF : 0xFFFFFFFF;
            int same = (fd != 0) == (fr != 0) && (fd || ((rd & mask) == (rr & mask) && !memcmp(after_d, buf, BUF)));
            if (fd && fr) crashes++;
            if (!same) {
                if (!bad) {
                    int off = -1;
                    for (int i = 0; i < BUF && !fd && !fr; i++) if (after_d[i] != buf[i]) { off = i; break; }
                    snprintf(first, sizeof first, "args %08X %08X %08X %08X: decomp ret %08X fault %X | recomp ret %08X fault %X | mem diff at %d",
                             a[0], a[1], a[2], a[3], rd & mask, fd, rr & mask, fr, off);
                }
                bad++;
            }
        }
        if (bad) { fail++; printf("MISMATCH %08X %s (%d/%d trials) %s\n", t->addr, t->src, bad, @TRIALS@, first); }
        else { pass++; printf("ok %08X%s\n", t->addr, crashes ? " (some inputs crash both)" : ""); }
        fflush(stdout);
    }
    printf("phase0: %d functions, %d match, %d mismatch\n", nt, pass, fail);
    return 0;
}
'''

if __name__ == "__main__":
    main()
