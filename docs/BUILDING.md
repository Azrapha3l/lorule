# Building Lorule (Windows PE and Linux ELF)

Lorule builds the game from your own ROM: `tools/recomp/build_game.py` finds the functions in the
ROM's ExeFS `.code` (`tools/recomp/discover.py`) and recompiles them to C; the native platform layer
(`native/`: SDL3 window/input/audio, the 3DS SDK and graphics replacements) is compiled next to it,
and the game data is generated from the ROM (`tools/gen_data.py`). No decompilation is involved.

You need your own decrypted dump of the **USA** release (`CTR-P-BZLE`). The build reads the game code
from it into `build/rom/` (ignored by Git); nothing from it is committed or packaged.

## Windows: the launcher (recommended)

`Lorule Launcher.exe` (or `Lorule Launcher.cmd`, or `python tools/launcher.py --cli <rom.3ds> --out <folder>`)
prepares a game folder: it extracts the ROM into `game/`, recompiles the game code
(`tools/recomp/build_game.py`), links `lorule.exe` (`tools/link_pe.py`) and creates `saves/` and
`config/`. About 1–2 minutes once the toolchain is downloaded (LLVM-MinGW 20261117, SDL3 3.4.20,
zlib 1.3.1: fetched into `build/` on the first run, SHA-256 checked).

Texture packs (Citra/Azahar format) go in `<game folder>/texture-pack/` (or set `LORULE_TEXTURE_PACK`).
A `texture-pack` folder next to the launcher is linked there by Prepare (a junction, nothing copied).

`tools/build_launcher.ps1` freezes the launcher into `Lorule Launcher.exe` (PyInstaller, installed into
`build/launcher-venv` on the first run) and assembles `dist/Lorule/`, the folder to zip and hand out:
the exe plus `tools/`, `native/`, `third_party/`, LICENSE, README.md, VERSION (only files Git tracks or
does not ignore: nothing from `build/` or a ROM). The exe is also the Python that runs the tool
scripts, so it stays next to those folders; players need neither Python nor Git. `-NoDist` builds only
the exe (a copy in the source folder works on the checkout).

```powershell
powershell -ExecutionPolicy Bypass -File tools\build_launcher.ps1 -Bump patch
```

The version is the `VERSION` file (major.minor.patch). `-Bump patch` raises it for a small revision
(0.2.23 -> 0.2.24), `-Bump minor` for a milestone (-> 0.3.0), `-Bump major` (-> 1.0.0); leave it out
to rebuild the same version. Commit `VERSION`, then publish `dist\Lorule-v<VERSION>-Windows-x64.zip` as
the GitHub release tagged `v<VERSION>` (RecompLauncher installs from the latest release).

## Windows: CMake + Ninja

Tools: Python 3.8+, CMake 3.25+, Ninja.

```powershell
cmake --preset windows-i686 -DALBW_ROM="C:/path/to/your USA game.3ds"
cmake --build --preset windows-i686
```

Output: `build/win/lorule.exe` and `build/win/SDL3.dll`. Start it with the ROM path in `ALBW_ROM`
(or a `rom.3ds` in the working folder). Settings and saves go under `%USERPROFILE%/.config/lorule` and
`%USERPROFILE%/.local/share/lorule` (or `ALBW_DATA_DIR` for a portable folder); earlier `albw-port`
folders are moved to `lorule` on the first start, and every `ALBW_*` environment variable can also be
given as `LORULE_*`. Controls are in README.md (Esc opens the menu).

## Linux

```sh
./build.sh /path/to/your/usa.3ds      # once: installs packages, builds SDL3 if needed
./run.sh
cmake --preset linux-x86 -DALBW_ROM=/path/to/game.3ds && cmake --build --preset linux-x86   # the same
```

`tools/recomp/build_game.py --target linux` recompiles the code and `tools/link_recomp_elf.py` links
`build/lorule` (32-bit ELF). The game data sits at 0x30000000.. and the program right after it, clear of
the 3DS addresses the game code uses as literals.

The Linux link can be checked from Windows without running it: with a 32-bit Debian sysroot in
`build/linux-sysroot/root` (`LORULE_LINUX_SYSROOT`; libc6-dev, libgcc-14-dev, zlib1g-dev, libsdl3-dev,
libegl-dev, libgl-dev, libx11-dev and their header dependencies, i386), the same two commands
cross-build with the LLVM-MinGW clang. Cross-building the Windows PE from Linux: put an LLVM-MinGW
release's `bin/` first on PATH and use the `linux-cross-windows` preset.

## How the Windows build differs from the Linux one

| Linux (ELF) | Windows (PE) |
|---|---|
| `--section-start` places the game data at 0x30000000 / 0x30100000 / 0x30200000 | staging copies + a start-up copy to those addresses (`gen_data.py --coff`, `native/runtime/pe_gamedata.c`) |
| start-up reservations in `native/runtime/recomp_image.c` | the same in `native/runtime/pe_gamedata.c` (program based at 0x60000000) |
| GL entry points called directly | cdecl→stdcall thunks for every `SDL_GL_GetProcAddress` result |
| POSIX | `native/include/albw_pe_compat.h`, `native/include/pe/`, `native/runtime/win_posix.c` |

## Known limits

- Only the USA release: the recompiler's address mapping is the USA layout.
- Save states are not available in the recompiled game yet.
- The crash log gives addresses; look them up in the `.map` file next to the program.
- The profiler (`ALBW_PROFILE`) is Linux only.
- Windows: console subsystem (a console window opens with the game log).
