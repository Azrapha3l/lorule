#!/usr/bin/env python3
"""Lorule launcher: prepares a playable game folder from your own decrypted .3ds.

  python tools/launcher.py                       window: pick the ROM and a folder, Prepare, Play
  python tools/launcher.py --cli ROM [--out DIR] the same steps without a window
      --progress   also print "progress <0..1> <step>" lines and "wrong-input game <reason>" for a ROM that
                   cannot be used (RecompLauncher's setup step: recomplauncher.json)
      --if-needed  print "progress 1 Already built" and stop when the folder was built by this launcher
                   version from the same ROM (<folder>/.lorule-build)

The launcher only prepares; the game is then started from the folder:

  <folder>/lorule.exe, SDL3.dll   built here, on this PC, from your ROM
  <folder>/game/                the game data extracted from the .3ds (romfs.bin, exefs.bin, region):
                                lorule.exe reads it instead of the .3ds
  <folder>/saves/               in-game saves (saves/data: save states, texture packs)
  <folder>/config/              settings (config/state: logs, crash log)

Steps: 1 toolchain + SDL3 / zlib (tools/win_deps.py, downloaded once, SHA-256 checked) -> 2 verify
the ROM and extract it (tools/extract_code.py --game-dir) -> 3 find the functions in the ROM's .code,
recompile them to C and compile it (tools/recomp/build_game.py; no decompilation input) -> 4 link
lorule.exe with the game data generated from the ROM (tools/link_pe.py --recomp) -> 5 saves/, config/.
Nothing from the ROM leaves this PC; re-run Prepare after updating the launcher.
"""
import argparse
import json
import os
import queue
import subprocess
import sys
import threading

# Frozen ("Lorule Launcher.exe", tools/build_launcher.ps1): the exe sits in the source folder and is also the
# Python that runs every tool script (steps() and link_pe.py call sys.executable with a .py path).
FROZEN = getattr(sys, "frozen", False)
ROOT = (os.path.dirname(os.path.abspath(sys.executable)) if FROZEN
        else os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOLCHAIN_BIN = os.path.join(ROOT, "build", "toolchains", "llvm-mingw-20261117-ucrt-x86_64", "bin")
SETTINGS = os.path.join(ROOT, "build", "launcher.json")
DEFAULT_OUT = os.path.join(ROOT, "build", "Lorule")


def steps(rom, out, jobs):
    """(title, command) of every preparation step."""
    py = sys.executable
    t = lambda name: os.path.join(ROOT, "tools", name)
    return [
        ("Toolchain and libraries", [py, t("win_deps.py"), "--toolchain"]),
        ("Verify and extract the ROM", [py, t("extract_code.py"), rom, "--region-out",
                                        os.path.join(ROOT, "build", "rom", "region"),
                                        "--game-dir", os.path.join(out, "game")]),
        ("Recompile the game code", [py, os.path.join(ROOT, "tools", "recomp", "build_game.py"),
                                     "--jobs", str(jobs)]),
        ("Link lorule.exe", [py, t("link_pe.py"), "--jobs", str(jobs), "--recomp",
                           os.path.join(ROOT, "build", "recomp", "game"), "--out", os.path.join(out, "lorule.exe"),
                           "--work", os.path.join(ROOT, "build", "launcher-work")]),
    ]


# share of the whole preparation done when each step starts (progress lines), the last entry: folders
STEP_AT = (0.0, 0.05, 0.12, 0.85, 0.98)
STAMP = ".lorule-build"   # in the game folder: what it was built from (written last, removed first)


def version():
    try:
        return open(os.path.join(ROOT, "VERSION")).read().strip()
    except OSError:
        return "?"


def build_id(rom):
    st = os.stat(rom)
    return {"launcher": version(), "rom": os.path.abspath(rom), "size": st.st_size, "mtime": int(st.st_mtime)}


def is_built(rom, out):
    try:
        same = json.load(open(os.path.join(out, STAMP))) == build_id(rom)
    except (OSError, ValueError):
        return False
    return same and all(os.path.isfile(os.path.join(out, f)) for f in ("lorule.exe", os.path.join("game", "romfs.bin")))


# extract_code.py's reasons for refusing a ROM -> what the player is told (wrong-input)
ROM_PROBLEMS = (
    ("not a .3ds", "This is not a 3DS game file (.3ds, .cci or .cxi)."),
    ("encrypted", "This dump is encrypted: decrypt it first."),
    ("unsupported game .code", "This is not the USA release of A Link Between Worlds (or the dump is damaged)."),
    ("invalid", "The file is damaged or not a complete dump."),
)


def prepare(rom, out, log, jobs=None, progress=False):
    """Run every step; log(str) receives the output. Returns True when the folder is ready."""
    jobs = jobs or os.cpu_count() or 4
    out = os.path.abspath(out)
    if not os.path.isfile(rom):
        log("ROM not found: %s\n" % rom)
        if progress:
            log("wrong-input game The file was not found.\n")
        return False
    os.makedirs(out, exist_ok=True)
    try:
        os.remove(os.path.join(out, STAMP))
    except OSError:
        pass
    env = dict(os.environ)
    env["PATH"] = TOOLCHAIN_BIN + os.pathsep + env.get("PATH", "")
    env.pop("ALBW_CODE_REGION", None)   # the ROM decides (build/rom/region)
    todo = steps(rom, out, jobs)
    total = len(todo) + 1   # + folders
    for n, (title, cmd) in enumerate(todo, 1):
        log("\n== %d/%d  %s\n" % (n, total, title))
        if progress:
            log("progress %.2f %s\n" % (STEP_AT[n - 1], title))
        last = ""
        p = subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, errors="replace",
                             creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        for line in p.stdout:
            log(line)
            if line.strip():
                last = line.strip()
        if p.wait():
            log("\nFAILED: %s (exit %d)\n" % (title, p.returncode))
            if progress and cmd[1].endswith("extract_code.py"):
                why = next((m for k, m in ROM_PROBLEMS if k in last), "This file cannot be used: " + last)
                log("wrong-input game %s\n" % why)
            return False
    log("\n== %d/%d  Folders\n" % (total, total))
    if progress:
        log("progress %.2f Folders\n" % STEP_AT[-1])
    for d in ("saves", "config"):
        os.makedirs(os.path.join(out, d), exist_ok=True)
    link_texture_pack(out, log)
    for old in ("albw.exe", "albw.exe.map"):   # the game's earlier name (settings move by themselves)
        try:
            os.remove(os.path.join(out, old))
        except OSError:
            pass
    json.dump(build_id(rom), open(os.path.join(out, STAMP), "w"))
    if progress:
        log("progress 1 Ready\n")
    log("Ready: %s\n" % os.path.join(out, "lorule.exe"))
    return True


def link_texture_pack(out, log):
    """The game loads <game folder>/texture-pack. A pack kept next to the launcher (<launcher>/texture-pack)
    is linked there (a directory junction: nothing is copied) unless the game folder has its own."""
    src = os.path.join(ROOT, "texture-pack")
    dst = os.path.join(out, "texture-pack")
    if not os.path.isdir(src) or os.path.lexists(dst) or os.path.normcase(src) == os.path.normcase(dst):
        return
    if os.name == "nt":
        r = subprocess.run(["cmd", "/c", "mklink", "/J", dst, src], capture_output=True, text=True,
                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        ok = r.returncode == 0
    else:
        try:
            os.symlink(src, dst)
            ok = True
        except OSError:
            ok = False
    log(("Texture pack: %s -> %s\n" % (dst, src)) if ok else
        "Texture pack not linked; copy %s into the game folder\n" % src)


USA_TITLE = "00040000000EC300"   # a pack made for several releases: the USA folder is the one the game uses


def find_pack_root(names):
    """The folder inside a texture pack zip that holds the textures (tex1_*.png / .dds), however deep it is
    (Henriko Magnifico's 4K pack: '<pack name>/user/load/textures/00040000000EC300/'). The folder with
    pack.json when there is one, else the folder all textures share. None when the zip has no textures."""
    import posixpath
    import re
    tex = [n for n in names if re.match(r"(?i)tex1_.*\.(png|dds)$", posixpath.basename(n))]
    if not tex:
        return None
    usa = [n for n in tex if "/%s/" % USA_TITLE in "/" + n]
    if usa and len(usa) < len(tex):
        tex = usa
    packs = [posixpath.dirname(n) for n in names if posixpath.basename(n).lower() == "pack.json"]
    best, count = None, 0
    for d in packs:
        c = sum(1 for n in tex if n.startswith(d + "/") or not d)
        if c > count:
            best, count = d, c
    if best is not None and count == len(tex):
        return best
    common = posixpath.dirname(tex[0])
    for n in tex[1:]:
        while common and not n.startswith(common + "/"):
            common = posixpath.dirname(common)
    return common


def import_texture_pack(zip_path, out, log):
    """Unpack the texture folder of a texture pack zip (find_pack_root) into <game folder>/texture-pack,
    replacing the pack there (a linked pack is unlinked, its files are left alone). Returns True when done."""
    import shutil
    import zipfile
    dest = os.path.join(os.path.abspath(out), "texture-pack")
    try:
        z = zipfile.ZipFile(zip_path)
    except (OSError, zipfile.BadZipFile) as e:
        log("Not a zip file: %s (%s)\n" % (zip_path, e))
        return False
    with z:
        names = [i.filename for i in z.infolist() if not i.is_dir()]
        root = find_pack_root(names)
        if root is None:
            log("No textures (tex1_*.png) in %s: not a Citra / Azahar texture pack\n" % zip_path)
            return False
        pre = root + "/" if root else ""
        todo = [n for n in names if n.startswith(pre)]
        log("Texture pack: %d files from '%s' in %s\n" % (len(todo), root or "(top)", os.path.basename(zip_path)))
        pj = next((n for n in todo if n[len(pre):].lower() == "pack.json"), None)
        if pj:
            try:
                meta = json.loads(z.read(pj).decode("utf-8", "replace"))
                opts = meta.get("options") if isinstance(meta.get("options"), dict) else {}
                if not (opts.get("use_new_hash") or meta.get("use_new_hash")):   # Citra: under "options"
                    log("Warning: this pack uses the old texture hash; Lorule only finds packs with "
                        "\"use_new_hash\": true, so its textures may not show\n")
            except ValueError:
                pass
        tmp = dest + ".importing"
        if os.path.isdir(tmp):
            shutil.rmtree(tmp)
        os.makedirs(tmp)
        for k, n in enumerate(todo, 1):
            rel = n[len(pre):]
            parts = [p for p in rel.split("/") if p not in ("", ".")]
            if not parts or ".." in parts or ":" in rel:
                continue   # never write outside the folder
            target = os.path.join(tmp, *parts)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with z.open(n) as src, open(target, "wb") as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
            if k % 50 == 0 or k == len(todo):
                log("  %d / %d\n" % (k, len(todo)))
    if os.path.lexists(dest):
        try:
            os.readlink(dest)   # a symlink or (Windows) a directory junction
            is_link = True
        except (OSError, ValueError):
            is_link = False
        if is_link:
            os.rmdir(dest) if os.name == "nt" else os.unlink(dest)   # the link only, not what it points at
        else:
            shutil.rmtree(dest)
    os.replace(tmp, dest)
    log("Texture pack installed: %s\n" % dest)
    return True


def load_settings():
    try:
        return json.load(open(SETTINGS))
    except (OSError, ValueError):
        return {}


def save_settings(s):
    os.makedirs(os.path.dirname(SETTINGS), exist_ok=True)
    json.dump(s, open(SETTINGS, "w"), indent=1)


def gui():
    import tkinter as tk
    from tkinter import filedialog, messagebox, scrolledtext
    s = load_settings()
    root = tk.Tk()
    root.title("Lorule Launcher")
    ico = os.path.join(ROOT, "native", "res", "lorule.ico")
    if os.name == "nt" and os.path.isfile(ico):
        try:
            root.iconbitmap(default=ico)
        except tk.TclError:
            pass
    root.geometry("760x520")
    rom_v = tk.StringVar(value=s.get("rom", ""))
    out_v = tk.StringVar(value=s.get("out", DEFAULT_OUT))
    frm = tk.Frame(root, padx=10, pady=8)
    frm.pack(fill="x")
    for r, (label, var, pick) in enumerate((
            ("Your decrypted .3ds", rom_v, lambda: rom_v.set(filedialog.askopenfilename(
                filetypes=[("3DS game", "*.3ds *.cci *.cxi"), ("All files", "*.*")]) or rom_v.get())),
            ("Game folder", out_v, lambda: out_v.set(filedialog.askdirectory() or out_v.get())))):
        tk.Label(frm, text=label, width=18, anchor="w").grid(row=r, column=0, sticky="w")
        tk.Entry(frm, textvariable=var, width=70).grid(row=r, column=1, sticky="we", padx=4)
        tk.Button(frm, text="Browse...", command=pick).grid(row=r, column=2)
    frm.columnconfigure(1, weight=1)
    bar = tk.Frame(root, padx=10)
    bar.pack(fill="x")
    status = tk.Label(bar, text="Pick your ROM, then Prepare (the first run downloads the toolchain and takes a few minutes).",
                      anchor="w")
    status.pack(side="left", fill="x", expand=True)
    log = scrolledtext.ScrolledText(root, height=20, font=("Consolas", 9))
    log.pack(fill="both", expand=True, padx=10, pady=8)
    q = queue.Queue()

    def pump():
        while True:
            try:
                item = q.get_nowait()
            except queue.Empty:
                break
            if isinstance(item, tuple):   # ("done", ok[, what])
                ok = item[1]
                prep_b.config(state="normal")
                pack_b.config(state="normal")
                play_b.config(state="normal" if ready() else "disabled")
                if len(item) > 2:
                    status.config(text="Texture pack installed." if ok else "The texture pack was not installed: see the log.")
                else:
                    status.config(text="Ready: press Play." if ok else "Preparation failed: see the log.")
            else:
                log.insert("end", item)
                log.see("end")
        root.after(100, pump)

    def ready():
        o = out_v.get()
        return os.path.isfile(os.path.join(o, "lorule.exe")) and os.path.isfile(os.path.join(o, "game", "romfs.bin"))

    def do_prepare():
        rom, out = rom_v.get().strip(), out_v.get().strip()
        if not rom or not os.path.isfile(rom):
            messagebox.showerror("Launcher", "Pick your decrypted .3ds first.")
            return
        save_settings({"rom": rom, "out": out})
        prep_b.config(state="disabled")
        play_b.config(state="disabled")
        status.config(text="Preparing...")
        threading.Thread(target=lambda: q.put(("done", prepare(rom, out, q.put))), daemon=True).start()

    def do_play():
        o = out_v.get()
        subprocess.Popen([os.path.join(o, "lorule.exe")], cwd=o)

    def do_pack():
        out = out_v.get().strip()
        if not out:
            messagebox.showerror("Launcher", "Pick the game folder first.")
            return
        z = filedialog.askopenfilename(title="Texture pack zip (as downloaded)",
                                       filetypes=[("Zip file", "*.zip"), ("All files", "*.*")])
        if not z:
            return
        dest = os.path.join(out, "texture-pack")
        if os.path.lexists(dest) and not messagebox.askyesno(
                "Launcher", "The game folder already has a texture pack:\n%s\n\nReplace it?" % dest):
            return
        prep_b.config(state="disabled")
        pack_b.config(state="disabled")
        status.config(text="Installing the texture pack...")
        threading.Thread(target=lambda: q.put(("done", import_texture_pack(z, out, q.put), "pack")),
                         daemon=True).start()

    prep_b = tk.Button(bar, text="Prepare", width=12, command=do_prepare)
    prep_b.pack(side="right", padx=4)
    play_b = tk.Button(bar, text="Play", width=12, command=do_play, state="normal" if ready() else "disabled")
    play_b.pack(side="right")
    pack_b = tk.Button(bar, text="Texture pack...", width=14, command=do_pack)
    pack_b.pack(side="right", padx=4)
    root.after(100, pump)
    root.mainloop()


DIST_DIRS = ("tools", "native", "third_party")
DIST_FILES = ("LICENSE", "README.md", "VERSION", "recomplauncher.json")


def make_dist(dest):
    """Copy what the launcher needs next to it (tools/build_launcher.ps1): the files of DIST_DIRS and
    DIST_FILES that Git tracks or does not ignore, so nothing generated or taken from a ROM is copied."""
    import shutil
    out = subprocess.run(["git", "-C", ROOT, "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--",
                          *DIST_DIRS, *DIST_FILES], capture_output=True, check=True).stdout
    files = sorted({f for f in out.decode("utf-8").split("\0") if f and os.path.isfile(os.path.join(ROOT, f))})
    if os.path.isdir(dest):
        shutil.rmtree(dest)
    for f in files:
        d = os.path.join(dest, f)
        os.makedirs(os.path.dirname(d), exist_ok=True)
        shutil.copy2(os.path.join(ROOT, f), d)
    print("copied %d files to %s" % (len(files), dest))


def run_script(argv):
    """Frozen exe as `python script.py args`: run a tool script from the source folder."""
    import runpy
    if os.name == "nt":
        # the frozen exe is a windowed program with no console: every console program a tool starts
        # (clang, lld, ...) would open its own window, so start them all without one
        _init = subprocess.Popen.__init__

        def _no_window(self, *a, **k):
            if not k.get("creationflags"):
                k["creationflags"] = subprocess.CREATE_NO_WINDOW
            _init(self, *a, **k)
        subprocess.Popen.__init__ = _no_window
    path = os.path.abspath(argv[0])
    sys.argv = [path] + argv[1:]
    sys.path.insert(0, os.path.dirname(path))
    runpy.run_path(path, run_name="__main__")


def tool_imports():
    """Standard-library modules the tool scripts import (bundled into the frozen exe)."""
    import ast
    names = set()
    for d, _, files in os.walk(os.path.join(ROOT, "tools")):
        for f in files:
            if not f.endswith(".py"):
                continue
            try:
                tree = ast.parse(open(os.path.join(d, f), encoding="utf-8").read())
            except (SyntaxError, UnicodeDecodeError, ValueError):
                continue
            for n in ast.walk(tree):
                if isinstance(n, ast.Import):
                    names.update(a.name for a in n.names)
                elif isinstance(n, ast.ImportFrom) and n.module and not n.level:
                    names.add(n.module)
    return sorted(m for m in names if m.split(".")[0] in sys.stdlib_module_names)


def attach_std_streams():
    """The frozen launcher is a windowed program: Python gives it no sys.stdout / sys.stderr even when the
    program that started it (RecompLauncher's setup step) reads its output through pipes. Use those."""
    if os.name != "nt" or (sys.stdout is not None and sys.stderr is not None):
        return
    import ctypes
    import msvcrt
    k32 = ctypes.windll.kernel32
    k32.GetStdHandle.restype = ctypes.c_void_p
    for num, name in ((-11, "stdout"), (-12, "stderr")):
        if getattr(sys, name) is not None:
            continue
        h = k32.GetStdHandle(num)
        if not h or h == ctypes.c_void_p(-1).value:
            continue
        try:
            fd = msvcrt.open_osfhandle(h, os.O_WRONLY)
            setattr(sys, name, open(fd, "w", buffering=1, encoding="utf-8", errors="replace"))
        except OSError:
            pass


def main():
    attach_std_streams()
    if FROZEN and len(sys.argv) > 1 and sys.argv[1].lower().endswith(".py"):
        run_script(sys.argv[1:])
        return
    if len(sys.argv) == 3 and sys.argv[1] == "--make-dist":
        make_dist(os.path.abspath(sys.argv[2]))
        return
    if sys.argv[1:] == ["--list-imports"]:
        print("\n".join(tool_imports()))
        return
    ap = argparse.ArgumentParser(description="Lorule launcher (prepare a game folder from your .3ds)")
    ap.add_argument("--cli", metavar="ROM", help="prepare without a window")
    ap.add_argument("--out", default=None, help="game folder (default %s)" % DEFAULT_OUT)
    ap.add_argument("--jobs", type=int, default=None)
    ap.add_argument("--progress", action="store_true", help='print "progress" / "wrong-input" lines (RecompLauncher)')
    ap.add_argument("--if-needed", action="store_true", help="do nothing when already built from this ROM")
    ap.add_argument("--import-pack", metavar="ZIP", help="install a texture pack zip (as downloaded) into the game folder")
    a = ap.parse_args()

    def out(t):
        if sys.stdout is not None:
            sys.stdout.write(t)
            sys.stdout.flush()
    if a.import_pack:
        sys.exit(0 if import_texture_pack(a.import_pack, a.out or DEFAULT_OUT, out) else 1)
    if a.cli:
        folder = os.path.abspath(a.out or DEFAULT_OUT)
        if a.if_needed and os.path.isfile(a.cli) and is_built(a.cli, folder):
            out("progress 1 Already built\n")
            sys.exit(0)
        ok = prepare(a.cli, folder, out, a.jobs, progress=a.progress)
        sys.exit(0 if ok else 1)
    gui()


if __name__ == "__main__":
    main()
