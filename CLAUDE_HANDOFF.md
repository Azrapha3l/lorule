# Claude handoff

Use the current bounded prompt below for the next Claude review. It is intentionally read-only and narrow; Codex owns implementation and verification. There is no connected Claude execution endpoint in this session, so hand the prompt to Claude separately.

## Task 1 — USA build path audit

```text
Read CLAUDE.md and the Goal 1 section of ROADMAP.md. Audit only these files: tools/extract_code.py, build.sh, tools/gen_data.py, and the EU/USA address-map handling in tools/build_decomp.py. The USA ROM is already supplied outside the repo at ../rom/; do not open, copy, hash, or otherwise process it.

In <=350 words, report: (1) the exact current USA blockers, (2) the smallest safe changes needed to select/validate USA vs EU code and route it through the existing build, (3) any compatibility risk in using the map or generating data from USA code, and (4) the most useful code-level checks before a user boot test. Cite file names and symbols/lines. Do not edit files, build, run tests, inspect the decomp tree, or give generic emulator advice. Do not restate project context from the roadmap.
```

## Handoff status

- **2026-11-30, Claude (implemented at the user's request):** standalone PE builds and boots to game main with the USA ROM: `cmake --preset windows-i686 -DALBW_ROM=... && cmake --build --preset windows-i686` -> `build/win/albw.exe` + `SDL3.dll` (docs/BUILDING.md). New: `tools/coff_sym.py` (COFF symbol normalization), `tools/link_pe.py`, `tools/win_deps.py`, `gen_data.py --coff`, `boolret.py --coff`, PE support in `x87check.py`, `native/include/albw_pe_compat.h` + `native/include/pe/`, `native/runtime/win_posix.c` / `pe_gamedata.c`, PE guards in crash/prof/ss_convert/savestate/glibc_compat. Fixed for all targets: `build_decomp.py` `object_symbol` NameError (ELF path), USA literal pools of edited functions (`gamecode.eu_code_address_to_usa`), `fs.c` ROM region check follows the build region. Windows decomp objects now use the SSE float model and C++ units `i686-pc-windows-itanium` (cdecl methods). Update: the PE now reaches the USA title screen (STATUS.md top section); 42 misplaced Ghidra-derived functions are relocated from the USA code (`gamecode.usa_start_fixes`), 3 source-less vtable functions trip `albw_missing_fn`. Linux build not re-run here (no Linux host).
- Repo cloned at `source/`; ROM copy lives at sibling `rom/`, not inside Git.
- Codex has started the USA path: extraction recognizes the supplied USA `.code` hash, region selection flows into the decomp/data/link steps, and USA system-region defaults are set. These edits are uncommitted and still need full build/boot validation.
- User clarified Goal 2: Windows must produce a standalone PE containing the game code, with no WSL and no Linux ELF guest. This requires a Windows-specific compile/link/runtime port; current `windows/loader.c` is not an acceptable final architecture.
- Initial PE compile slice: Windows branches for fixed-address memory and stack switching in `native/runtime/pmem.c`, `lowmem.c`, `ss_ctx.c`, and `native/sdk/memory.c` compile to 32-bit COFF with the installed Clang. The decompiled game code compiles in full, but the native runtime still has direct POSIX dependencies to port. No complete PE link or game boot has been attempted.
- Windows game-code compile milestone: all 26,237 USA snapshot source units compile to raw i686 COFF using LLVM-MinGW 20261117. Two `static __forceinline` collisions were fixed with a narrow build-copy rewrite. Output is in ignored `build/decomp-windows/`; this does not produce link-normalized objects or a PE. LLVM-MinGW's `llvm-objcopy` rejects the ELF pipeline's `--localize-symbol`, `--weaken-symbol`, and `--add-symbol` operations for COFF, so the current report labels results `raw_coff` and omits ELF-style unresolved-symbol diagnostics.
- No emulator source is needed for this project's current static decompilation/native-port pipeline.
- Next bounded review is Task 2 above. Codex owns implementation and updates this file only when a new focused review would help.

## Task 2 — Standalone Windows PE feasibility review

```text
Read CLAUDE.md and Goal 2 in ROADMAP.md. Inspect only tools/build_decomp.py, tools/link.sh, native/runtime/pmem.c, native/runtime/lowmem.c, native/runtime/ss_ctx.c, native/sdk/memory.c, native/runtime/entry.c, and windows/loader.c. The requirement is a Windows PE executable containing the game code, built on Windows without WSL and without a Linux ELF guest in the release; Linux's existing ELF build must continue to work. All 26,237 USA decomp units now compile to COFF, but only raw objects exist; no PE linker or full target is implemented.

Return <=450 words: (1) exact remaining blockers to compiling/linking the current 32-bit game as PE, including fixed addresses and ELF-only rewriting, (2) review whether the new memory/stack PE branches preserve the existing Linux path and what their Windows assumptions need, (3) the smallest target-specific compiler/linker/runtime design that preserves Linux, (4) the main feasibility risk. Cite symbols/lines and distinguish verified facts from inference. Do not edit files, build, run tests, scan unrelated runtime implementations, suggest WSL/Docker/Linux ELF packaging, or restate project setup.
```

## Task 3 — COFF symbol and PE link design

```text
Status: the proposed three-object linker check is complete. On LLVM-MinGW 20261117 / LLD 23.1.6, `--Xlink=-alternatename:_old_name=_new_name` resolves an undefined `_old_name` to `_new_name`; a direct `_old_name` definition remains distinct and is called instead. With `--allow-multiple-definition`, a regular `_data_X` definition wins over an absolute `_data_X` even when the absolute-object input is first. In a regular-vs-COMDAT duplicate-data probe, both data sections remain and the first global definition wins. A raw COFF probe confirmed an external absolute `_data_X=0x30000000` resolves a reference and produces a refptr containing 0x30000000. Setting a defined symbol's storage class EXTERNAL (2) to STATIC (3) links but preserves duplicate data sections as local staging symbols. Better for canonical game-data definitions: mutating a defined symbol's section number/value to undefined (section 0/value 0, retaining EXTERNAL) lets the absolute `_data_X` satisfy same-object and cross-object relocations; two same-named COMDAT data sections then link away, leaving ROM-generated data as the source of truth. This requires generating absolute `section_ref()` aliases/values in COFF mode; the current ELF behavior emits staging-section labels and must not leak those into game pointers. `llvm-objcopy --redefine-sym` renamed a function symbol successfully and the renamed object linked, even though its COMDAT section retained the old name. These are small synthetic probes, not a project link.

## Task 4 — Review fixed-address staging and data relocations

```text
Read CLAUDE.md and Goal 2 in ROADMAP.md. Inspect only tools/gen_data.py, tools/build_decomp.py, tools/link.sh, native/runtime/pmem.c, native/runtime/entry.c, and the verified COFF behavior in Task 3 above. The Windows target compiles all 26,237 USA decomp units to COFF. LLD 23.1.6 resolves a COFF absolute `_data_X` symbol to 0x30000000, but a regular definition overrides it even when the absolute object is first. A probe changing a defined COFF data symbol's section number/value to undefined (section 0/value 0, EXTERNAL storage class) let the absolute alias resolve same-object and cross-object references; two same-named COMDAT data sections were discarded, leaving no duplicate data storage. The current `gen_data.py` emits staged `.albw_ro/.albw_rw/.albw_zi` sections, `.set` data aliases to staging sections, and pointer words via `section_ref()` / `word()`.

In <=450 words, review whether the proposed Windows scheme (stage the USA ROM data sections in the PE, copy/zero them to 0x30000000/0x30100000/0x30200000 before any game code, make compiler-emitted game-data definitions undefined COFF symbols, and define absolute aliases for game references) preserves all data pointers and initialization. Identify exact changes needed in `gen_data.py` so neither exported `data_X` aliases nor pointer words bind to staging addresses; discuss same-object relocations and `albw_ctors` ordering. Check whether `pmem.c`/`entry.c` can support reservation/copy order and page protections. Cite exact functions/lines. Do not edit files, build, inspect unrelated runtime files, propose Linux ELF/WSL packaging, or restate project setup.
```
```

## Codex finding — USA instruction and intrinsic scan (2026-11-30)

The USA raw code was decoded as ARM32 little-endian in IDA (the raw loader initially defaulted to ARM64, so its first disassembly was invalid). This was a source scan plus address-level verification; no PE was linked and the game was not booted.

- USA `0x0069208C` is `CDPCC p15, 0xF, c15,c15,c13,7`. Ghidra represents it as `coprocessor_function` in `decomp/src/ghidra_fallback/ghidra_analyzed5_v4/006/func_00692084.c`. The callgraph path is `00590DEC -> 00691F88 -> 00692084`; `native/compilefix/func_00590DEC.c` replaces `00590DEC` with host `fmodf`, so this coprocessor helper appears avoidable at runtime. The intrinsic itself has no implementation in `native/runtime/intrinsics.c`; ensure the Windows link either drops the replaced weak function section or handles any residual reference.
- USA `0x005FC9F0` decodes as `LDCGE p14,c6,[R0],{0x8F}` and is represented as `coprocessor_load` in `.../005/func_005FC9BC.c`. The function has no incoming direct call in `native/gameplay/tools/callgraph.json`; the native `func_005FC6C0` constructor does not install it. Treat this as a low-priority Ghidra boundary/data-artifact candidate until xrefs or runtime evidence says otherwise.
- `halt_baddata()` remains in Ghidra fallback sources for `00114608`, `0011466C`, `006920B0`, `006920F8`, and `005FC9BC`. Runtime implementation in `native/runtime/intrinsics.c` is fatal. `00114608` has many callers and handles normal conversion cases in C, but its exceptional path calls `0011466C`, which is truncated after a bad-instruction warning. This is a real edge-case validation item, especially for NaN/out-of-range conversion paths; no native override was found for `00114608`.
- `software_interrupt()` appears 289 times across current C/header sources and is deliberately a fatal tripwire. The runtime comment says SDK functions are replaced at the native API layer; any remaining USA route into one of these calls would fail at runtime.

Conclusion: no evidence from this scan requires a general ARM instruction emulator, but there are coprocessor pseudo-intrinsics and Ghidra bad-instruction edges that must be link-checked and runtime-checked. The repository still marks USA as untested in `MISSING.md`; do not call USA support verified until the PE boots and reaches gameplay.

## Azahar source reference

The emulator checkout is at `../reference/azahar` (next to `source/` and `rom/`). Use it as a read-only semantic reference when a particular ARM11/A32 instruction or CPU-state effect is unclear. Azahar selects its `ARM_Dynarmic` A32 JIT on x86-64; Dynarmic lists ARMv6K as a supported guest and x86-64 as a supported host. This can help confirm register, flags, VFP, CP15, and exclusive-access behavior, but the JIT produces host machine code at runtime rather than decompiled C. For Lorule, compare a specific USA instruction/function against Ghidra C and the native replacement, then report the mismatch and expected state effects. Do not copy Azahar implementation code into Lorule without checking that file's license and the project's distribution implications.

The Azahar checkout is shallow and its `externals/dynarmic` submodule is not initialized. Azahar's own ARM wrappers and interpreter sources are present; inspect the submodule only if the exact JIT implementation is needed. Azahar files have GPL-covered components; Dynarmic is separately licensed (0BSD), so check the relevant file's license before reuse.

## Later Claude review prompts (use only if needed)

- **Windows runtime:** After a standalone PE exists, review its startup/runtime entry points and identify the smallest real-Windows smoke-test plan. Do not scan unrelated game code.
- **Single screen:** Review the README controls and relevant menu/input code only. Identify one short user test that distinguishes a real usability defect from preference; avoid broad UX redesign.
- **RecompLauncher:** Check the current official developer guide/schema and the release packaging scripts. Propose the smallest valid `recomplauncher.json` for the actual artifact layout; include only supported fields. Recheck current docs at that time.
