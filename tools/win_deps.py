#!/usr/bin/env python3
"""Fetch and prepare what the Windows PE build needs into build/win-deps (and build/toolchains).

  python3 tools/win_deps.py [--toolchain]     (CMake runs it: the windows-i686 preset)

  SDL3 3.4.20   the official MinGW development package (i686: import library + SDL3.dll)
  zlib 1.3.1    source, built here as a static i686 library with the LLVM-MinGW clang
  --toolchain   also LLVM-MinGW 20261117 (Windows host, x86_64-hosted UCRT build), unpacked to
                build/toolchains/ (Linux hosts: install an LLVM-MinGW release and put its bin/ on
                PATH, or pass -DALBW_LLVM_MINGW=<dir> to CMake)

Every download is checked against its SHA-256 before it is unpacked. Nothing here comes from the
game; nothing is downloaded when the files are already in place.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEPS = os.path.join(ROOT, "build", "win-deps")
SDL_VER, ZLIB_VER, LLVM_MINGW = "3.4.20", "1.3.1", "20261117"
FILES = {
    "sdl3": ("https://github.com/libsdl-org/SDL/releases/download/release-%s/SDL3-devel-%s-mingw.tar.gz" % (SDL_VER, SDL_VER),
             "d2d3bf3fb97a90b22e908a306d7362631ef1bab229d988fe6669595dc29cd9ed"),
    "zlib": ("https://github.com/madler/zlib/releases/download/v%s/zlib-%s.tar.gz" % (ZLIB_VER, ZLIB_VER),
             "9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23"),
    "llvm-mingw": ("https://github.com/mstorsjo/llvm-mingw/releases/download/%s/llvm-mingw-%s-ucrt-x86_64.zip"
                   % (LLVM_MINGW, LLVM_MINGW),
                   "4d002e330a0f703625aa5ccbc37e96f8f824413e163bfc7336774aabd2c3a412"),
}
ZLIB_SRC = ["adler32", "compress", "crc32", "deflate", "gzclose", "gzlib", "gzread", "gzwrite", "infback",
            "inffast", "inflate", "inftrees", "trees", "uncompr", "zutil"]


def fetch(name, dest):
    url, sha = FILES[name]
    if os.path.exists(dest) and hashlib.sha256(open(dest, "rb").read()).hexdigest() == sha:
        return dest
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    print("downloading %s" % url, flush=True)
    tmp = dest + ".part"
    with urllib.request.urlopen(url) as r, open(tmp, "wb") as fh:
        shutil.copyfileobj(r, fh)
    got = hashlib.sha256(open(tmp, "rb").read()).hexdigest()
    if got != sha:
        os.remove(tmp)
        sys.exit("win_deps: %s: SHA-256 %s, expected %s" % (url, got, sha))
    os.replace(tmp, dest)
    return dest


def safe_extract_tar(path, into):
    with tarfile.open(path) as t:
        base = os.path.realpath(into)
        for m in t.getmembers():
            if not os.path.realpath(os.path.join(into, m.name)).startswith(base + os.sep):
                sys.exit("win_deps: unsafe path in %s: %s" % (path, m.name))
        t.extractall(into)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--toolchain", action="store_true")
    ap.add_argument("--clang", default="clang")
    a = ap.parse_args()
    dl = os.path.join(DEPS, "dl")
    if a.toolchain:
        tc = os.path.join(ROOT, "build", "toolchains", "llvm-mingw-%s-ucrt-x86_64" % LLVM_MINGW)
        if not os.path.exists(os.path.join(tc, "bin", "clang.exe")):
            z = fetch("llvm-mingw", os.path.join(ROOT, "build", "toolchains", "llvm-mingw-%s-ucrt-x86_64.zip" % LLVM_MINGW))
            with zipfile.ZipFile(z) as zf:
                zf.extractall(os.path.dirname(tc))
        a.clang = os.path.join(tc, "bin", "clang")
    sdl = os.path.join(DEPS, "SDL3-%s" % SDL_VER, "i686-w64-mingw32")
    if not os.path.exists(os.path.join(sdl, "lib", "libSDL3.dll.a")):
        safe_extract_tar(fetch("sdl3", os.path.join(dl, "sdl3.tgz")), DEPS)
    zl = os.path.join(DEPS, "zlib-i686")
    lib = os.path.join(zl, "lib", "libz.a")
    if not os.path.exists(lib):
        src = os.path.join(DEPS, "zlib-%s" % ZLIB_VER)
        if not os.path.isdir(src):
            safe_extract_tar(fetch("zlib", os.path.join(dl, "zlib.tgz")), DEPS)
        for d in ("include", "lib", "obj"):
            os.makedirs(os.path.join(zl, d), exist_ok=True)
        objs = []
        for f in ZLIB_SRC:
            o = os.path.join(zl, "obj", f + ".o")
            subprocess.run([a.clang, "--target=i686-w64-windows-gnu", "-O2", "-c", os.path.join(src, f + ".c"), "-o", o],
                           check=True)
            objs.append(o)
        ar = os.path.join(os.path.dirname(a.clang), "llvm-ar") if os.path.dirname(a.clang) else "llvm-ar"
        subprocess.run([ar, "rcs", lib, *objs], check=True)
        for h in ("zlib.h", "zconf.h"):
            shutil.copy2(os.path.join(src, h), os.path.join(zl, "include", h))
    print("win_deps: SDL3 %s and zlib %s ready in %s" % (SDL_VER, ZLIB_VER, os.path.relpath(DEPS, ROOT)))


if __name__ == "__main__":
    main()
