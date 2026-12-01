# Lorule – A Link Between Worlds on PC

A native build of *The Legend of Zelda: A Link Between Worlds* (Nintendo 3DS) for Windows and Linux.
The game code is statically recompiled from your own ROM to C on your PC (`tools/recomp`); graphics,
sound, input and files are rewritten with SDL3 + OpenGL. No emulator. A fork of
[albw-native](https://github.com/spacestate1/albw-native) (see [Credits](#credits)).

<p align="center"><img src="docs/screenshots/title.png" alt="Title screen running in the port (top and bottom screen)" width="400"></p>

**Work in progress.** Playable through large parts of the story; expect bugs. See [Status](#status).

## You need your own game

No game data is included: no ROM, keys, assets or saves. You need your own **decrypted dump of the
USA release**:

```
0494 - The Legend of Zelda - A Link Between Worlds (USA) Decrypted.3ds
```

`.code` SHA-1 (what the build checks): `e6ab7d66ee62e879248b0660aaf38d22202e604b`. The filename does
not matter. The European and Japanese releases are not supported by the recompiler yet.

## Play

### Linux: build from source

```
./build.sh /path/to/your/game.3ds
./run.sh
```

`build.sh` installs what it needs (asks for sudo), reads the game code from your ROM, recompiles it
and links `build/lorule`. Fedora, Ubuntu, Mint, Debian, Arch (enable `[multilib]`), openSUSE; it needs
clang 19 or newer (Ubuntu 22.04 / Mint 21: get one from [apt.llvm.org](https://apt.llvm.org)). On the
Steam Deck it builds inside distrobox. `tools/make_appimage.sh` packs the build as an AppImage.

### Windows

Run `Lorule Launcher.exe`, pick your decrypted `.3ds` and a folder, press Prepare, then Play. The
launcher extracts the ROM, recompiles its game code into a native Windows program (`lorule.exe`) on
your PC, and creates `saves\` and `config\` next to it. Nothing from the ROM leaves your PC. Building
the launcher and its distribution folder: [docs/BUILDING.md](docs/BUILDING.md).

## Controls

Keyboard (rebind anything in Esc > Controls); controllers work too, with the buttons where they
are on a 3DS.

| 3DS | Key | | 3DS | Key |
|---|---|---|---|---|
| Circle pad | arrow keys | | L / R | Q / W |
| A | X | | Start | Enter |
| B | Z | | Select | Backspace |
| X | S | | D-pad | I J K L |
| Y | A | | Touch screen | mouse on the bottom screen |

| Key | Action |
|---|---|
| Esc (controller: L3+R3 or Guide) | menu: window, layout, controls, save states, reset game, quit |
| F5 | one window or two windows |
| F6 / F7 | save state / load state |
| F9 | single-screen mode on / off |
| F10 | widescreen top screen (a wider view, not stretched) |
| PageDown / PageUp | zoom out / back in: the top screen shows more of the world (also Ctrl + mouse wheel, and the slider in Esc > Video) |
| F12 | screenshot |

### Single-screen mode

One window shows one screen at a time – handy on a laptop, TV or the Steam Deck. Turn it on with
**F9** (or Esc > Video).

- The top screen (the game) is shown; **Tab** (controller: right-stick click) flips to the bottom
  screen and back. The bottom screen slides up over the top one and back down.
- **Start** pauses the game and brings up the bottom screen (map, Gear, Items), with the music
  muffled; Start again goes back to the game (closing Gear or Items if open). **Select** opens the
  game's own pause menu.
- On the bottom screen the **D-pad** moves a selector between buttons and items and **A** taps the
  selected one – no mouse needed.
- When an item in Gear or Items is picked, its description (which the game shows on the top screen)
  appears beside the bottom screen.
- At the title the bottom screen's "Press A" is shown on the top screen; the save list slides up
  when it appears, and the game slides back when you start playing (or go back to the title).
- Your equipped items (X, Y and B) are shown as small round icons in the bottom-right corner of
  the top screen; empty slots are left out. Turn this off with Esc > Video > **Items shown**.

Saves and save states live in `~/.local/share/lorule/`, settings in `~/.config/lorule/` (Windows: the
`saves\` and `config\` folders next to `lorule.exe`).

### Language

The European game has English, French, German, Italian and Spanish text; the USA game has English.
By default the game follows
your computer's language (English for any other). To choose: Esc > **File** > **Language**, then File > **Reset game**
(the text loads at start-up). The same setting is the `language` line in `layout.cfg` (`system`, `en`, `fr`, `de`, `it`,
`es`); `ALBW_LANGUAGE=<fr|de|it|es|en or a 3DS code 0-11>` overrides it.

**Portable mode:** create a folder named `lorule-data` next to the AppImage (or the program) and
everything – saves, save states, settings, screenshots, logs – is kept in it. Or start with
`ALBW_DATA_DIR=/any/folder`.

**Laptops with NVIDIA + Intel / AMD graphics:** the game picks the NVIDIA GPU by itself (it needs the
32-bit NVIDIA OpenGL library: Arch `lib32-nvidia-utils`, Ubuntu / Debian `libnvidia-gl-<version>:i386`).
`ALBW_GPU=integrated` keeps the built-in GPU.

## Texture packs

Replacement textures in the Citra / Azahar format work, for example
[Henriko Magnifico's 4K pack](https://www.henrikomagnifico.com/zelda-a-link-between-worlds-4k). Put the pack in a folder
named `texture-pack` next to the program (`lorule.exe` or `build/lorule`). On Windows a `texture-pack` folder next
to `Lorule Launcher.exe` works too: Prepare links it into the game folder. `~/.local/share/lorule/texture-pack/`
also works, or point `LORULE_TEXTURE_PACK=<folder>` at it. The folder is the one with the `tex1_..._mip0.png` files, or any folder above it
(the pack zip's `user/load/textures/00040000000EC300`). The pack must use the new hash (`"use_new_hash": true` in its
`pack.json`; the 4K pack does). `ALBW_TEXPACK_LOG=1` prints every lookup. A 4K pack needs a lot of video memory; the
1080p version is much lighter. `ALBW_TEXPACK_MAX=2048` (or 1024) shrinks the replacement textures to that size for
GPUs with little memory. Textures drawn by the game at run time are not replaced (as in Citra). Stereoscopic 3D
(issue 1) is not part of this.

## Save sets (speed runs)

Keep several sets of save files and switch between them in the game. Make a folder `save-sets` next
to the game's `save` folder (`~/.local/share/lorule/save-sets`) and put one folder per set in it
(for example `Hyrule`, `TurtleLCastle`), each holding `Save_0.bin` to `Save_2.bin` and
`SaveCommon.bin`. In the game press Esc > **File** > **Save set** to pick one, then **Load this save
set** (press it twice). The current save files are backed up to `save-backup/<time>/` (only when they
differ from the set), the set is copied in and the game restarts, so every attempt starts from the
same files.

## Debug tools

Esc > **Debug** has the port's own test tools (the retail game has no debug menu):

- **Warp**: pick an area and a room, then **Warp there**. Link appears at the room's first entry point.
- **Enemy**: pick one of the enemies the current room has the data for, then **Spawn it next to Link**.
- Logging, particles, fog, frame rate in the title bar and game speed.

Warping and spawning can leave the story in an odd state: make a save state (F6) first, and do not
save the game afterwards on a file you care about.

## Reporting a problem

Press Esc in the game, then **Help > Copy log to clipboard** and paste it (Ctrl+V) into a new
[issue](https://github.com/spacestate1/albw-native/issues/new). If the game stops with an error
before a window opens, the AppImage shows the end of the log in a dialog (and copies it where
`wl-copy` / `xclip` exist); on Windows the log is copied to the clipboard by itself. The log file:
`~/.local/state/lorule/last-run.log` (AppImage, when not started from a terminal) or
`config\state\lorule\` in the game folder (Windows). In Steam Game Mode, read the file from Desktop Mode. The log has no ROM data.

## Status

Working: boot, title, file select, saving and loading; the story's first areas, the overworld,
houses, items, enemies, combat; the Eastern Palace and its boss (Yuga, wall merging as a
painting); late-game saves load (Death Mountain, Lorule).

Known problems: the Fire / Tornado Rod effects were drawn wrongly or skipped until v0.2.14 (Fire Rod checked, Tornado Rod not yet); some effects and cutscenes
are still wrong; most dungeons after the Eastern Palace are untested. Current state:
[STATUS.md](STATUS.md). Please report what you find.

## How it works (short)

- `tools/recomp/` – the static recompiler: finds the functions in the ROM's ARM code and translates
  them to C at build time, on your PC (`discover.py`, `translate.py`, `thumb.py`, `build_game.py`).
- `native/` – written by hand: window, input, audio, the renderer and replacements for the 3DS system
  libraries the game calls.
- `tools/launcher.py` – the Windows launcher; `build.sh` – the Linux build.
- The game's code and data are read from your ROM at build time and never stored in the repository.

Notes: [STATUS.md](STATUS.md), [docs/BUILDING.md](docs/BUILDING.md),
[native/BOOT_LOG.md](native/BOOT_LOG.md) and [native/DIDNT_WORK.md](native/DIDNT_WORK.md) (history of
the earlier decomp-based port).

Rules: no emulation at run time (no CPU interpreter, no GPU or OS emulation: the game code is
recompiled ahead of time and 3DS library calls are replaced function by function), hand-written GLSL
shaders, no game data in the repository.

## Credits

Lorule is a fork of **[albw-native](https://github.com/spacestate1/albw-native)** by spacestate1, whose
native platform layer (renderer, SDK replacements, audio, input, menus) it keeps. That port was built
on **[albw-decomp-ai](https://github.com/7akeem0/albw-decomp-ai)** by **[7akeem0](https://github.com/7akeem0)**
and contributors, the matching decompilation of *A Link Between Worlds*, with automation tools, shared
headers and matches by **[matthis](https://github.com/mmaupas/albw-decomp-ai)** and
[Ghidra](https://github.com/NationalSecurityAgency/ghidra) output for the rest; its knowledge of the
game is in the native layer's function notes. Lorule no longer contains or compiles decompiled code.
Windowing, input and audio use [SDL3](https://www.libsdl.org/).

## License

The port's own code (`native/`, `tools/`, scripts) is MIT: see [LICENSE](LICENSE). It does not cover
the game or its data. `third_party/` keeps its own licences.

## Legal

A fan project for preservation and study, not affiliated with or endorsed by Nintendo. *The Legend
of Zelda* and *A Link Between Worlds* are trademarks of Nintendo. You must own the game and dump it
yourself; do not ask for ROMs or keys.
