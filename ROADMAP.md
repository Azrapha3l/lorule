# Lorule project goals

Updated 2026-11-30. The checkout is in `source/`; the user-provided decrypted USA ROM is in the sibling `../rom/` directory and must stay out of Git.

## Goal 1 — Build from the USA release

**Outcome:** The normal build accepts the user's USA dump, builds the game using the correct USA code and data, and can boot/play it. Keep upstream credit and avoid adding ROM data, keys, or generated game data to Git.

**What exists:** The checkout has EU/USA address mapping, and the working tree now accepts the supplied USA `.code` hash, selects region-specific code/symbols through the decomp/data/link steps, and sets USA system-region defaults. Those changes are not yet validated by a full USA compile or boot. `tools/gen_data.py` documents identical EU/USA data layouts, but rebasing EU Ghidra literal-pool labels onto USA code still needs careful verification.

**Done when:** A clean documented build recognizes the USA release, validates it explicitly, produces the build artifacts without ROM content entering Git, and boots from the USA ROM. Verify at least the title/menu and a new game; record any game-play blockers separately.

## Goal 2 — Support Windows natively and build on both host operating systems

**Outcome:** Developers can build from Windows or Linux. Windows must produce a real Windows PE game executable with the game code compiled into it; it must not package or run a Linux ELF guest through `windows/loader.c`. No WSL. Linux retains its native Linux ELF build. Windows must work with the user's USA ROM, keyboard/controller input, graphics/audio, settings, and saves.

**What exists:** the native PE build (the launcher recompiles the ROM's code into `lorule.exe`; STATUS.md). The earlier loader package (`windows/`, a Linux i386 ELF run by a Windows loader) was removed in 2026-12. The shared game pipeline is ELF-specific (`tools/link.sh`, `ld.lld -m elf_i386`, ELF relocations/rewrites, Linux APIs and SDL3). A PE build therefore needs a Windows-target path for 32-bit compile/link, runtime APIs, and fixed game addresses. The first native PE source slice now has Windows implementations for persistent-memory reservation/commit (`pmem.c`, `memory.c`), low-memory allocation and main-stack switching (`lowmem.c`, `ss_ctx.c`). The USA snapshot's 26,237 decompilation units compile to 32-bit Windows COFF with LLVM-MinGW 20261117 using `tools/build_decomp.py --arch windows`; two MinGW `__forceinline` collisions are rewritten narrowly. This is compile-only: the ELF symbol normalizer depends on COFF-unsupported `llvm-objcopy` operations (localize, weaken, add-symbol), and no PE linker/runtime integration or game launch exists. The loader can inform address reservation and platform behavior, but the shipped Windows game must be one PE executable (system DLLs are acceptable; no separate game ELF).

**Done when:** A clean Windows 10/11 checkout, using a documented Windows toolchain and no WSL, builds a standalone PE containing the game. Linux builds continue to produce the Linux ELF and may also cross-build the PE. Verify the PE has no bundled Linux ELF, then smoke-test it on real Windows hardware. Document toolchain/dependency versions, ROM selection, controls, saves, and known limits.

## Goal 3 — Make the game work as a single-screen game

**Outcome:** A player can play without needing to manage two visible 3DS screens, with clear access to the bottom-screen functions and a usable controller/touch workflow.

**What exists:** README documents an F9 single-screen mode, Tab to flip screens, Start/Select shortcuts, and bottom-screen controls. The goal is to establish that this works through a real play session and improve any gaps, not assume the feature is absent.

**Done when:** The user can complete a representative session using one display and their preferred input setup. Ask the user to test only when a build is ready and the result depends on their hardware or play preferences; give them short, concrete steps and capture findings here.

## Goal 4 — Integrate with RecompLauncher

**Outcome:** RecompLauncher can install/update a published build, request the user's own game dump as needed, expose useful settings, and launch Lorule directly.

**What exists:** No `recomplauncher.json` is present in this checkout. RecompLauncher documents a release-side `recomplauncher.json` for launch inputs, settings, optional preparation, and save paths. Recheck its current developer schema before authoring the manifest.

**Done when:** The manifest validates in RecompLauncher developer tools and a user can install, set up their own ROM, configure options, launch, and retain saves through the launcher. Keep releases free of ROM/game data.

## Work split

- **Codex:** repository/build investigation, implementation, documentation, local verification, release packaging, and concise user test instructions.
- **Claude:** bounded independent reviews when they reduce risk: inspect only named files, find omissions or challenge a proposed design, and return actionable findings with file references. Avoid asking Claude to re-summarize the repo or duplicate implementation work.
- **User:** supply hardware-dependent feedback when requested (especially real Windows behavior and single-screen playability). No additional emulator source or ROM is needed for the current investigation.

## Current sequence

1. Resolve the USA extraction/build path and confirm the supplied ROM is recognized.
2. Bring up the USA build, then port the game link/runtime path to a standalone Windows PE and verify it on real Windows hardware.
3. Have the user test single-screen playability on the available setup and fix reported friction.
4. Package a launcher-ready release and validate the RecompLauncher manifest.

Claude's current bounded prompt is in `CLAUDE_HANDOFF.md`.
