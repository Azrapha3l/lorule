#!/usr/bin/env python3
"""Link the recompiled game as a Windows PE program (i686).

  python3 tools/link_pe.py [--recomp build/recomp/game] [--out build/win/lorule.exe] [--jobs N]
      after: tools/extract_code.py (build/rom/usa_code.bin) and tools/recomp/build_game.py

Runs on Windows (LLVM-MinGW, build/toolchains) or Linux (cross: an LLVM-MinGW toolchain on PATH). Inputs:
  the recompiled game objects + manifest   tools/recomp/build_game.py output (--recomp)
  build/rom/usa_code.bin                   the game code from your ROM (tools/extract_code.py)
  SDL3 (official MinGW development package) and a static zlib: --sdl / --zlib, default
  build/win-deps/SDL3-<ver>/i686-w64-mingw32 and build/win-deps/zlib-i686
The native platform layer (the sources the recompiler's manifest keeps) is compiled here. The game
data comes from the ROM (tools/gen_data.py --coff --starts): the PE linker cannot place sections at
fixed addresses, so .rodata / .data are linked as staging copies and copied to 0x30000000 /
0x30100000 at start-up with the .code image (native/runtime/pe_gamedata.c). The program is based at
0x60000000, clear of the 3DS addresses game code uses as literals. Linux: tools/link_recomp_elf.py.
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
from ui_sources import UI_SOURCES, ui_flags, obj_name  # noqa: E402

TARGET = "--target=i686-w64-windows-gnu"
FPFLAGS = ["-msse2", "-mfpmath=sse", "-ffp-contract=off", "-fpcc-struct-return"]   # struct returns as on Linux i386
SDL_VER = "3.4.20"


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr)
        sys.exit("link_pe: failed: %s" % " ".join(cmd[:6]))
    return r


def fwd(p):
    return p.replace("\\", "/")


def native_sources(keep):
    """the native platform layer: the sources the recompiler's manifest keeps"""
    srcs = ["native/platform/platform.c"] + sorted(glob.glob("native/runtime/*.c"))
    srcs += ["native/audio/mixer.c", "native/audio/fx.c", "native/audio/output.c"]
    for d in ("render", "sdk"):
        srcs += sorted(glob.glob("native/%s/*.c" % d))
    return [fwd(s) for s in srcs if fwd(s) in keep]


def cflags(a, src):
    f = [TARGET, "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-fno-strict-aliasing",
         *FPFLAGS, "-DALBW_WINDOWS", "-DALBW_NATIVE_PE", "-DALBW_GAME_REGION_USA", "-femulated-tls",
         "-fno-stack-protector", "-Inative/include/pe", "-Inative/include", "-I" + fwd(os.path.join(a.sdl, "include")),
         "-I" + fwd(os.path.join(a.zlib, "include")), "-include", "native/include/albw_pe_compat.h"]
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


def compile_natives(a, keep):
    nobj = "build/nobj-pe-usa"
    jobs = []
    for s in native_sources(keep):
        o = "%s/%s.o" % (nobj, s[:-2])
        flags = cflags(a, s)
        jobs.append((s, o, flags, hashlib.md5("\0".join(flags).encode()).hexdigest()))
    nnat = len(jobs)
    for s in UI_SOURCES:   # the Esc / F1 menu (ImGui): not part of the game's data lookup below
        flags = ui_flags(s, [TARGET, *FPFLAGS, "-fno-stack-protector"], fwd(os.path.join(a.sdl, "include")))
        jobs.append((s, obj_name(nobj, s), flags, hashlib.md5("\0".join(flags).encode()).hexdigest()))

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
    print("native objects: %d (+ %d menu)" % (nnat, len(res) - nnat))
    objs = [o for o, _ in res]
    return objs[:nnat], objs[nnat:]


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


LIBC_LIKE = re.compile(r"^(mem|str|__cxa_|_Unwind|__gxx|__stack_chk|__security_|__chkstk|_alloca|__alloca|__emutls|"
                       r"__dso_handle$|__imp_|_?__mingw|__acrt_)")


def stubs_c(undefined):
    """tripwires for what the linker reported undefined: a function stops with its name when called"""
    out = ["/* generated by tools/link_pe.py: tripwires for unresolved symbols */",
           '#include "../../native/runtime/runtime.h"', ""]
    nfun = ndat = 0
    for i, raw in enumerate(sorted(undefined)):
        if not raw.startswith("_"):
            continue   # .refptr / section-relative names: not stubbable, reported by the link
        s = raw[1:]
        if LIBC_LIKE.match(s):
            continue
        if s.startswith(("data_", "DAT_", "_ZTV", "_ZTI", "_ZTS")):
            out.append('__attribute__((aligned(16))) unsigned char stub_data_%d[4096] __asm__("%s");' % (i, raw))
            ndat += 1
            continue
        out.append('void stub_%d(void) __asm__("%s");' % (i, raw))
        out.append('void stub_%d(void) { runtime_fatal("stub %s called from %%p", __builtin_return_address(0)); }'
                   % (i, s.replace('"', '')))
        nfun += 1
    return "\n".join(out) + "\n", nfun, ndat


def link(a, inputs, out, B, allow_undefined=False):
    rsp = os.path.join(B, "link.rsp")
    with open(rsp, "w") as fh:
        for x in inputs:
            fh.write('"%s"\n' % fwd(x))
    cmd = ["clang", TARGET, "-o", out, "@" + fwd(rsp),
           fwd(os.path.join(a.sdl, "lib", "libSDL3.dll.a")), fwd(os.path.join(a.zlib, "lib", "libz.a")),
           "-lpthread", "-static", "-mconsole",
           # clear of the 3DS ranges game code uses (0x0010xxxx code, 0x08xxxxxx heap, 0x1xxxxxxx FCRAM /
           # VRAM, 0x3xxxxxxx data, 0x4xxxxxxx persistent areas)
           "-Wl,--image-base=0x60000000", "-Wl,--disable-dynamicbase", "-Wl,--large-address-aware",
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
    ap.add_argument("--recomp", default="build/recomp/game", help="tools/recomp/build_game.py output dir")
    ap.add_argument("--sdl", default="build/win-deps/SDL3-%s/i686-w64-mingw32" % SDL_VER)
    ap.add_argument("--zlib", default="build/win-deps/zlib-i686")
    ap.add_argument("--code", default="build/rom/usa_code.bin")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    os.chdir(ROOT)
    for p, what in ((os.path.join(a.recomp, "manifest.json"), "run tools/recomp/build_game.py first"),
                    (a.code, "extract the game code from your ROM first (tools/extract_code.py)"),
                    (os.path.join(a.sdl, "lib", "libSDL3.dll.a"), "SDL3 MinGW development package missing"),
                    (os.path.join(a.zlib, "lib", "libz.a"), "static zlib missing")):
        if not os.path.exists(p):
            sys.exit("link_pe: %s not found: %s" % (p, what))
    B = a.work or os.path.dirname(a.out) or "."
    os.makedirs(B, exist_ok=True)
    man = json.load(open(os.path.join(a.recomp, "manifest.json")))
    keep = {fwd(f) for f in man["native_files"]}
    objs = sorted(os.path.join(a.recomp, f) for f in os.listdir(a.recomp) if f.endswith(".o"))
    natives, ui_objs = compile_natives(a, keep)

    # game data from the ROM: the data symbols the native code uses, the recompiler's function starts
    open(os.path.join(B, "native_syms.txt"), "w").write("\n".join(sorted(coff_names(natives, "UW"))) + "\n")
    pool = set()
    for f in sorted(keep):
        pool.update(x[1:] for x in re.findall(r"&DAT_00[1-6][0-9a-f]{5}(?![0-9A-Za-z_])", open(f, errors="replace").read()))
    open(os.path.join(B, "addr_taken_pool.txt"), "w").write("\n".join(sorted(pool)) + "\n")
    r = run([sys.executable, "tools/gen_data.py", "--coff", "--addr-taken", os.path.join(B, "addr_taken_pool.txt"),
             "--code", a.code, "--report", os.path.join(B, "no-report.json"),
             "--starts", os.path.join(a.recomp, "manifest.json"), "--extra", os.path.join(B, "native_syms.txt"),
             "--out", os.path.join(B, "gamedata.s")])
    print(r.stdout.strip().splitlines()[-1])
    gamedata = assemble(os.path.join(B, "gamedata.s"), os.path.join(B, "gamedata.obj"))
    # the game's .code image (recompiled code reads tables inside it): embedded here, copied at start-up
    # (pe_gamedata.c albw_pe_code_image)
    cs = os.path.join(B, "codeimage.s")
    with open(cs, "w") as fh:
        fh.write('    .section .albwcode,"dr"\n    .p2align 4\n    .globl _albw_pe_code_image\n_albw_pe_code_image:\n'
                 '    .incbin "%s"\n    .globl _albw_pe_code_size\n    .set _albw_pe_code_size, %d\n'
                 % (fwd(os.path.abspath(a.code)), os.path.getsize(a.code)))
    codeimage = assemble(cs, os.path.join(B, "codeimage.obj"))

    # the program's icon (native/res/lorule.rc)
    res = os.path.join(B, "lorule_res.o")
    run(["llvm-windres", "--target=i686-w64-mingw32", "-I", "native/res", "-i", "native/res/lorule.rc",
         "-o", res, "-O", "coff"])

    # what is still undefined -> tripwire stubs, relinked until nothing is
    base_inputs = [gamedata, codeimage, res, *natives, *ui_objs]
    stub_c = os.path.join(B, "stubs.c")
    stub_o = os.path.join(B, "stubs.obj")
    open(stub_c, "w").write("/* empty */\n")   # from scratch: a stub must never shadow a new definition
    ok = False
    all_undefined = set()
    for attempt in range(4):
        run(["clang", TARGET, "-std=gnu11", "-w", "-c", stub_c, "-o", stub_o])
        ok, undefined = link(a, base_inputs + [stub_o] + objs, a.out, B, allow_undefined=True)
        if ok:
            break
        all_undefined |= undefined
        text, nfun, ndat = stubs_c(all_undefined)
        open(stub_c, "w").write(text)
        print("tripwire stubs: %d functions, %d data blocks" % (nfun, ndat))
    if not ok:
        sys.exit("link_pe: still undefined after stubbing: %s" % " ".join(sorted(undefined)[:40]))
    shutil.copy2(os.path.join(a.sdl, "bin", "SDL3.dll"), os.path.join(os.path.dirname(os.path.abspath(a.out)), "SDL3.dll"))
    print("linked %s (%.1f MB) + SDL3.dll" % (a.out, os.path.getsize(a.out) / 1e6))


if __name__ == "__main__":
    main()
