# Windows launcher: prepare once, link on the player's PC

Decision (2026-11-30): the launcher builds `albw.exe` on the player's PC from their .3ds, the way
the user's EoW recomp (trirod) works: the launcher extracts the game data from the .3ds into
`game/`, builds the exe from it, and the exe runs from the extracted files only (it never opens
the .3ds). The distributed package holds no game data; everything ROM-derived is made locally.

## Package layout (what we ship / what the launcher creates)

```
ALBW/
  ALBW Launcher.exe        prepare: pick .3ds, verify, extract, link (re-run after updates)
  albw.exe, SDL3.dll       created by the launcher (albw.exe) / shipped (SDL3.dll)
  game/                    created: code.bin, region, gamedata.s/.obj, extracted romfs + exefs
  saves/                   created: in-game saves, save states (ALBW_SAVE_DIR)
  config/                  created: layout.cfg, input.cfg, program cache (XDG_* -> here)
  engine/                  shipped, no game data:
    obj/decomp/*.obj         normalized decomp objects (build/decomp-windows, report.json paths made relative)
    obj/native/*.o           native layer objects (build/nobj-pe-usa)
    obj/boolret.obj, thunks.obj   adapters (depend only on the objects)
    decomp/                  jobs.json, eu_usa_map.json, addr_taken.txt, boolret.txt,
                             src/ghidra_fallback headers (gamecode.usa_start_fixes reads them)
    tools/                   gen_data.py, gamecode.py, coff_sym.py, x87check.py, link_pe.py, extract_code.py
    toolchain/               LLVM-MinGW subset: clang, ld.lld, llvm-objdump, llvm-nm, mingw
                             i686 libs/crt + headers needed by stubs.c, compiler-rt builtins
    python/                  embeddable CPython (the tools are Python), or freeze the launcher
```

## Launcher steps (on the player's PC)

1. Pick the .3ds (dialog; remember the path in config/). Verify product code (CTR-P-BZLE for the
   USA engine build; the engine is built per region) and the .code hash (tools/extract_code.py).
2. Extract `.code` -> `game/usa_code.bin`; extract exefs + romfs -> `game/exefs/`, `game/romfs/`.
3. `gen_data.py --coff` -> `game/gamedata.s`, assemble -> `game/gamedata.obj`.
4. Link (link_pe.py in a new `--prebuilt engine/` mode: no native compile, no build_decomp;
   inputs = gamedata.obj + engine objects; stubs from the linker's undefined list; x87 fix).
5. Write `albw.exe` next to the launcher; create `saves/`, `config/`. Show "Ready" + Play button.

## Changes needed in the code

- `tools/link_pe.py`: `--prebuilt DIR` (object lists from files, relative paths, no compile).
- `tools/package_win.py` (dev side): assemble `engine/` from a full build + toolchain subset;
  check no ROM-derived file goes in (gamedata.*, *_code.bin, missing_functions.txt, shots).
- Native: read game files from `game/romfs` / `game/exefs` when present instead of the .3ds
  (`native/sdk/fs.c`, `native/assets/romfs.c` read NCCH offsets with pread today); default
  `ALBW_SAVE_DIR=<exe dir>/saves`, `XDG_CONFIG_HOME`-equivalent `<exe dir>/config`
  (entry.c portable mode already maps both to one folder: point it at the exe's folder).
- Launcher UI: small native Win32 or Python+tkinter app; GUI subsystem for `albw.exe` (-mwindows)
  with the log in config/albw.log.

## Size and time (estimates)

Toolchain subset ~100-150 MB, engine objects ~60 MB (compressible), link 1-2 minutes on the
player's PC (measured here: full link incl. gen_data, x87 pass about 55-70 s).
