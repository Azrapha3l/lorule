#!/usr/bin/env python3
"""Link the recompiled game as a 32-bit Linux program (the Linux counterpart of tools/link_pe.py --recomp).

  python3 tools/link_recomp_elf.py [--out build/lorule] [--jobs N]
      after: tools/extract_code.py (build/rom/usa_code.bin) and
             tools/recomp/build_game.py --target linux (build/recomp/game-linux)

Inputs: the recompiled game objects, the native platform layer (the sources the recompiler's manifest
keeps: runtime, sdk, render, audio, platform), the game data generated from the ROM (tools/gen_data.py
--starts: no decompilation input) and the ROM's .code image (embedded; copied at start-up by
native/runtime/recomp_image.c). The game's .rodata / .data / .bss are placed at 0x30000000 /
0x30100000 / 0x30200000, and the linker places the rest of the program after them
(0x302xxxxx..0x34xxxxxx): clear of the 3DS addresses the game code uses as literals (heap 0x08000000,
FCRAM 0x14000000, VRAM 0x1F000000) and of the persistent areas from 0x40000000 (runtime/pmem.c).

On Linux the system clang / ld.lld and pkg-config's 32-bit SDL3 are used (build.sh installs them, or
builds SDL3 into build/deps/sdl3-i686). Elsewhere (a link check from Windows) the LLVM-MinGW clang with
a 32-bit Linux sysroot (LORULE_LINUX_SYSROOT, default build/linux-sysroot/root): the result is linked,
not run.
"""
import argparse
import concurrent.futures as cf
import glob
import hashlib
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "recomp"))
import targets  # noqa: E402
from ui_sources import UI_SOURCES, ui_flags, obj_name  # noqa: E402

FPFLAGS = ["-msse2", "-mfpmath=sse", "-ffp-contract=off"]   # the 3DS VFP float model (no x87 excess precision, no FMA)
PLATFORM_SRC = ["native/platform/platform.c", "native/platform/drmlease.c", "native/platform/lease_touch.c",
                "third_party/wayland/drm-lease-v1-protocol.c"]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def sdl_flags():
    """(cflags, libs) for 32-bit SDL3"""
    if targets.ON_LINUX:
        pcp = os.environ.get("ALBW_PKG_CONFIG_PATH") or ":".join([
            os.path.join(ROOT, "build/deps/sdl3-i686/lib/pkgconfig"), "/usr/lib32/pkgconfig",
            "/usr/lib/i386-linux-gnu/pkgconfig", "/usr/lib/pkgconfig", "/usr/share/pkgconfig"])
        env = dict(os.environ, PKG_CONFIG_LIBDIR=pcp)
        c = run(["pkg-config", "--cflags", "sdl3"], env=env)
        l = run(["pkg-config", "--libs", "sdl3"], env=env)
        if c.returncode or l.returncode:
            sys.exit("link_recomp_elf: 32-bit SDL3 not found (run ./build.sh once)")
        libs = l.stdout.split()
        if os.path.isdir(os.path.join(ROOT, "build/deps/sdl3-i686/lib")):   # build.sh's own SDL3, found at run time
            libs.append("-Wl,-rpath," + os.path.join(ROOT, "build/deps/sdl3-i686/lib"))
        return c.stdout.split(), libs
    sr = targets.linux_sysroot()
    return ["-I" + os.path.join(sr, "usr/include")], ["-lSDL3"]


def native_sources(man):
    keep = set(man["native_files"])
    srcs = sorted(glob.glob("native/runtime/*.c")) + ["native/audio/mixer.c", "native/audio/fx.c", "native/audio/output.c"]
    for d in ("render", "sdk"):
        srcs += sorted(glob.glob("native/%s/*.c" % d))
    srcs = [s.replace("\\", "/") for s in srcs]
    return PLATFORM_SRC + [s for s in srcs if s in keep]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="build/lorule")
    ap.add_argument("--recomp", default=os.path.relpath(targets.out_dir("linux"), ROOT))
    ap.add_argument("--code", default="build/rom/usa_code.bin")
    ap.add_argument("--work", default="build/recomp/link-linux")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    os.chdir(ROOT)
    for p, what in ((os.path.join(a.recomp, "manifest.json"), "run tools/recomp/build_game.py --target linux first"),
                    (a.code, "extract the game code from your ROM first (tools/extract_code.py)")):
        if not os.path.exists(p):
            sys.exit("link_recomp_elf: %s not found: %s" % (p, what))
    man = json.load(open(os.path.join(a.recomp, "manifest.json")))
    B = a.work
    os.makedirs(B, exist_ok=True)
    cc = targets.cc("linux")
    sdl_c, sdl_l = sdl_flags()
    cflags = cc + ["-std=gnu11", "-O2", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-fno-strict-aliasing",
                   *FPFLAGS, "-DALBW_GAME_REGION_USA", "-Inative/include", *sdl_c]

    # native layer (incremental: an object is rebuilt when its source, a header it includes or its flags change)
    nobj = targets.nobj_dir("linux")
    jobs = []
    for s in native_sources(man):
        extra = []
        if s in ("native/platform/drmlease.c",) or s.startswith("third_party/wayland/"):
            extra = ["-Ithird_party/wayland"]
        if s == "native/sdk/snd_silent.c":
            extra = ["-DALBW_REAL_SND"]   # only its dsp:: part (the real nn::snd layer is the default)
        o = os.path.join(nobj, s[:-2] + ".o")
        cmd = cflags + extra + ["-MMD", "-MF", o + ".d", "-c", s, "-o", o]
        jobs.append((s, o, cmd))
    nnat = len(jobs)
    sdl_inc = next((f[2:] for f in sdl_c if f.startswith("-I")), "native/include")
    for s in UI_SOURCES:   # the Esc / F1 menu (ImGui): not part of the game's data lookup below
        o = obj_name(nobj, s)
        jobs.append((s, o, ui_flags(s, cc + list(FPFLAGS), sdl_inc) + ["-MMD", "-MF", o + ".d", "-c", s, "-o", o]))

    def stale(o, sig):
        if not os.path.exists(o) or not os.path.exists(o + ".cmd") or open(o + ".cmd").read() != sig:
            return True
        if not os.path.exists(o + ".d"):
            return True
        t = os.path.getmtime(o)
        text = open(o + ".d").read().replace("\\\n", " ")
        for f in re.split(r"(?<!\\) ", text.split(":", 1)[1] if ":" in text[2:] else text):
            f = f.strip().replace("\\ ", " ")
            if f and os.path.exists(f) and os.path.getmtime(f) > t:
                return True
        return False

    def build(job):
        s, o, cmd = job
        sig = hashlib.md5("\0".join(cmd).encode()).hexdigest()
        if not stale(o, sig):
            return s, 0, ""
        os.makedirs(os.path.dirname(o), exist_ok=True)
        r = run(cmd)
        if r.returncode == 0:
            open(o + ".cmd", "w").write(sig)
        return s, r.returncode, r.stderr[-3000:]
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        res = list(ex.map(build, jobs))
    bad = [r for r in res if r[1]]
    for s, _, err in bad[:4]:
        sys.stderr.write("%s:\n%s\n" % (s, err))
    if bad:
        sys.exit("link_recomp_elf: %d native sources failed to compile" % len(bad))
    natives = [o for _, o, _ in jobs[:nnat]]
    ui_objs = [o for _, o, _ in jobs[nnat:]]
    print("native objects: %d (+ %d menu)" % (len(natives), len(ui_objs)))

    # game data from the ROM: data symbols the native code uses, the function starts of the recompiler
    nm = run([targets.tool("llvm-nm"), "-u", "--format=just-symbols", *natives])
    open(os.path.join(B, "native_syms.txt"), "w").write("\n".join(sorted(set(nm.stdout.split()))) + "\n")
    pool = set()
    for f in man["native_files"]:
        pool.update(x[1:] for x in re.findall(r"&DAT_00[1-6][0-9a-f]{5}(?![0-9a-zA-Z_])", open(f, errors="replace").read()))
    open(os.path.join(B, "addr_taken_pool.txt"), "w").write("\n".join(sorted(pool)) + "\n")
    r = run([sys.executable, "tools/gen_data.py", "--addr-taken", os.path.join(B, "addr_taken_pool.txt"),
             "--code", a.code, "--report", os.path.join(B, "no-report.json"),
             "--starts", os.path.join(a.recomp, "manifest.json"), "--extra", os.path.join(B, "native_syms.txt"),
             "--out", os.path.join(B, "gamedata.s")])
    if r.returncode:
        sys.exit("link_recomp_elf: gen_data failed:\n" + r.stdout[-2000:] + r.stderr[-2000:])
    print(r.stdout.strip().splitlines()[-1])
    # the .code image, embedded (native/runtime/recomp_image.c copies it at start-up)
    cs = os.path.join(B, "codeimage.s")
    with open(cs, "w") as fh:
        fh.write('    .section .albwcode,"a"\n    .p2align 4\n    .globl albw_pe_code_image\nalbw_pe_code_image:\n'
                 '    .incbin "%s"\n    .globl albw_pe_code_size\n    .set albw_pe_code_size, %d\n'
                 % (os.path.abspath(a.code).replace("\\", "/"), os.path.getsize(a.code)))
    asm = []
    for s in (os.path.join(B, "gamedata.s"), cs):
        o = s[:-2] + ".o"
        r = run(cc + ["-c", s, "-o", o])
        if r.returncode:
            sys.exit("link_recomp_elf: cannot assemble %s:\n%s" % (s, r.stderr[-2000:]))
        asm.append(o)
    game = sorted(os.path.join(a.recomp, f) for f in os.listdir(a.recomp) if f.endswith(".o"))

    def link(extra_objs):
        rsp = os.path.join(B, "link.rsp")
        with open(rsp, "w") as fh:
            for x in natives + ui_objs + game + asm + extra_objs:
                fh.write('"%s"\n' % x.replace("\\", "/"))
        cmd = cc + ["-fuse-ld=lld", "-no-pie", "-o", a.out, "@" + rsp.replace("\\", "/"), *sdl_l, "-lm", "-lz",
                    "-lpthread", "-ldl", "-rdynamic",
                    "-Wl,--section-start=.albw_ro=0x30000000", "-Wl,--section-start=.albw_rw=0x30100000",
                    "-Wl,--section-start=.albw_zi=0x30200000",
                    "-Wl,--image-base=0x2FFF0000",   # headers just below: no file padding up to 0x30000000
                    "-Wl,--error-limit=0", "-Wl,-Map=" + a.out + ".map"]
        return run(cmd)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    r = link([])
    undefined = sorted(set(re.findall(r"undefined symbol: (\S+)", r.stdout + r.stderr)))
    if r.returncode and undefined:
        # tripwires (as link_pe.py): a game function nothing defines stops with its name when called
        out = ['/* generated by tools/link_recomp_elf.py: tripwires for unresolved symbols */',
               '#include "../../../native/runtime/runtime.h"', ""]
        nf = nd = 0
        for i, s in enumerate(undefined):
            if s.startswith(("data_", "DAT_")):
                out.append('__attribute__((aligned(16))) unsigned char stub_data_%d[4096] __asm__("%s");' % (i, s))
                nd += 1
            else:
                out.append('void stub_%d(void) __asm__("%s");' % (i, s))
                out.append('void stub_%d(void) { runtime_fatal("stub %s called from %%p", __builtin_return_address(0)); }' % (i, s))
                nf += 1
        sc = os.path.join(B, "stubs.c")
        open(sc, "w").write("\n".join(out) + "\n")
        so = os.path.join(B, "stubs.o")
        rr = run(cflags + ["-w", "-c", sc, "-o", so])
        if rr.returncode:
            sys.exit("link_recomp_elf: stubs failed:\n" + rr.stderr[-2000:])
        print("tripwire stubs: %d functions, %d data blocks" % (nf, nd))
        r = link([so])
    if r.returncode:
        sys.stderr.write((r.stdout + r.stderr)[-6000:])
        sys.exit("link_recomp_elf: link failed")
    print("linked %s (%.1f MB)" % (a.out, os.path.getsize(a.out) / 1e6))


if __name__ == "__main__":
    main()
