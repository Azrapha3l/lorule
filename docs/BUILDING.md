# Building with CMake + Ninja (Windows PE and Linux ELF)

The build steps are the project's own tools (`tools/build_decomp.py`, `tools/gen_data.py`,
`tools/link.sh` / `tools/link_pe.py`); CMake + Ninja order them and run them incrementally.
`./build.sh` still works on Linux and stays the way to install the Linux packages.

You need your own decrypted ROM dump: the **USA** (`CTR-P-BZLE`) or **European** (`CTR-P-BZLP`)
release. The build reads the game code from it into `build/rom/` (ignored by Git); nothing from it
is committed or packaged. The finished game must be run with the same release it was built from.

## Windows: the launcher (recompiled game, recommended)

`Lorule Launcher.exe` (or `Lorule Launcher.cmd` or `python tools/launcher.py --cli <rom.3ds> --out <folder>`) prepares a game
folder from your ROM. It extracts the ROM into `game/`, statically recompiles the ROM's own ExeFS `.code`
to C (`tools/recomp/build_game.py`), links `lorule.exe` (`tools/link_pe.py --recomp`), and creates `saves/`
and `config/`. The decomp sources are only read for function signatures (`build_decomp.py
--sources-only`; nothing from them is compiled). This build fixes the animation freeze of the
decomp-based exe below. Takes about 1–3 minutes (once the toolchain is downloaded).

`tools/build_launcher.ps1` freezes the launcher into `Lorule Launcher.exe` (PyInstaller, installed into
`build/launcher-venv` on the first run) and assembles `dist/Lorule/`, the folder to zip and hand out:
the exe plus `tools/`, `native/`, `decomp/`, `third_party/`, LICENSE, README.md, VERSION (only files Git
tracks or does not ignore: nothing from `build/` or a ROM). The exe is also the Python that runs the
tool scripts, so it stays next to those folders; players need neither Python nor Git. The toolchain,
SDL3 and zlib are downloaded by the launcher on the player's PC (SHA-256 checked); the player supplies
the ROM. `-NoDist` builds only the exe (a copy in the source folder works on the checkout).

```powershell
powershell -ExecutionPolicy Bypass -File tools\build_launcher.ps1
```

## Windows 10/11 (decomp-based PE, CMake, no WSL)

Tools: Python 3.8+, CMake 3.25+, Ninja. Everything else is fetched into `build/` on the first
build and checked against SHA-256: LLVM-MinGW 20261117 (UCRT, i686 target), SDL3 3.4.20 (MinGW
development package), zlib 1.3.1 (built locally).

```powershell
cmake --preset windows-i686 -DALBW_ROM="C:/path/to/your USA game.3ds"
cmake --build --preset windows-i686
```

Output: `build/win/lorule.exe` (one 32-bit PE with the game code in it) and `build/win/SDL3.dll`.
Start it with the ROM path in `ALBW_ROM` (or a `rom.3ds` in the working folder):

```powershell
$env:ALBW_ROM = "C:/path/to/your USA game.3ds"; build/win/lorule.exe
```

Settings and saves use the same files as on Linux, under `%USERPROFILE%/.config/lorule` and
`%USERPROFILE%/.local/share/lorule` (or `ALBW_DATA_DIR` for a portable folder). Earlier `albw-port` folders are moved to `lorule` on the first start, and every `ALBW_*` environment variable can also be given as `LORULE_*`. Controls are
in README.md (Esc opens the menu).

## Linux

With a USA ROM, `./build.sh` builds the recompiled game, as the Windows launcher does:
`tools/recomp/build_game.py --target linux` recompiles the ROM's `.code` to C and
`tools/link_recomp_elf.py` links `build/lorule` (32-bit ELF); `./run.sh` starts it. A European ROM,
or `LORULE_DECOMP=1`, still uses the decomp build below (`build/albw`).

The Linux link can be checked from Windows without running it: with a 32-bit Debian sysroot in
`build/linux-sysroot/root` (`LORULE_LINUX_SYSROOT`; libc6-dev, libgcc-14-dev, zlib1g-dev, libsdl3-dev,
libegl-dev, libgl-dev, libx11-dev and their header dependencies, i386), the same two commands cross-build
with the LLVM-MinGW clang.

```sh
./build.sh /path/to/game.3ds          # once: installs packages, builds SDL3 if needed
cmake --preset linux-x86 -DALBW_ROM=/path/to/game.3ds
cmake --build --preset linux-x86      # -> build/albw, the same ELF as tools/link.sh
```

Cross-building the Windows PE from Linux: put an LLVM-MinGW release's `bin/` first on PATH and
use the `linux-cross-windows` preset.

## How the Windows build differs (why the extra tools)

| ELF step | Windows PE equivalent |
|---|---|
| `llvm-objcopy` localize / weaken / add-symbol (unsupported for COFF) | `tools/coff_sym.py`: weak externals for every export, private names for the rest |
| `ld.lld -r` + per-symbol objcopy (boolret) | strong adapters calling the decompiled body (`boolret.py --coff`) |
| `--section-start` for the game data at 0x30000000 / 0x30100000 / 0x30200000 | absolute data symbols + a start-up copy (`gen_data.py --coff`, `native/runtime/pe_gamedata.c`) |
| `--redefine-syms` aliases, wraps | `-alternatename` directives |
| C++ methods: `this` on the stack | the C++ decomp units use `i686-pc-windows-itanium` (MinGW i386 would pass `this` in ecx) |
| GL entry points called directly | cdecl→stdcall thunks for every `SDL_GL_GetProcAddress` result |
| POSIX calls the native layer uses | `native/include/albw_pe_compat.h`, `native/include/pe/`, `native/runtime/win_posix.c` |

## Known limits (Windows build, current state)

- The USA build reaches the title screen; play past it is untested. Three USA functions have no
  decompiled source (`001B369C 00220F20 00221378`, vtable slots): calling one stops with a named
  fatal error (`albw_missing_fn`, list in `build/data/missing_functions.txt`) until it is ported.
- Save states are not available yet (no `.ssmap` from the PE linker map, no cross-build
  conversion: `ss_convert.c` reads ELF images).
- No descriptive symbol aliases (`native/names.txt`); the crash log gives module offsets
  (look them up in `build/win/lorule.exe.map`).
- The profiler (`ALBW_PROFILE`) is Linux only.
- Console subsystem: a console window opens with the game log.
