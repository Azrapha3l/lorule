#!/usr/bin/env python3
"""Link the standalone Windows PE game (i686): the tools/link.sh steps for COFF objects.

  python3 tools/link_pe.py [--out build/win/lorule.exe] [--jobs N]
      (after: python3 tools/build_decomp.py --arch windows --snapshot decomp)

Runs on Windows (LLVM-MinGW) or Linux (cross: an LLVM-MinGW toolchain on PATH). Inputs:
  build/decomp-windows/report.json   normalized decomp objects (tools/coff_sym.py)
  build/rom/<region>_code.bin        the game code from your ROM (tools/extract_code.py)
  SDL3 (official MinGW development package) and a static zlib: --sdl / --zlib, default
  build/win-deps/SDL3-<ver>/i686-w64-mingw32 and build/win-deps/zlib-i686

Differences from the ELF link (tools/link.sh), all forced by the PE format / linker:
  - no partial link (ld -r) and no objcopy symbol edits: tools/build_decomp.py made every decomp
    export a weak external; adapters (boolret, returns-this thunks) are strong definitions;
  - no --section-start: game data is copied to its fixed addresses at start-up
    (tools/gen_data.py --coff, native/runtime/pe_gamedata.c);
  - symbol aliases (native/symbol_aliases*.txt, native/wraps.txt) are -alternatename directives;
  - descriptive names (native/names.txt) and the save-state map (.ssmap) are not generated yet.
"""
import argparse
import concurrent.futures as cf
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from coff_sym import Coff  # noqa: E402

TARGET = "--target=i686-w64-windows-gnu"
FPFLAGS = ["-msse2", "-mfpmath=sse", "-ffp-contract=off", "-fpcc-struct-return"]   # struct returns as on Linux i386 (tools/build_decomp.py)
GAME_DIRS = ("native/game/", "native/robust/", "native/gameplay/", "native/compilefix/", "native/framework/",
             "native/core/", "native/hot/", "native/route/")
SDL_VER = "3.4.20"


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr)
        sys.exit("link_pe: failed: %s" % " ".join(cmd[:6]))
    return r


def fwd(p):
    return p.replace("\\", "/")


def native_sources():
    srcs = ["native/platform/platform.c"] + sorted(glob.glob("native/runtime/*.c"))
    srcs += ["native/audio/mixer.c", "native/audio/fx.c", "native/audio/output.c"]
    for d in ("render", "sdk", "game", "robust", "gameplay", "compilefix", "framework", "core", "route"):
        srcs += sorted(glob.glob("native/%s/*.c" % d))
    try:
        hot = subprocess.run(["git", "ls-files", "native/hot"], capture_output=True, text=True, cwd=ROOT).stdout.split()
    except OSError:
        hot = sorted(glob.glob("native/hot/*.c"))
    srcs += sorted(f for f in hot if re.fullmatch(r"native/hot/[^/]+\.c", fwd(f)))
    # ALBW_DROP_NATIVE=<file>[,...]: leave native sources out (a recompiled function replaces them;
    # tools/recomp/swap.py experiments)
    drop = {x.strip() for x in os.environ.get("ALBW_DROP_NATIVE", "").split(",") if x.strip()}
    keep = os.environ.get("ALBW_KEEP_NATIVE")
    if keep:   # recompiled game: only these native sources (tools/recomp/build_game.py manifest)
        kset = {k.strip() for k in keep.split("\n") if k.strip()}
        srcs = [s for s in srcs if fwd(s) in kset]
    return [fwd(s) for s in srcs if os.path.basename(s) not in drop]


def cflags(a, src):
    f = [TARGET, "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-fno-strict-aliasing",
         *FPFLAGS, "-DALBW_WINDOWS", "-DALBW_NATIVE_PE", "-femulated-tls", "-fno-stack-protector",
         "-Inative/include/pe", "-Inative/include", "-I" + fwd(os.path.join(a.sdl, "include")),
         "-I" + fwd(os.path.join(a.zlib, "include"))]
    if a.region == "usa":
        f.append("-DALBW_GAME_REGION_USA")
    if src.startswith(GAME_DIRS):
        # decompiled code only (as tools/link.sh); its own `extern void *stderr` declarations reach
        # the C library's stream through albw_pe_stderr (native/runtime/win_posix.c)
        f += ["-DALBW_LINK_GAME_003E6AA8", "-DALBW_V4", "-Inative/route", "-Inative/robust", "-Inative/gameplay",
              "-Inative/compilefix", "-Inative/framework", "-Inative/core", "-Inative/hot", "-include", "native/albw_native.h",
              "-Ibuild/decomp-windows/shared/include", "-w", "-Wno-error=implicit-function-declaration",
              "-Wno-error=int-conversion", "-Wno-error=incompatible-pointer-types",
              "-Wno-error=incompatible-function-pointer-types", "-Wno-error=return-type", "-fwrapv",
              "-ftrivial-auto-var-init=zero", "-Dstderr=albw_pe_stderr", "-DSIGTRAP=21"]
    else:
        f += ["-include", "native/include/albw_pe_compat.h"]
    if src == "native/sdk/snd_silent.c":
        f.append("-DALBW_REAL_SND")   # only its dsp:: part (the real nn::snd layer is the default)
    return f


def stale(obj, cmd_sig):
    sig = obj + ".cmd"
    if not os.path.exists(obj) or not os.path.exists(sig) or open(sig).read() != cmd_sig:
        return True
    dep = obj + ".d"
    if not os.path.exists(dep):
        return True
    t = os.path.getmtime(obj)
    text = open(dep).read().replace("\\\n", " ")
    files = re.split(r"(?<!\\) ", text.split(":", 1)[1] if ":" in text[2:] else text)
    for f in files:
        f = f.strip().replace("\\ ", " ")
        if f and os.path.exists(f) and os.path.getmtime(f) > t:
            return True
    return False


def compile_natives(a):
    nobj = "build/nobj-pe-" + a.region
    jobs = []
    for s in native_sources():
        o = "%s/%s.o" % (nobj, s[:-2])
        flags = cflags(a, s)
        jobs.append((s, o, flags, hashlib.md5("\0".join(flags).encode()).hexdigest()))

    def one(j):
        s, o, flags, sig = j
        if not stale(o, sig):
            return o, None
        os.makedirs(os.path.dirname(o), exist_ok=True)
        r = subprocess.run(["clang", *flags, "-MMD", "-MF", o + ".d", "-c", s, "-o", o], capture_output=True, text=True)
        if r.returncode:
            return o, "%s:\n%s" % (s, r.stderr[-2000:])
        open(o + ".cmd", "w").write(sig)
        return o, None
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        res = list(ex.map(one, jobs))
    bad = [e for _, e in res if e]
    if bad:
        sys.stderr.write("\n".join(bad[:5]) + "\n")
        sys.exit("link_pe: %d native sources failed to compile" % len(bad))
    print("native objects: %d" % len(res))
    return [o for o, _ in res]


def coff_names(objs, kinds):
    out = set()
    for o in objs:
        for n, (i, k) in Coff(o).externals().items():
            if k in kinds and n.startswith("_"):
                out.add(n[1:])
    return out


def assemble(src, obj):
    run(["clang", TARGET, "-c", src, "-o", obj])
    return obj


def returns_this_thunks(report, native_defs, out_s):
    """func_X for the decomp's func_X__impl exports (tools/link.sh): calls the impl with the
    caller's argument words and returns the first argument (exact ARM r0 semantics)."""
    out = [".text"]
    n = 0
    for impl in sorted(d for d in report.get("defaults", {}) if d.endswith("__impl")):
        f = impl[:-len("__impl")]
        if f in native_defs:
            continue
        n += 1
        out += [".globl _%s" % f, ".p2align 4", "_%s:" % f,
                "  push %ebx", "  push %esi", "  push %edi", "  mov 16(%esp), %ebx", "  sub $64, %esp",
                "  lea 80(%esp), %esi", "  mov %esp, %edi", "  mov $16, %ecx", "  cld", "  rep movsl",
                "  call _%s" % impl, "  add $64, %esp", "  mov %ebx, %eax", "  pop %edi", "  pop %esi",
                "  pop %ebx", "  ret"]
    open(out_s, "w").write("\n".join(out) + "\n")
    return n


def alias_flags(report, B):
    """native/symbol_aliases*.txt (C++/ad-hoc names -> functions), func_<data address> -> data_,
    native/wraps.txt (func_X__decomp = the decompiled body): -alternatename directives, which
    apply when the name is otherwise undefined (llvm-objcopy --redefine-syms on ELF)."""
    pairs = []
    for f in ("native/symbol_aliases.txt", "native/symbol_aliases_manual.txt"):
        if os.path.exists(f):
            for line in open(f):
                p = line.split("#", 1)[0].split()
                if len(p) >= 2:
                    pairs.append((p[0], p[1]))
    for n in report.get("unresolved", {}):
        m = re.match(r"^func_([0-9A-F]{8})$", n)
        if m and 0x693000 <= int(m.group(1), 16) < 0x7AFE34:
            pairs.append((n, "data_" + m.group(1)))
    defaults = report.get("defaults", {})
    if os.path.exists("native/wraps.txt"):
        for line in open("native/wraps.txt"):
            p = line.split("#", 1)[0].split()
            if p and p[0] in defaults:
                pairs.append((p[0] + "__decomp", defaults[p[0]]))
    seen = set()
    rsp = []
    for old, new in pairs:
        if old in seen or old == new:
            continue
        seen.add(old)
        rsp.append("-Wl,--Xlink=-alternatename:_%s=_%s" % (old, new))
    return rsp


LIBC_LIKE = re.compile(r"^(mem|str|__cxa_|_Unwind|__gxx|__stack_chk|__security_|__chkstk|_alloca|__alloca|__emutls|"
                       r"__dso_handle$|__imp_|_?__mingw|__acrt_)")


def stubs_c(undefined):
    """tools/gen_stubs.py for the PE link: the symbols the linker reported undefined."""
    out = ["/* generated by tools/link_pe.py: tripwires for unresolved symbols */",
           '#include "../../native/runtime/runtime.h"', ""]
    nfun = ndat = 0
    for i, raw in enumerate(sorted(undefined)):
        if not raw.startswith("_"):
            continue   # .refptr / section-relative names: not stubbable, reported by the link
        s = raw[1:]
        if LIBC_LIKE.match(s):
            continue
        m = re.match(r"^DAT_0000([0-9a-f]{4})$", s)
        if m:
            out.append('__asm__(".globl %s\\n.set %s, 0x%s");' % (raw, raw, m.group(1)))
            ndat += 1
            continue
        if s.startswith(("data_", "DAT_", "_ZTV", "_ZTI", "_ZTS")) or re.match(r"^[a-z]*Ram[0-9a-f]{8}$", s):
            out.append('__attribute__((aligned(16))) unsigned char stub_data_%d[4096] __asm__("%s");' % (i, raw))
            ndat += 1
            continue
        out.append('void stub_%d(void) __asm__("%s");' % (i, raw))
        out.append('void stub_%d(void) { runtime_fatal("stub %s called from %%p", __builtin_return_address(0)); }'
                   % (i, s.replace('"', '')))
        nfun += 1
    return "\n".join(out) + "\n", nfun, ndat


def link(a, inputs, extra, out, B, allow_undefined=False):
    rsp = os.path.join(B, "link.rsp")
    with open(rsp, "w") as fh:
        for x in inputs:
            fh.write('"%s"\n' % fwd(x))
    cmd = ["clang", TARGET, "-o", out, "@" + fwd(rsp), *extra,
           fwd(os.path.join(a.sdl, "lib", "libSDL3.dll.a")), fwd(os.path.join(a.zlib, "lib", "libz.a")),
           "-lpthread", "-static", "-mconsole",
           # recompiled game: the program sits above the 3DS code / data addresses (0x00100000..0x007AFE34),
           # which the start-up code maps (native/runtime/pe_gamedata.c)
           "-Wl,--image-base=%s" % ("0x60000000" if a.recomp else "0x400000"),   # recomp: clear of the 3DS ranges game code uses (0x1xxxxxxx FCRAM/VRAM, 0x3xxxxxxx data, 0x4xxxxxxx heaps)
           "-Wl,--disable-dynamicbase", "-Wl,--large-address-aware",
           "-Xlinker", "--stack=0x200000,0x20000", "-Wl,--error-limit=0", "-Wl,--no-demangle", "-Wl,-Map=" + fwd(out) + ".map"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    undefined = set(re.findall(r"undefined symbol: (\S+)", r.stdout + r.stderr))
    if r.returncode and not (allow_undefined and undefined):
        sys.stderr.write((r.stdout + r.stderr)[-6000:])
        sys.exit("link_pe: link failed")
    return r.returncode == 0, undefined


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="build/win/lorule.exe")
    ap.add_argument("--work", default="", help="folder for intermediate files (default: next to --out)")
    ap.add_argument("--recomp", default="", help="link the recompiled game (tools/recomp/build_game.py output dir) "
                    "instead of the decomp objects; only the native sources it kept are compiled")
    ap.add_argument("--extra", action="append", default=[], help="extra object linked before the decomp objects "
                    "(strong definitions replace the decomp's weak exports; tools/recomp/swap.py)")
    ap.add_argument("--report", default="build/decomp-windows/report.json")
    ap.add_argument("--sdl", default="build/win-deps/SDL3-%s/i686-w64-mingw32" % SDL_VER)
    ap.add_argument("--zlib", default="build/win-deps/zlib-i686")
    ap.add_argument("--region", default="")
    ap.add_argument("--code", default="")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--no-x87fix", action="store_true")
    a = ap.parse_args()
    os.chdir(ROOT)
    a.region = a.region or (open("build/rom/region").read().strip() if os.path.exists("build/rom/region") else "usa")
    a.code = a.code or "build/rom/%s_code.bin" % a.region
    for p, what in (() if a.recomp else ((a.report, "run tools/build_decomp.py --arch windows --snapshot decomp first"),)) + (
                    (a.code, "extract the game code from your ROM first (tools/extract_code.py)"),
                    (os.path.join(a.sdl, "lib", "libSDL3.dll.a"), "SDL3 MinGW development package missing"),
                    (os.path.join(a.zlib, "lib", "libz.a"), "static zlib missing")):
        if not os.path.exists(p):
            sys.exit("link_pe: %s not found: %s" % (p, what))
    B = a.work or os.path.dirname(a.out) or "."
    os.makedirs(B, exist_ok=True)
    # recompiled game: no decomp objects (the report, if any, is not used)
    report = json.load(open(a.report)) if not a.recomp else {"objects": []}
    objs = report["objects"]
    if a.recomp:
        man = json.load(open(os.path.join(a.recomp, "manifest.json")))
        os.environ["ALBW_KEEP_NATIVE"] = "\n".join(man["native_files"])
        objs = sorted(os.path.join(a.recomp, f) for f in os.listdir(a.recomp) if f.endswith(".o"))

    natives = compile_natives(a)
    native_defs = coff_names(natives + a.extra, "TD")   # (an --extra object replaces those functions too)

    # game data: every data symbol the native code uses or a decomp object defines itself
    syms = sorted(coff_names(natives, "UW") | set(report.get("data_defs", [])))
    open(os.path.join(B, "native_syms.txt"), "w").write("\n".join(syms) + "\n")
    pool = set()
    rx = re.compile(r"&DAT_00[1-6][0-9a-f]{5}\b")
    for d in [] if a.recomp else ("build/decomp-windows/ghidra_fallback", "build/decomp-windows/src", "native/game", "native/robust",
              "native/gameplay", "native/sdk", "native/compilefix", "native/hot", "native/framework", "native/core",
              "native/route"):
        for base, _, files in os.walk(d):
            for f in files:
                if f.endswith((".c", ".cpp", ".h")):
                    try:
                        pool.update(x[1:] for x in rx.findall(open(os.path.join(base, f), errors="replace").read()))
                    except OSError:
                        pass
    if a.recomp:   # only the native sources this build compiles
        for f in man["native_files"]:
            pool.update(x[1:] for x in rx.findall(open(f, errors="replace").read()))
    elif os.path.exists("decomp/addr_taken.txt"):
        pool.update(open("decomp/addr_taken.txt").read().split())
    open(os.path.join(B, "addr_taken_pool.txt"), "w").write("\n".join(sorted(pool)) + "\n")
    gd = ["--decomp", "decomp"] if a.region == "usa" else ["--map", "decomp/eu_usa_map.json"]
    if a.recomp:   # function starts from the recompiler (found in the ROM's code), not the decomp's list
        gd = ["--starts", os.path.join(a.recomp, "manifest.json")]
    r = run([sys.executable, "tools/gen_data.py", "--coff", "--addr-taken", os.path.join(B, "addr_taken_pool.txt"),
             "--code", a.code, "--report", os.path.join(B, "no-report.json") if a.recomp else a.report, *gd, "--extra", os.path.join(B, "native_syms.txt"),
             "--out", os.path.join(B, "gamedata.s")])
    print(r.stdout.strip().splitlines()[-1])
    if a.recomp:   # relocated decomp starts: the data names func_<guess>, the recompiled entry is func_<USA>
        ren = json.load(open(os.path.join(a.recomp, "manifest.json"))).get("renames", {})
        if ren:
            gs = open(os.path.join(B, "gamedata.s")).read()
            gs = re.sub(r"_func_([0-9A-F]{8})(?![0-9A-Za-z_])", lambda m: "_func_" + ren.get(m.group(1), m.group(1)), gs)
            open(os.path.join(B, "gamedata.s"), "w").write(gs)
    gamedata = assemble(os.path.join(B, "gamedata.s"), os.path.join(B, "gamedata.obj"))
    if a.recomp:
        # the game's code image at its 3DS address (recompiled code reads tables inside it):
        # embedded here, copied to 0x00100000 at start-up (pe_gamedata.c albw_pe_code_image)
        cs = os.path.join(B, "codeimage.s")
        with open(cs, "w") as fh:
            fh.write('    .section .albwcode,"dr"\n    .p2align 4\n    .globl _albw_pe_code_image\n_albw_pe_code_image:\n'
                     '    .incbin "%s"\n    .globl _albw_pe_code_size\n    .set _albw_pe_code_size, %d\n'
                     % (fwd(os.path.abspath(a.code)), os.path.getsize(a.code)))
        gamedata = [gamedata, assemble(cs, os.path.join(B, "codeimage.obj"))]

    # bool / small-integer return adapters, returns-this thunks (decomp objects only)
    open(os.path.join(B, "native_defs.txt"), "w").write("\n".join(sorted(native_defs)) + "\n")
    if a.recomp:
        a.no_x87fix = True
        boolret = thunks = None
    env = dict(os.environ, ALBW_ARCH="windows")
    if not a.recomp:
        r = run([sys.executable, "tools/boolret.py", "--coff", a.report, os.path.join(B, "boolret.s"),
                 os.path.join(B, "native_defs.txt")], env=env)
        print(r.stdout.strip())
        boolret = assemble(os.path.join(B, "boolret.s"), os.path.join(B, "boolret.obj"))
        n = returns_this_thunks(report, native_defs, os.path.join(B, "thunks.s"))
        thunks = assemble(os.path.join(B, "thunks.s"), os.path.join(B, "thunks.obj"))
        print("returns-this thunks: %d" % n)
    aliases = alias_flags(report, B) if not a.recomp else []

    # pass 1: what is still undefined -> tripwire stubs (as tools/gen_stubs.py)
    base_inputs = [x for x in [*(gamedata if isinstance(gamedata, list) else [gamedata]), *natives, boolret, thunks, *a.extra] if x]
    stub_c = os.path.join(B, "stubs.c")
    if not os.path.exists(stub_c):
        open(stub_c, "w").write("/* empty */\n")
    stub_o = os.path.join(B, "stubs.obj")
    ok = False
    open(stub_c, "w").write("/* empty */\n")   # from scratch: a stub must never shadow a new definition
    all_undefined = set()
    for attempt in range(4):
        run(["clang", TARGET, "-std=gnu11", "-w", "-c", stub_c, "-o", stub_o])
        ok, undefined = link(a, base_inputs + [stub_o] + objs, aliases, a.out, B, allow_undefined=True)
        if ok:
            break
        all_undefined |= undefined
        text, nfun, ndat = stubs_c(all_undefined)
        if '"_ALBW_' in text:
            sys.exit("link_pe: undefined port helper macro(s) used as functions: %s"
                     % " ".join(sorted(set(re.findall(r'"(_ALBW_\w+)', text)))))
        open(stub_c, "w").write(text)
        print("tripwire stubs: %d functions, %d data blocks" % (nfun, ndat))
    if not ok:
        rest = sorted(u for u in undefined)
        sys.exit("link_pe: still undefined after stubbing: %s" % " ".join(rest[:40]))

    # x87: float results left on the x87 stack by void/int-prototyped direct calls (tools/x87check.py)
    if not a.no_x87fix:
        env = dict(os.environ, ALBW_X87_REPORT=a.report)
        r = run([sys.executable, "tools/x87check.py", "--thunks", a.out], env=env)
        open(os.path.join(B, "x87pop.s"), "w").write(r.stdout)
        x87 = assemble(os.path.join(B, "x87pop.s"), os.path.join(B, "x87pop.obj"))
        link(a, base_inputs + [stub_o, x87] + objs, aliases, a.out, B)
        r = run([sys.executable, "tools/x87check.py", "--patch", a.out], env=env)
        print(r.stdout.strip())
    dll = os.path.join(a.sdl, "bin", "SDL3.dll")
    shutil.copy2(dll, os.path.join(os.path.dirname(os.path.abspath(a.out)), "SDL3.dll"))
    print("linked %s (%.1f MB) + SDL3.dll" % (a.out, os.path.getsize(a.out) / 1e6))


if __name__ == "__main__":
    main()
