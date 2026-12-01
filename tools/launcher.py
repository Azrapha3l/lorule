#!/usr/bin/env python3
"""ALBW launcher: prepares a playable game folder from your own decrypted .3ds.

  python tools/launcher.py                       window: pick the ROM and a folder, Prepare, Play
  python tools/launcher.py --cli ROM [--out DIR] the same steps without a window

The launcher only prepares; the game is then started from the folder:

  <folder>/albw.exe, SDL3.dll   built here, on this PC, from your ROM
  <folder>/game/                the game data extracted from the .3ds (romfs.bin, exefs.bin, region):
                                albw.exe reads it instead of the .3ds
  <folder>/saves/               in-game saves (saves/data: save states, texture packs)
  <folder>/config/              settings (config/state: logs, crash log)

Steps: 1 toolchain + SDL3 / zlib (tools/win_deps.py, downloaded once, SHA-256 checked) -> 2 verify
the ROM and extract it (tools/extract_code.py --game-dir) -> 3 function
signatures (tools/build_decomp.py --sources-only: the decomp's C prototypes, nothing compiled) ->
4 recompile the ROM's .code to C and compile it (tools/recomp/build_game.py) -> 5 link albw.exe with
the game data generated from the ROM (tools/link_pe.py --recomp) -> 6 saves/, config/.
Nothing from the ROM leaves this PC; re-run Prepare after updating the launcher.
"""
import argparse
import json
import os
import queue
import subprocess
import sys
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLCHAIN_BIN = os.path.join(ROOT, "build", "toolchains", "llvm-mingw-20261117-ucrt-x86_64", "bin")
SETTINGS = os.path.join(ROOT, "build", "launcher.json")
DEFAULT_OUT = os.path.join(ROOT, "build", "ALBW")


def steps(rom, out, jobs):
    """(title, command) of every preparation step."""
    py = sys.executable
    t = lambda name: os.path.join(ROOT, "tools", name)
    return [
        ("Toolchain and libraries", [py, t("win_deps.py"), "--toolchain"]),
        ("Verify and extract the ROM", [py, t("extract_code.py"), rom, "--region-out",
                                        os.path.join(ROOT, "build", "rom", "region"),
                                        "--game-dir", os.path.join(out, "game")]),
        ("Function signatures", [py, t("build_decomp.py"), "--arch", "windows", "--snapshot",
                                 os.path.join(ROOT, "decomp"), "--sources-only", "--jobs", str(jobs)]),
        ("Recompile the game code", [py, os.path.join(ROOT, "tools", "recomp", "build_game.py"),
                                     "--jobs", str(jobs)]),
        ("Link albw.exe", [py, t("link_pe.py"), "--jobs", str(jobs), "--recomp",
                           os.path.join(ROOT, "build", "recomp", "game"), "--out", os.path.join(out, "albw.exe"),
                           "--work", os.path.join(ROOT, "build", "launcher-work")]),
    ]


def prepare(rom, out, log, jobs=None):
    """Run every step; log(str) receives the output. Returns True when the folder is ready."""
    jobs = jobs or os.cpu_count() or 4
    out = os.path.abspath(out)
    if not os.path.isfile(rom):
        log("ROM not found: %s\n" % rom)
        return False
    os.makedirs(out, exist_ok=True)
    env = dict(os.environ)
    env["PATH"] = TOOLCHAIN_BIN + os.pathsep + env.get("PATH", "")
    env.pop("ALBW_CODE_REGION", None)   # the ROM decides (build/rom/region)
    todo = steps(rom, out, jobs)
    total = len(todo) + 1   # + folders
    for n, (title, cmd) in enumerate(todo, 1):
        log("\n== %d/%d  %s\n" % (n, total, title))
        p = subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, errors="replace",
                             creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        for line in p.stdout:
            log(line)
        if p.wait():
            log("\nFAILED: %s (exit %d)\n" % (title, p.returncode))
            return False
    log("\n== %d/%d  Folders\n" % (total, total))
    for d in ("saves", "config"):
        os.makedirs(os.path.join(out, d), exist_ok=True)
    log("Ready: %s\n" % os.path.join(out, "albw.exe"))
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
    root.title("A Link Between Worlds - Launcher")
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
            if isinstance(item, tuple):   # ("done", ok)
                ok = item[1]
                prep_b.config(state="normal")
                play_b.config(state="normal" if ready() else "disabled")
                status.config(text="Ready: press Play." if ok else "Preparation failed: see the log.")
            else:
                log.insert("end", item)
                log.see("end")
        root.after(100, pump)

    def ready():
        o = out_v.get()
        return os.path.isfile(os.path.join(o, "albw.exe")) and os.path.isfile(os.path.join(o, "game", "romfs.bin"))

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
        subprocess.Popen([os.path.join(o, "albw.exe")], cwd=o)

    prep_b = tk.Button(bar, text="Prepare", width=12, command=do_prepare)
    prep_b.pack(side="right", padx=4)
    play_b = tk.Button(bar, text="Play", width=12, command=do_play, state="normal" if ready() else "disabled")
    play_b.pack(side="right")
    root.after(100, pump)
    root.mainloop()


def main():
    ap = argparse.ArgumentParser(description="ALBW launcher (prepare a game folder from your .3ds)")
    ap.add_argument("--cli", metavar="ROM", help="prepare without a window")
    ap.add_argument("--out", default=None, help="game folder (default %s)" % DEFAULT_OUT)
    ap.add_argument("--jobs", type=int, default=None)
    a = ap.parse_args()
    if a.cli:
        ok = prepare(a.cli, a.out or DEFAULT_OUT, lambda t: (sys.stdout.write(t), sys.stdout.flush()), a.jobs)
        sys.exit(0 if ok else 1)
    gui()


if __name__ == "__main__":
    main()
