"""Build targets of the recompiled game: where each one's generated C, objects and tools live.

  windows   i686 PE, LLVM-MinGW (build/toolchains), linked by tools/link_pe.py --recomp
  linux     i386 ELF, linked by tools/link_recomp_elf.py: on Linux the system clang (-m32); on another
            host (cross-checking) the LLVM-MinGW clang with a 32-bit Linux sysroot, LORULE_LINUX_SYSROOT
            or build/linux-sysroot/root
"""
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MINGW_BIN = os.path.join(ROOT, "build", "toolchains", "llvm-mingw-20261117-ucrt-x86_64", "bin")
ON_LINUX = sys.platform.startswith("linux")


def _llvm_bin():
    """the LLVM bin folder build.sh chose on Linux (build/llvm_bin: the newest clang, Debian/Ubuntu), or None"""
    try:
        d = open(os.path.join(ROOT, "build", "llvm_bin")).read().strip()
        return d if os.path.isdir(d) else None
    except OSError:
        return None


def out_dir(target):
    """generated C + objects of the recompiled game"""
    return os.path.join(ROOT, "build", "recomp", "game" if target == "windows" else "game-" + target)


def nobj_dir(target):
    """native objects of the link"""
    return os.path.join(ROOT, "build", "nobj-pe-usa" if target == "windows" else "nobj-linux-recomp")


def linux_sysroot():
    return os.environ.get("LORULE_LINUX_SYSROOT") or os.path.join(ROOT, "build", "linux-sysroot", "root")


def cc(target):
    """C compiler command (without flags beyond the target) for a target"""
    if target == "windows":   # LLVM-MinGW from build/toolchains, else the one on PATH (cross-build preset)
        c = os.path.join(MINGW_BIN, "clang.exe" if os.name == "nt" else "clang")
        return [c if os.path.exists(c) else "clang", "--target=i686-w64-windows-gnu"]
    if ON_LINUX:
        d = _llvm_bin()
        return [os.path.join(d, "clang") if d else "clang", "-m32"]
    return [os.path.join(MINGW_BIN, "clang.exe" if os.name == "nt" else "clang"), "--target=i686-linux-gnu",
            "--sysroot=" + linux_sysroot()]


def tool(name):
    """an LLVM tool (llvm-nm, ...): the LLVM-MinGW one if present, else the one on PATH"""
    p = os.path.join(MINGW_BIN, name + (".exe" if os.name == "nt" else ""))
    if ON_LINUX and _llvm_bin():
        p = os.path.join(_llvm_bin(), name)
    return p if os.path.exists(p) else (shutil.which(name) or name)
