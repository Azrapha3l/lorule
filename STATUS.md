# Where the port stands

## Recent fixes (2026-12-06, native Windows PE + USA ROM)

1. **Wind Rod & Particle Visual Effects (`native/sdk/h3d.c`, `native/render/h3d.c`) — Verified in-game (vanilla & 4K texture pack)**
   - **Cause**: Two shared bugs in `nw::eft` translation/rendering (unrelated to 4K texture packs): (a) `h3d_translate_live()` emitted `RENDER_MARK` (`op 16 = ROP_TEV_CONST`, particle secondary color `Color1`) before flushing pending raw TEV stage registers, so the later `ROP_TEV_STAGES` at draw kick (`0x22F`) overwrote `tev2.konst` to `(0, 0, 0, 0)` black; (b) `H3D_DRAW` (`native/render/h3d.c:draw()`) bypassed `render_draw_indexed()`'s `R.vsb |= 32` (`prim`) bit and filled missing attributes (such as `v2` on 2-attribute primitive meshes) with `(0, 0, 0, 1)` black, flattening 3D cones/rings to `q.z = 0` and breaking UVs/colors.
   - **Fix**: Flush non-vertex PICA state (`dec_finish_state(d, 0)`) before taking `RENDER_MARK` in `h3d_translate_live()` while keeping `0x200..0x226` dirty bits intact; set `RPROG_EFT` bit `32` (`!(saved_vsb & 16) && (op->u.ext.b > 6 || v->nattr >= 2)`) around `render_draw_bind()`..`render_draw_done()` in `native/render/h3d.c` and default missing `v2` to white `(1, 1, 1, 1)` when `eft_prim` is active.
   - **Verification**: Tornado Rod (`fix_wind_pack` / `fix_wind_nopack`, `win_1875.png`) and Fire Rod (`verify_firerod2`, `win_1842.png` / `win_1850.png`) render full 3D glowing translucent effects with zero black stripes both with and without `D:\Games\LoRule\texture-pack`.

2. **Dungeon Midpoint Portal Rendering (`native/sdk/h3d.c`, `native/render/h3d.c`) — Verified in-game (vanilla & 4K texture pack)**
   - **Cause**: Shared root cause with #1 above — green midpoint warp portals inside dungeons use `nw::eft` primitive cones (`prog 5/0`, `bools 0x000a` instead of `0x002a`) and additive `tev2` `Color1` (`166, 202, 2, 163`), which collapsed into flat crossed white X lines (`changed 60-99` px) without `prim` bit `32` and with `k2` clobbered to black.
   - **Fix**: Resolved by the shared `nw::eft` fixes in #1.
   - **Verification**: Verified in Tower of Hera 1F (`fix_portal_pack` / `fix_portal_nopack`, `win_2130.png`) and `dump_portal_fix2_err.txt` (`R.frame 2130`: `bools 0x002a`, `tev2 k = 166 202 2 163`, pixel coverage `changed 428/437`). Note: viewed directly overhead from Tower of Hera's top-down camera (`fix_portal_*`), manual angled-camera playtesting is welcome.

3. **Pause Menu `B` Button Behavior (`native/platform/selector.c`, `native/platform/platform.c`) — Verified in-game**
   - **Fix**: Pressing `B` on root screens (`SEL_PAGE_MAP`, `SEL_PAGE_MAP_BELL`, `SEL_PAGE_DUNGEON`) outside pin-drag closes single-screen pause (`plat_single_screen_flip()`), clears `g_ss_close_t0`, and latches `g_ss_swallow_b = 1` until `raw_b` (sampled before `sel_input()`) is released so Link never swings his sword on exit. Submenu-to-root transitions (`Items`/`Gear`/`Other` -> map/dungeon) arm `g_sel_wait_release = 1` so a held `B` backs out one level cleanly without closing the pause screen; `B` continues to cancel Map Pin drag on world map.
   - **Verification**: Verified via `verify_b`, `verify_pin`, `verify_hera3`, and `verify_ice3`/`verify_ice4` (`Items`/`Gear` `B` back-out, Pin-Drag `B` cancel, root `B` close on World Map, Tower of Hera, and Ice Ruins with zero sword swing 6–18 frames post-close).

4. **Dynamic Dungeon Map Floor Navigation (`native/sdk/lyt.c`, `native/platform/selector.c`) — Verified in-game**
   - **Cause**: Static `SEL_DUNGEON` only exposed 3 fixed floor rects and no scroll arrows or Bell bar alignment, preventing controller navigation above/below the 3 visible floors.
   - **Fix**: Added live `nw::lyt` geometry & raw `TexMap` `city_hash64` inspection (`AlbwDungeonMapUi`) in `native/sdk/lyt.c` (matching `ArrowUpBtnOff`/`ArrowDownBtnOff` for active arrows, `ArrowUpBtnOn`/`ArrowDownBtnOn` for disabled/pressed states, and `FloorBtnCheckOff`/`FloorBtnNormalOn`/`FloorBtnNormalOff` for visible floors) stamped with `g_game_frames` so targets remain live while paused (`ss_pause_run`). `selector.c` builds `SEL_PAGE_DUNGEON` dynamically with pressed-arrow release debounce, cursor position anchoring, Bell-bar alignment, and floor scrolling (`A`/`Up` on Up arrow, `A` on Down arrow, plus `R`/`L` shortcuts).
   - **Verification**: Verified via `verify_hera3` (Tower of Hera 13F: scrolled up past `3F` to `5F` and back to `1F` with pure D-pad+`A`, arrows enable/disable dynamically) and `verify_ice2`/`verify_ice4` (Ice Ruins basement floors `1F`/`B1`/`B2`->`B4`, `up_on=0`, `down_on=1`). Multi-floor dungeons with >3 floors other than Tower of Hera & Ice Ruins rely on the same dynamic `Lyt_Dungeon` layout path and await full manual playthrough testing.

5. **Non-Selectable Right-Side HUD Icons on Main Screen (`native/platform/selector.c`) — Verified in-game**
   - **Fix**: Removed the right-side `Y` slot target (`{288, 135/138}`) from `SEL_MAP`, `SEL_MAP_BELL`, and `SEL_DUNGEON` while leaving `X`/`Y`/`B` HUD icons excluded from root traversal and keeping `SEL_ITEMS` (`{285, 135}`) intact for item assignment.
   - **Verification**: Verified via `verify_b`, `verify_hera`, and `verify_hera3` traces and screenshots; physical `X`/`Y`/`B` buttons verified in `fix_rods_pack` and `verify_firerod2`.

---

## Lorule fork: native Windows PE + USA ROM (2026-11-30, uncommitted)

**Launcher done (2026-12-01):** `ALBW Launcher.cmd` / `python tools/launcher.py` (window: pick the
.3ds + game folder, Prepare, Play; `--cli ROM --out DIR` headless; `tools/prepare_game.py` = --cli).
Prepare: toolchain + SDL3/zlib (win_deps) -> verify + extract to <folder>/game -> build the game code
(build_decomp; the recompiler will replace this step) -> link <folder>/albw.exe (intermediates in
build/launcher-work) -> saves/, config/. Verified: fresh build/ALBW prepared in ~90 s (cached objects),
the exe boots from it with no ROM path, writes settings to config/albw-port and saves to saves/.
albw.exe uses this layout whenever game/romfs.bin is next to it (entry.c albw_prepared_dirs).
Open: program cache reported "file not writable" on the first run; launcher needs Python on the PC
(packaging into a standalone exe later); the launcher window itself was only smoke-tested.

**Animation freeze: localized further + recompiler phase 2 in use (2026-12-01).** tools/recomp/swap.py
swaps recompiled functions (whole call trees, bridges to native C by prototype, pool pointers
remapped to the 0x30000000 data copy) into the current build: `python tools/recomp/swap.py ADDR..`
then `link_pe.py --extra build/recomp/swap/swap.o` (ALBW_DROP_NATIVE=<file.c> drops a native
replacement). Works: the game boots and runs with swapped code. Findings on the Triforce
(ALBW_SKEL_HASH / ALBW_SKEL_WATCH(_WORLD/_POSE) in native/robust/func_00168E9C.c, PE only): the
layer frame DOES advance (rate 1 from ~frame 430); the per-frame model calc func_004CEAF0 (native)
runs every frame (ALBW_MODEL_CALC_TRACE) and reaches the world pass 00676BF4 -> 006772EC, which
only recomputes dirty bones; skeleton S = model+0x24: S+0x0C (local transforms, 8 x 0x40) and S+0x14
(world matrices) NEVER change after setup (S+0x28 is a pointer back into the model, not a pose).
Recompiled (exact ARM) 00168E9C apply + 006905DC/0069077C evaluators + 006772EC + 00676BF4 +
002CD4E0 change nothing: the evaluator does not update the local transforms even as exact ARM, so
its inputs (bind entry from BIND(self, idx), animation resource) or their setup are the suspects.
Next step chosen: continue the recompiler towards a full recompiled boot (only the SDK layer native),
which removes the mixed native / Ghidra / decomp boundary where this bug lives.

**Phase 3, full recompiled boot (2026-11-30, in progress).** Build loop:
`python tools/recomp/build_game.py` then `python tools/link_pe.py --jobs 24 --recomp build/recomp/game
--out build/rc/albw.exe --work build/rc-work` (LLVM-MinGW bin on PATH), run from `build/rc` (has `game/`).
25832 functions translated, 65 failed, 467 native kept (SDK/audio/render/platform/runtime). Boot now passes
the 1230 static constructors, enters game main and `nngxInitialize`.
- The .code image (0x00100000..0x007B0000) cannot be at its 3DS address on 32-bit Windows: system files are
  mapped there at process creation (even a suspended child: VirtualAllocEx error 487). So
  `native/runtime/pe_gamedata.c` copies it to a VirtualAlloc'd block (`rt_low_base`); recompiled loads and
  stores go through `RT_PTR` in `tools/recomp/recomp_rt.h`, and bridges into native code turn pointer
  arguments into host addresses (`RT_HOST`, pointer params from the native C prototype, `ptr_params` in
  build_game.py). Natives that receive image pointers inside structs are not handled yet.
- Exe is rebased to 0x10000000 in recomp mode; the image is embedded via `codeimage.s` (`.incbin`).
- Fixed since (2026-11-30, session 2), each a boot blocker:
  - rt_jump accepts host function pointers (falls back to rt_call_indirect).
  - Jump-table bound search: up to 16 instructions back, skipping ldm/stm/flag-free code that leaves rM alone.
  - A guessed start inside a function no longer cuts it short (`translate_ext` extends past jump-table targets).
  - Thumb evidence (blx targets) overrides a failed ARM attempt at a guessed start (memcmp 00100858).
  - Every `&func_X` the translator emits (pool words, adr) is a translation seed (empty Thumb ctors).
  - VFP extension ops (vcmp etc.): bit 7 is an opcode bit, not a register bit (was "d16-d31").
  - svc 0x28 GetSystemTick in rt_svc (albw_os_system_tick).
  - native/wraps.txt bodies translated as `func_X__decomp` entries (sdk/eft.c wrappers).
  - Misplaced decomp starts (usa_start_fixes) get `func_<guess>` aliases to the real entry.
  - Bridges: natives that split a 64-bit argument into `x_lo, x_hi` get AAPCS 8-byte alignment
    (`pair_slots`; fs:USER OpenFile/OpenArchive/Read/Write had every argument shifted).
  - `albw_host_ptr()` (albw_pe_compat.h) for image pointers native code reads from memory (vsnprintf %s).
  - Kernel config page 0x1FF80000 / shared page 0x1FF81000 mapped and filled in recomp builds (pe_gamedata.c).
- **2026-11-30: the recompiled game reaches the title with the Triforce intro animating and characters
  moving: the animation freeze is gone (it was in the native/Ghidra boundary, not the renderer).**
  **The launcher now builds the recompiled exe** (tools/launcher.py steps: win_deps -> extract ->
  `build_decomp.py --sources-only` (converted decomp C for entry prototypes only, ~15 s, nothing compiled)
  -> `tools/recomp/build_game.py` -> `link_pe.py --recomp` -> folders). build_game no longer needs
  build/nobj-pe-usa (alias declarations are found in the native sources).
  Later fix: game-computed addresses in .rodata/.data/.bss (0x00693000..0x007AF434) went to the stale
  copy inside the moved code image instead of the real 0x30xxxxxx copies (`rt_low_host` in recomp_rt.h,
  `albw_host_ptr`); that stale copy sat at 0x18F71280, which game GPU code "converted" to 0x24F71280
  (renderer crash on starting a new game). The recomp exe is now based at 0x60000000 so it never
  overlaps the reserved 3DS FCRAM range.
  Starting a new game now works (user-tested 2026-11-30). It crashed before two fixes: native/core/crt_thumb.c is kept
  native (tolower read the ctype table the C-library start-up sets; that start-up is not run), and
  pe_gamedata.c reserves 0x14000000..0x1C000000 so host pointers never fall in the 3DS FCRAM range that
  game code converts inline to GPU physical addresses (003DF50C / 003DFAC8; renderer read 0x24F71280).
  An unattended 100 s title/attract run no longer crashes.
  2026-12-01: walking works in all directions (user-tested). The circle pad clamp 003D4C40 takes 5
  arguments; without a decomp prototype its entry was generic (r0-r3) and lost the 5th (stick Y).
  Entries without a decomp prototype now take the native code's declaration (21 entries).
  Renamed what users see to Lorule: `lorule.exe`, `Lorule Launcher.exe` / `.cmd`, settings / saves /
  logs in `lorule` folders (earlier `albw-port` folders are moved on first start; portable folder
  `lorule-data`, `albw-data` still found), `LORULE_*` environment variables as aliases of `ALBW_*`,
  window title "Lorule - A Link Between Worlds". Internal names and the Linux ELF path `build/albw` stay.
  `tools/build_launcher.ps1` builds the frozen launcher and `dist/Lorule/` (exe + tools, native, decomp,
  third_party: Git-tracked files only). A Prepare from that folder alone (toolchain linked in) built a
  working lorule.exe; its link has 15 decomp pool names instead of 63909 (those were leftovers of the
  decomp build in the checkout). The frozen exe starts every tool process without a console window.
  2026-12-01, full recompilation (no decomp input; built and reached the title with decomp/ and
  build/decomp-windows absent; gameplay not yet user-tested):
  - tools/recomp/discover.py finds function starts in the ROM's .code: entry, bl/blx targets, the
    start-up constructor/initialiser tables, and words that point at a function start (literal-pool
    words code loads, prologue targets, runs of code pointers incl. {fn,0} member-pointer pairs, lone
    .rodata/.data words in a struct context); switch tables (`ldr pc,[pc,rM,lsl#2]`) are skipped.
    92.5% of the decomp's list, 21 starts it did not have. build_game.py adds every func_<ADDR> the kept
    native sources name, native addresses as boundaries, and translates loose pointer targets too.
  - gen_data.py --starts decides per word (discover.Scan.pointer_word) which data words are function
    pointers: vs the decomp build, 4 better (3 former albw_missing_fn slots, 1 vtable slot), 17 real
    pointers left raw (they still dispatch through the guest table), no constants converted.
  - A missing next start let a function run into data: build_game ends it after its last return/branch
    before the failing word. gen_data's COFF output dropped symbol definitions after .bss (pre-existing).
  - The start-up 00100F68 is recompiled (native/game/func_00100F68.c, Ghidra C, no longer used): the
    heap is at its 3DS address 0x08000000 (pmem.c, recomp only) and VRAM 0x1F000000 is reserved at
    process start (pe_gamedata.c) and committed by gfx.c. eft.c names two pool words by USA address
    (pool_<ADDR>). Prototypes come only from native declarations; the launcher's "Function signatures"
    step is gone (Prepare: 4 steps).
  - Open: Linux recompiled build; deleting decomp/ and the decomp-era native code; 26 functions fail
    to translate (20 before), 25 callees without a body.
  2026-12-01, decomp removed: decomp/ (the albw-decomp-ai snapshot + Ghidra output), the decomp-era
  native code (native/robust, compilefix, game, gameplay, framework, route, hot, core, refs) and its
  data files, the decomp build tools (build_decomp.py, link.sh, link64.sh, boolret, x87check, ghidra/,
  systemic_*, ...), Android packaging and the 64-bit / ARM variants. link_pe.py is recomp-only;
  build.sh, run.sh, CMake and the launcher build only the recompiled game (USA release only).
  native/runtime/crt_thumb.c (moved from native/core) is self-contained. Checked: a launcher Prepare
  builds and runs lorule.exe; the Linux build cross-links.
  2026-12-01, Linux recompiled build (cross-built and linked from Windows against a Debian 13 i386
  sysroot; NOT yet run on Linux): build_game.py --target linux (build/recomp/game-linux, targets.py),
  tools/link_recomp_elf.py -> build/lorule (68 MB ELF; game data at 0x30000000.., program after it from
  image base 0x2FFF0000, so the heap 0x08000000, FCRAM 0x14000000 and VRAM 0x1F000000 stay free).
  native/runtime/recomp_image.c = pe_gamedata.c's recomp part for Linux (code image copy, FCRAM/VRAM
  reservations, kernel pages); albw_host_ptr moved to native/include/recomp_host.h (both platforms).
  build.sh uses it for USA ROMs (EU or LORULE_DECOMP=1: the decomp build); run.sh prefers build/lorule.
  2026-12-01, sharper textures (Esc > Video > Textures, layout.cfg tex_upscale 0 / 2 / 4, default 2):
  native/render/texscale.c enlarges each texture's level 0 at upload (clamped, sharpened Catmull-Rom on
  straight alpha; wrap-aware so tiling textures stay seamless; mips generated), unless a texture pack
  replaces it. Skipped: cube maps, nearest-magnified textures (lookup tables), sides under 16 texels,
  textures re-uploaded more than 4 times. Cost at load: ~7 ms (2x) / ~25 ms (4x) per 256x256 texture.
  Premultiplied resampling was tried first and turned colour under alpha 0 black (masks): dropped.
  More fixes that got it there:
  - Pool words / adr naming: recompiled entries are named `func_<USA addr>`; 4 relocated decomp starts
    (gamecode.usa_start_fixes) had decomp names pointing at the wrong function (an empty ctor instead of
    00300BE4), and link_pe renames them in gamedata.s (manifest `renames`).
  - Tail branches set `ctx->tail`; a tail-entered function's `pop {pc}` is its return (its lr is stale),
    while `bx rX` (ret_indirect) still jumps.
- Earlier stop (fixed): renderer ready, first frame presented, texture pack loaded, ~183 frames.
- **Current stop:** null read in f_00271968 (guest 00271A58: `ldr r0, [r4]` with r4 = 0). At 00271A30
  `ldrd r0, r1, [r7]` (r7 = object + 0x3D74) then `cmp r0, r1; movge r4, #0; bge 00271A58`: the ge path
  dereferences 0, so on hardware r0 < r1 always there. The object at r4+0x3D74 is in a different state
  than on hardware: an earlier divergence (a native's result, or a translation bug). The member-pointer
  table at 0074F78C (0x30227D9C) is fine. lldb works for this: `lldb -b -o run -k "memory read ..." albw.exe`
  (build/toolchains/.../bin/lldb.exe). 23 functions still fail translation, 14 callees have no body.
  Next: find who fills object+0x3D74, then keep going to the title and check the Triforce intro.

**Animation freeze: narrowed (2026-12-01).** Every frozen animation has playback rate 0 on its
layer (ALBW_SKEL_TRACE=<model>, native/robust/func_00168E9C.c): Triforce intro (TriForceOmoteUra:
end 480, enabled, rate 0, frame stays 0), Link (rate 0, disabled). The animation player
(func_00169A80 advance, func_00168E9C apply, func_0016A02C...) is **Ghidra-derived**
(decomp/src/ghidra_fallback/...), with mangled float/FPSCR logic. Ruled out: tick rate (os.c
268111856 = Azahar), struct-return ABI (all units now build with -fpcc-struct-return, Linux i386
behaviour; no change). Plan: phase 2 starts by swapping the recompiled f_00169A80 tree into the
current build (needs pool-pointer remap to the 0x30000000 data copy + bridges for the few callees).
Thumb + v6 extras done: coverage **26166 / 26232 (99.7%)**, 21 Thumb functions; full output compiles
(13-18 s). Codex audit vs Azahar's dyncom: one fix applied (Rn = pc with register shift reads pc+8);
not modelled: sticky Q flag, per-op FPSCR modes / exception flags (FTZ set globally). Azahar is
GPLv3 (this project MIT): behaviour reference only, no code copied.

**Recompiler phase 1 (2026-12-01): VFP, calls, whole-.code coverage.** translate.py now also
handles VFPv2 (vldr/vstr/vldm/vstm/vpush/vpop, vmov forms, vmrs/vmsr, arithmetic incl. the
unfused multiply-accumulate family, vcmp(e), conversions with ARM saturation), BL / BLX-to-Thumb /
tail calls / fall-through into the next function, svc (rt_svc hook), TLS reads (rt_tls), wider
jump-table bounds. difftest.py tests float/double signatures (AAPCS-VFP) and whole call trees:
**1213 / 1237 identical** (160 non-leaf, 61 float); traced mismatches are the decomp diverging
from the ARM code (x86 float->int 0x80000000 vs ARM saturation, a /60 the ARM does as *1/60,
bool/u8 return garbage the x86 build needs boolret adapters for, reordered faulting loads, link
aliases). coverage.py: **26051 / 26232 functions translate (99.3%) in ~5 s**; the whole output
(123 MB C, 261 files) **compiles in 18 s wall at -O1 on 28 threads into 27 MB of objects**
(build/recomp/compile_all.py). Not yet: Thumb functions (called via blx; part of the 207
untranslated callees), ~180 low-level functions (status registers, cp15, a few media / jump-table
forms). Next: Thumb, then phase 2 (identity memory map + runtime inside the real build).

**Recompiler phase 0 done (2026-12-01):** tools/recomp/translate.py (ARM integer translator: data
processing with every shifter form and flag, multiplies, all load/store forms, LDM/STM, branches,
returns, media extends/rev, CLZ, conditional execution, armcc switch tables) + recomp_rt.h +
phase0.py (differential test: each translated f_<ADDR> vs the compiled decomp func_<ADDR>, same
random args / memory, crashes caught, hangs isolated). Result on every eligible hand-matched leaf
function (integer, <=4 args, no calls): **1341 / 1355 identical over 128 trials**, 12 mismatches,
2 hangs. Every mismatch traced is the decomp diverging from the ARM code, not the translator:
C undefined behaviour optimised differently (null result dereferenced in 0056AAD4/AC94/AE68/AEA0,
shift counts >= 32 in 00523774, a load clang dropped in 00513744), or the harness lacking the code
image (adr of a code address, 0057E1C0). Hangs: the decomp side looped first on random input
(inconclusive). Run: `python tools/recomp/phase0.py --max 5000 --trials 128` (~1 min).
Next (phase 1): VFP, Thumb, calls between translated functions, whole-.code coverage + compile
time on all 26k functions.

**Recompiler design written (2026-12-01):** docs/RECOMPILER_DESIGN.md (measured .code census,
identity guest-memory mapping, Ctx calling convention, discovery, which native code stays (SDK /
audio / runtime / render / platform) and which is dropped (the ~6000 Ghidra-fix overrides, except
behaviour hooks), bridges, phases 0-5). Next: phase 0 spike, after the user's review of the doc.

**Direction (user, 2026-11-30, latest):** 1) first task: the launcher does all the prep work
(pick .3ds -> verify -> extract to game/ -> build albw.exe on the player's PC -> saves/ + config/);
the exe is built by the launcher, not by the developer's CMake/make. 2) The user distrusts the
Ghidra-derived C (~15k of 26,237 units) and wants the exe compiled from the actual ExeFS .code:
that is static recompilation (ARM -> C at prepare time, like N64Recomp / the user's EoW recomp),
a new subsystem (ARMv6K+VFP+Thumb translator, CPU state, indirect calls / jump tables, native
overrides by address). Not started. **Decided: full recompiler** (translate all of the player's
.code at prepare time; the decomp C is no longer the game code, the native layer stays as overrides). The launcher's build step is designed so it can
switch from "compile the decomp C" to "translate .code, then compile".
Then the title-intro animation task below.

**START HERE next session (user, 2026-11-30):** the title intro does not animate: the Triforce
should come together near the start, but the title shows its end graphic at once. Same symptom as
the frozen skeletons (animation not advancing), and the cheapest repro: no save/input needed, it is
on screen right after boot (capture with ALBW_SHOT=120,300,600,900 and compare frames). Codex job
fb5261a1 was investigating the frozen animation: check its result/notes below first.

Goal 2 of ROADMAP.md (standalone Windows PE, no WSL / ELF guest) on the USA release. Build:
`cmake --preset windows-i686 -DALBW_ROM=<USA .3ds>` then `cmake --build --preset windows-i686`
-> `build/win/albw.exe` + `SDL3.dll` (docs/BUILDING.md). Toolchain: LLVM-MinGW 20261117
(i686, UCRT), SDL3 3.4.20, zlib 1.3.1, CMake 3.25+, Ninja, Python 3.8+.

**Works (verified on this Windows 11 PC, RTX 5060):** the PE (no embedded ELF) boots with the
USA ROM through runtime init, all 1230 static constructors, game main, GPU init, OpenGL 3.3
renderer, WASAPI audio and language selection, and reaches the **title screen** (3D Hyrule
backdrop, logo, "Press A" on the bottom screen; checked with `ALBW_SHOT` captures at frames
600-2400), running for 75 s without a crash. Settings files are written (rename-over fixed).
**Audio works** (title music, checked with `ALBW_AUDIO_WAV`: real-time, non-silent from ~5 s):
winpthreads ignores `pthread_condattr_setclock(CLOCK_MONOTONIC)`, so every monotonic timed wait
(audio output, sdk/os.c parking / object waits) returned at once; `albw_pe_cond_timedwait`
converts the deadline. Vulkan: not planned (the OpenGL 3.3 renderer works; a port is many sessions).

**Done in this round:**
- COFF symbol normalization (`tools/coff_sym.py`, `build_decomp.py --arch windows`): weak externals
  for every export, private names for the rest; C++ decomp units built as `i686-pc-windows-itanium`
  (MinGW i386 passes `this` in ecx); SSE float model as on Linux.
- PE link (`tools/link_pe.py`): game data at its fixed addresses via a start-up copy
  (`gen_data.py --coff`, `native/runtime/pe_gamedata.c`), boolret / returns-this / x87 adapters,
  -alternatename aliases, tripwire stubs from the linker's undefined list.
- Native layer on Windows: `native/include/albw_pe_compat.h`, `native/include/pe/`,
  `native/runtime/win_posix.c` (pread, fmemopen, mmap, backtrace, rename over existing files,
  cdecl->stdcall GL thunks), Windows crash handler; profiler and save-state conversion off.
- USA fixes (also apply to a Linux USA build): ROM region check follows the build region
  (`fs.c`); literal pools of edited functions; 42 Ghidra-derived functions whose USA address was
  guessed wrongly are found in the USA code and relocated (`gamecode.usa_start_fixes`), including
  the 00300BE4 constructor that crashed the boot; vtable slots of the 3 USA functions with no
  decompiled source (001B369C, 00220F20, 00221378) call `albw_missing_fn` (a named fatal error)
  instead of a raw 3DS address. Linux ELF path: `build_decomp.py` `object_symbol` NameError fixed.

**Runs from extracted data (2026-11-30).** `tools/extract_code.py --game-dir DIR` writes
`romfs.bin` (RomFS level 3, ~699 MB) + `exefs.bin`; `native/sdk/fs.c` reads `ALBW_GAME_DIR` or
`game/` next to the exe instead of the .3ds (ExeFS offsets via EXEFS_VIRT, save-state handle table
unchanged). Verified: with no ROM path set, build/win/albw.exe boots from build/win/game into the
opening scene. `tools/prepare_game.py <rom.3ds>` (extract -> link -> saves/, config/) is written
(by Codex) but not run yet; saves/config still default to ~/.local/share and ~/.config. Launcher
GUI and the engine package (docs/LAUNCHER_PLAN.md) not started.

**Open bugs / requests (2026-11-30):**
- **Characters stand in their rest pose in-game** (user report; confirmed): skeletal animation never
  advances. Measured headless (`ALBW_PRESS=1500:A,2100:A,2600:A,3100:A,3600:A` reaches Link's
  house; `ALBW_SKEL_DUMP=Link_model ALBW_SKEL_ALL=1`): all 31 bone world matrices of Link_model are
  bit-identical from frame 4500 to 6240 (30 s of the opening scene), and the model fields
  +0x134/+0x138/+0x154/+0x158 stay 0.5/0.5/1/1. `ALBW_SKEL_DUMP=?` lists drawn model names
  (Link_model, BlacksmithBoy = Gulley, ...). Trace work (2026-11-30): `00169A80` is the per-frame
  skeletal-player calc and `00168E9C` applies its layers to the model; both are linked native
  functions (not tripwire stubs). The apply path reaches linked `006905DC` / `0069077C` animation
  evaluators. Added PE-only `ALBW_SKEL_TRACE=Link_model` instrumentation in
  `native/robust/func_00168E9C.c` to report the selected model's layer frame/rate. The Windows build
  succeeds, but this runner exits after input initialization before drawing any frame, so the trace
  and post-change skeleton dump could not be collected here. The remaining evidence needed is whether
  `00169A80` runs for Link with a nonzero layer rate, then whether `006905DC` / `0069077C` updates the
  model's pose; those Ghidra evaluators and a Windows-specific call/float ABI issue remain candidates.
- **Vulkan renderer as an option** (user wants it): a second renderer next to OpenGL 3.3
  (native/render). Large: plan it as its own goal after the launcher.

**Not done / not verified:**
- Gameplay past the title not checked (needs input: file select, in-game). Next: play test,
  then port whichever of 001B369C / 00220F20 / 00221378 is reached (build/data/missing_functions.txt).
- Save states on Windows (no .ssmap from the PE map yet), descriptive symbol names, profiler.
- The Linux build was not re-run (no Linux host here); `tools/link.sh` itself is unchanged.
- Console subsystem (a console window opens with the log); no packaging / RecompLauncher yet.

**Planned layout (user's direction, like their EoW recomp "trirod"):** a launcher that only
prepares: pick the .3ds -> verify the release -> **extract the game data from it into `game/`**
-> build `albw.exe` from that extracted data. The exe then runs from the extracted files in
`game/` (code.bin-derived game data linked in, romfs/exefs read from the folder); it never opens
the .3ds itself. (Today the exe still reads the .3ds through ALBW_ROM: this is the next change.)
Folder: `ALBW Launcher.exe`, `albw.exe` + `SDL3.dll`, `game/` (extracted code.bin, romfs/exefs the
exe reads instead of the .3ds), `saves/` (in-game saves, save states), `config/` (settings).
**Decided:** the launcher links on the player's PC (ships a clang/lld subset + prebuilt engine
objects; game data is generated and linked locally). Spec: docs/LAUNCHER_PLAN.md. Not started.

---

Last updated 2026-11-26 (release **v0.2.19**). Details of every fix:
[native/BOOT_LOG.md](native/BOOT_LOG.md).

## Releases

| Version | Date | Downloads | Notes |
|---|---|---|---|
| [v0.2.19](https://github.com/spacestate1/albw-native/releases/tag/v0.2.19) | 2026-11-26 | Linux AppImage, Windows zip (experimental) | **First Linux AppImage since v0.2.10.** **Single-screen mode:** the item selector takes each page's size as soon as the page appears; the Items page is recognised whatever it holds; the cursor stays on the bell button (BOOT_LOG 191) |
| [v0.2.18](https://github.com/spacestate1/albw-native/releases/tag/v0.2.18) | 2026-11-26 | Windows zip (experimental) | **Zoom out** the top screen, 100% to 200% (Esc > Video, PageDown / PageUp, Ctrl + wheel). **Windows: the occasional crash at start-up is fixed** (also in earlier versions; verified in the VM). Crashes fixed: a boss room (camera calls) and a heart pickup; two memory errors; float / integer mix-ups in the converted code; a save folder that cannot be used is reported (BOOT_LOG 182-190). Link's walking code and the projection matrix rewritten with named fields. Save states from earlier versions may not load |
| [v0.2.17](https://github.com/spacestate1/albw-native/releases/tag/v0.2.17) | 2026-11-26 | Windows zip (experimental) | **Windows: a save state loads after restarting the game** (it crashed); portable mode no longer fails with "cannot create the save directory" when started from a prompt at a drive root (both issue 6, verified in the VM). **Enemy and physics fixes**: lost vector and number returns (knockback, damage, velocities, four animation curves; Link could be left at an invalid position). Crashes and a black screen found by testing every room and enemy and by random play (BOOT_LOG 172-179). Esc > Debug: warp to a room, spawn an enemy. AYN Thor bottom panel (pull request #18, Linux ARM) |
| [v0.2.16](https://github.com/spacestate1/albw-native/releases/tag/v0.2.16) | 2026-11-25 | Windows zip (experimental) | **Windows: file reads from several game threads no longer mix up data** (verified in the VM; likely the start-up crash in issue 13). Crashes fixed: hookshot switch in the Swamp Palace, particle-effect sorting, a Swamp Palace enemy, painting strip in a from-scratch build; dropped sound names; pushable objects' height test. A wrong or cut-off ROM is reported and no longer remembered (issue 11). Faster graphics (pull request #17), 32-bit ARM source build (pull request #16, first part), matrix fixes (#15) |
| [v0.2.15](https://github.com/spacestate1/albw-native/releases/tag/v0.2.15) | 2026-11-25 | Windows zip (experimental) | **Fixes the Windows freeze after the file select** (issues 7, 10, 12, 13): the loader ignored thread-end destructors, so a finished game thread kept the scheduler's core for ever (verified in the VM with a self-test); the watchdog now lists who holds the core. Swamp Palace fog from room entry; 13 more literal-pool write crashes removed; **game language** (Esc > File > Language, layout.cfg, follows the computer's language; issue 14). See ISSUES_TRIAGE.md |
| [v0.2.14](https://github.com/spacestate1/albw-native/releases/tag/v0.2.14) | 2026-11-24 | Windows zip (experimental) | Fire / Tornado Rod cones and rings are drawn (they were skipped or came out as huge shards); no more green HUD / pause screen in the Swamp Palace (fog was applied to the layout panes); a crash (write to a read-only table in `func_0046019C`) is fixed. Not fixed: the Swamp Palace fog only appears after the first sword swing |
| [v0.2.13](https://github.com/spacestate1/albw-native/releases/tag/v0.2.13) | 2026-11-24 | Windows zip (experimental) | **Texture packs** (Citra / Azahar format, issues 1 and 4): the pack is found by the game's own texture hash; `ALBW.exe` finds the `texture-pack` folder next to it. Windows: `ALBW.exe` waits for the game it starts and passes its exit code on. Esc > File > Save set lists the sets on Windows. Single-screen mode: "Press A or Enter to start" on the title (the prompt is on the hidden bottom screen), and the file list shows once it is up |
| [v0.2.11](https://github.com/spacestate1/albw-native/releases/tag/v0.2.11) | 2026-11-23 | Windows zip (experimental) | **Windows: the freeze after `audio: SDL3 'wasapi'` (issue 7) found and fixed in a Windows 10 VM.** The game unlocked a C++ static-init lock from a thread that did not hold it; on real Windows that corrupts the loader's SRW lock and every thread waits for ever (Wine tolerates it). Mutexes / condition variables rewritten; boot watchdog in `albw.log`; log next to `ALBW.exe`; a `.3ds` in `roms\` is found by itself. No Linux change (use the v0.2.10 AppImage). Not yet confirmed on a real GPU |
| [v0.2.10](https://github.com/spacestate1/albw-native/releases/tag/v0.2.10) | 2026-11-22 | Linux AppImage, Windows zip (experimental) | **Steam Deck Game Mode now starts (issue 8, reported fixed).** The SDL3 inside the AppImage had been built without its X11 backend (the release container lacked the 32-bit X11 `-dev` packages), so it said `SDL_Init: x11 not available` everywhere except pure Wayland; `tools/make_release_appimage.sh` now installs them and fails if SDL has no X11. Windows zip unchanged |
| [v0.2.9](https://github.com/spacestate1/albw-native/releases/tag/v0.2.9) | 2026-11-22 | Linux AppImage, Windows zip (experimental) | **Windows: v0.2.7 / v0.2.8 did not start** ("needs 5 functions this loader does not provide", issue 10): the loader now provides `setenv putenv freopen setvbuf strncat`; the memory-clash error names the blocker; portable mode keeps saves in `albw-data` too |
| [v0.2.8](https://github.com/spacestate1/albw-native/releases/tag/v0.2.8) | 2026-11-22 | Linux AppImage, Windows zip (experimental) | Esc > File > Save set: switch between folders of save files (speed runs), with a backup |
| [v0.2.7](https://github.com/spacestate1/albw-native/releases/tag/v0.2.7) | 2026-11-22 | Linux AppImage, Windows zip (experimental) | Esc menu: Help (copy log, open log folder, report a problem), About (version, build time), Debug > Logging; version in the AppImage file name (issue 9); error dialogs copy the log |
| [v0.2.6](https://github.com/spacestate1/albw-native/releases/tag/v0.2.6) | 2026-11-21 | Linux AppImage, Windows zip (experimental) | Steam Deck Game Mode launch fixes (issue 8, untested on a Deck); Windows: error and log boxes, software-renderer warning, `--software-gl` / `--console`, retry on memory clash (issue 7, untested on real Windows); NVIDIA hybrid GPU; portable mode |
| [v0.2.5](https://github.com/spacestate1/albw-native/releases/tag/v0.2.5) | 2026-11-21 | Linux AppImage, Windows zip (experimental) | merged Link no longer stuck at corner edges; crash past corners fixed |
| [v0.2.4](https://github.com/spacestate1/albw-native/releases/tag/v0.2.4) | 2026-11-21 | Linux AppImage, Windows zip (experimental) | merged camera at corners, corner wall search, float-bit tests (10 functions) |
| [v0.2.3](https://github.com/spacestate1/albw-native/releases/tag/v0.2.3) | 2026-11-21 | Linux AppImage, Windows zip (experimental) | merged-wall camera and crash at wall ends, dungeon map cursor, effect sort, stub review |
| [v0.2.2](https://github.com/spacestate1/albw-native/releases/tag/v0.2.2) | 2026-11-20 | Linux AppImage, Windows zip (experimental) | bell warp crash, bell selectable in single-screen mode, x87 stack guard |
| [v0.2.1](https://github.com/spacestate1/albw-native/releases/tag/v0.2.1) | 2026-11-20 | Linux AppImage, Windows zip (experimental) | Windows build added; same Linux game as v0.2.0 |
| [v0.2.0](https://github.com/spacestate1/albw-native/releases/tag/v0.2.0) | 2026-11-20 | Linux AppImage | Eastern Palace boss, wall merging, square glows fixed |
| [v0.1.0](https://github.com/spacestate1/albw-native/releases/tag/v0.1.0) | 2026-11-19 | – | first tagged build |

Needs the decrypted European ROM:
`0487 - Legend of Zelda, The - A Link Between Worlds (Europe) (En,Fr,De,Es,It) Decrypted.3ds`
(748,580,864 bytes, SHA-1 `4d2da91fa0edef9eef07e471527461396cc3faf2`). USA / Japan: not supported
(the code is tied to EU addresses; supporting USA would take weeks: a data-address map, the
differing functions and every address in `native/`).

## What works

- Boot, title, file select, in-game saving and loading; save states (F6 / F7) that survive updates.
- The early story, the overworld, houses, items, enemies, combat, game over.
- **Eastern Palace and its boss (Yuga)**: he flies into the walls, travels along them as a
  painting when Link moves around, comes out, raises the frames and barrier, summons soldiers.
- **Wall merging** (Link): the 2D painting is drawn, walks left and right, wraps corners, stops at
  wall ends, steps out with A. How it works: [native/PAINTING.md](native/PAINTING.md).
- Pits: enemies knocked into them fall and die.
- Particle glows are soft again (they were solid squares in states from older builds).
- Single-screen mode (F9): the file select shows the save list; long cutscenes no longer flip to
  the map; Tab / right-stick click flips screens; D-pad + A on the bottom screen.
- Late-game saves load (Death Mountain, Lorule).
- Language: `ALBW_LANGUAGE=1..5` (1 English, 2 French, 3 German, 4 Italian, 5 Spanish; default 1).

## Recent work (2026-11-19 / 20)

| Entry | What |
|---|---|
| 160am | Ubuntu first-frame crash; warp-hole crash (ARM member-function pointers) |
| 160an | Armos stuck mid-fall (a "grounded" test returned its argument) |
| 160ao / 160at | single-screen: save list at the file select; no map flips in cutscenes |
| 160ap / 160aq | save states keep loading after a relink |
| 160ar / 160as | Yuga's fight starts (wall path, walker reads, wall slice, double sqrt cast) |
| 160av | model bounding spheres stored as values (radius 1.3 became 1) |
| 160aw | wall painting drawn: segment-length test, strip reset flag, runtime GPU command blocks, multi-buffer vertex layouts, painting draw item (matrix as uniform op, texture bound after load), left / right direction |
| 160ax | square particle lights: stale effect texture blocks in old states repaired on load |
| 160ay | painting visibility test got its draw-layer argument (stayed hidden in some sessions) |
| 160az | Windows build (below) |
| 160ba | single-screen: the bell (map page) is selectable; x87 stack guard no longer misses a full stack (NaN floats after a leak) |
| 160bb | crash after a bell warp (bone name "Head" passed as an address); same bug fixed for "Melt" |

## Windows build (experimental)

> Historical: this legacy loader package (`windows/`) was removed on 2026-12-01; the native PE build
> (Lorule Launcher, top of this file) replaces it.

`windows/build_windows.sh` (run on Linux) → `build/ALBW-windows.zip`. `ALBW.exe` loads the Linux
i386 program like Linux's own loader would and gives it Windows versions of the C library, pthread
and POSIX calls; SDL3.dll; a bundled Mesa OpenGL fallback. Details: [windows/README.md](windows/README.md).

- Tested under Wine 11: title, file select, saves, audio (WASAPI), controllers, GPU and Mesa paths.
- **Not tested on real Windows hardware.** Under Wine it gets slow once many objects are drawn
  (1–2 fps at the file select's 3D preview; probably Wine's 32-bit OpenGL bridge). Needs a report
  from a real Windows PC.
- Save states do not move between the Linux and Windows builds; in-game saves do.
- **Tested in a Windows 10 VM (no GPU, KVM)**, which reproduced issue 7 (two "Not Responding" windows).
  Found and fixed in `windows/loader.c` (not yet released):
  - `__cxa_guard_release` unlocks the static-init lock from a thread that does not hold it. On real
    Windows that corrupts an SRWLOCK (a locked lock with no owner, threads wait for ever: the freeze after
    `audio: SDL3 'wasapi'`); Wine tolerates it. Mutexes and condition variables are now a
    WaitOnAddress lock that survives a stray unlock; the first one is logged.
  - A boot watchdog logs every thread's position (game function or DLL+offset) at 4 / 8 / 16 / 32 / 62 / 122 s.
  - The log is `albw.log` next to `ALBW.exe`, unbuffered; a `.3ds` / `.cci` next to `ALBW.exe` or in
    `roms\` is used when no ROM path is saved.
  - Without a GPU driver Mesa picks Direct3D 12 / WARP, whose C++ exceptions end the process; when DXGI
    lists no real adapter (only Microsoft's WARP / Basic Render Driver, vendor 0x1414) the software
    fallback uses softpipe (slow; llvmpipe gave "No matching GL pixel format" there). With a real adapter
    Mesa keeps Direct3D 12 on the GPU (fast; the `--software-gl` workaround for broken OpenGL drivers).
  - Released as v0.2.11. Not confirmed on a real GPU yet. In the VM (softpipe) the game also died once after
    about 9 minutes: 0xc000041d (fatal user callback exception) on a thread running in unmapped memory;
    cause unknown (dump kept in the VM only). Open: the WARP crash itself (`_com_error` while the game runs on
    its own stacks, FAST_FAIL_INVALID_EXCEPTION_CHAIN); a faster software renderer for no-GPU PCs.
  - After v0.2.11 (not released yet): issue 10 reported "cannot reserve memory ... apphelp.dll" on the first start
    and success on the second (Windows loads apphelp.dll, the compatibility shim, into a program it has not seen;
    a system DLL keeps its address until reboot, so the 12 relaunches did not help). Now `ALBW.exe` starts a copy of
    itself suspended, reserves the fixed ranges in it with `VirtualAllocEx` (only ntdll is mapped then), and
    resumes it (`launch_reserved`; log line "memory ranges: reserved by the launcher"); the old in-process path,
    plus unloading `apphelp.dll`, stays as the fallback (`ALBW_NO_LAUNCHER=1` forces it). `NvOptimusEnablement` and
    `AmdPowerXpressRequestHighPerformance` are exported so hybrid-GPU laptops run system OpenGL on the discrete GPU.
    Checked in the VM only. Also reported on #10: black screen after confirming the name, then a crash (RTX 5070 Ti,
    system OpenGL): no log yet.

## Texture packs (issues 1 and 4)

Citra / Azahar-format replacement textures work (`native/render/texpack.c`, `cityhash.c`; hook in `tex_upload`,
`render.c`). A texture is found by `tex1_<w>x<h>_<CityHash64 of its raw bytes>_<PICA format>_mip0.png` (the new hash,
`"use_new_hash": true`; old-hash packs are refused with a log line). Checked against Henriko Magnifico's ALBW 4K pack
(1080p and 4K versions): the hash code matches Azahar's CityHash on random data for every length up to 70000, the
title screen logo and intro paintings are replaced and upright (rows flipped for `flip_png_files`), 54 of the
title/intro textures are found on Linux, the same hashes come out on 32-bit Windows (VM), where the loader finds
the pack folder under `texture-pack\` by itself (`find_pack_dir`). Mip levels are generated; a replacement larger
than `GL_MAX_TEXTURE_SIZE` is skipped. Not done: textures the game draws at run time (as in Citra), old-hash packs,
stereoscopic 3D (issue 1), a memory budget for the 4K pack (about 1.9 GB of RGBA if every texture were loaded),
and PNG decoding is on the render thread (a large texture can hitch the first time it appears). Gameplay beyond the
title and intro not looked at yet.

## Open issues

| # | Issue | Needs |
|---|---|---|
| 1 | Dust effect when Link first leaves his house | a save state at the house door |
| 2 | Graveyard: enemies / meshes visible through gravestones | a save state in the graveyard |
| 4 | Rods (fire, ice, tornado, sand) on bushes | a save state near bushes with the rods |
| 10 | Winning the Yuga fight and the scenes after it (video ref. from 9:00) | a state late in the fight |
| 12 | Slot 4 event close-up shows a magnified quarter view | a state right before the close-up |
| – | The sage's large pink aura (boss cutscene) is faint | – |
| – | (fixed in master, BOOT_LOG 165) Swamp Palace: fog (mint green) was missing until the first sword swing | – |
| – | Fire / Tornado Rod cones and rings: drawn since v0.2.14 (mesh arrays bound; Fire Rod and the Yuga intro checked against the old build, Tornado Rod not seen yet); `ALBW_EFT_PRIM_SKIP=1` skips them as before. The Fire Rod ball is still dark olive instead of orange | a Tornado Rod save |
| – | Windows: speed on real hardware unknown | a Windows tester |
| – | Most dungeons after the Eastern Palace untested | play-testing |
| 14 | Slot 2 Zora's River crash (Shady Guy scene): not reproduced after the x87 fix | a report if it comes back |
| 18 | Merge camera: wall ends (160be) and corners (160bg) fixed; the slot 6 doorway wrap still to re-check | – |
| 19 | Terrain drawn as dark mud with blue tiles (screenshots/world-error.png) | a save state there |
| – | Sanitizer build: runs the castle route clean (160bd); cannot load save states from the normal build | routes from boot to more areas |

Not bugs, but old save states: states saved by older builds can carry stale data (e.g. the
"Nāy" A-button label after merging in slot 6); playing from an in-game save fixes it.

## Working notes

- **Check a release before publishing it.** Two shipped bugs came from never running the real package:
  v0.2.7's Windows loader lacked 5 libc functions the game imports (compare the game's undefined
  symbols with the loader table: `readelf --dyn-syms -W build/win/albw`), and every AppImage up to
  v0.2.9 carried an SDL3 without X11. For the second one, run the extracted AppImage on an X11
  display: `DISPLAY=:1 SDL_VIDEO_DRIVER=x11 LD_LIBRARY_PATH=<extract>/usr/lib <extract>/usr/bin/albw`.
- **Reproducing Steam Deck Game Mode without a Deck:** an Arch Linux container (`podman`, SteamOS is
  Arch) with `[multilib]` enabled, `xorg-xwayland` and `lib32-mesa lib32-libx11 ...`, running the
  extracted AppImage with `GAMESCOPE_WAYLAND_DISPLAY` set against a plain Xwayland. gamescope itself
  crashes in a container without a real GPU, but the SDL failure shows without it.

- **Build:** `./build.sh` (first time with the ROM path). Relink only:
  `ALBW_FCONV_INTERIM=0 ALBW_JOBS=2 tools/link.sh`.
- **Experiments go to a separate binary:** `ALBW_LINK_OUT=build/albw-dbg tools/link.sh`. The player
  runs `build/albw`; relinking it mid-session makes states saved meanwhile depend on a build that
  disappears (slot 5 was lost that way: states taken inside a function whose code changed cannot
  load).
- **Save-state compatibility:** avoid changing functions that threads park in (the thread start `0067628C`, `sdk/h3d.c`
  `dec_finish` / `dec_write`, `platform.c` `plat_end_frame`) unless needed.
- **Machine limits:** 13 GB RAM (about 10 GB free while idle), 8 cores; builds with `ALBW_JOBS=2`; one game or gdb run at a time.
- **Test harness:** `ALBW_ROUTE="at 60;load N;..."` (`load` is 0-based: user slot N = `load N-1`),
  `SDL_VIDEO_DRIVER=offscreen`, `ALBW_SHOT=<frames>` + `ALBW_SHOT_DIR`, `ALBW_KEEP_AFTER_SCANOUT=1`.
  Castle route to a wall merge: `ALBW_PRESS='1800:START,2200:A,2700:A'` and
  `ALBW_ROUTE="at 3300;scene DungeonEast 1 0;wait 300;goto -6 -4.0 0.3;hold CUP 60;wait 10;press A 6"`.
- **Debug switches added recently:** `ALBW_WALK_TRACE`, `ALBW_CALLX_TRACE`, `ALBW_TEXWORD_TRACE`,
  `ALBW_PASS_TRACE`, `ALBW_SKIP_TEX=<hex>`, `ALBW_SKIP_EFT`, `ALBW_SKIP_DRAW`, `ALBW_H3D_CALL_TRACE`.
- **Releases:** `tools/make_release_appimage.sh` (podman, Ubuntu 22.04 container) and
  `windows/build_windows.sh`; tag, then `gh release create`.

## Next steps

1. Get the Windows build run on a real Windows PC; fix what shows up (speed first).
2. The open issues above, as save states for them arrive.
3. Finish and verify the Yuga fight's ending and the scenes after it; then the next dungeons.
