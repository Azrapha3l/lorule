# Static recompiler: the game built from the player's own .code

Decision (user, 2026-11-30): a **full** static recompiler. At prepare time the launcher
translates every function of the ROM's ExeFS `.code` (ARM11 machine code) into C, compiles it, and
links it with the native layer (SDK, renderer, audio, platform). The decompiled C (matched +
Ghidra-derived) stops being the game code. Nothing of the game is shipped: the C exists only on
the player's PC, generated from their dump. Same model as N64Recomp and the user's EoW recomp.

## What has to be translated (USA .code, measured 2026-12-01)

| | |
|---|---|
| text | 0x00100000-0x00693000, 1,460,224 words (incl. literal pools and strings) |
| known function starts | 26,274 (decomp jobs + map + relocated starts) |
| VFP | ~157k instructions (vldr/vstr/vmov/vmul/vmla/vcmp/vcvt/vdiv/vsqrt, vpush/vpop, vldm/vstm), single and double |
| indirect branches | ~14.9k `bx/blx reg` (virtual calls, function pointers), ~800 `ldr pc`/`add pc` (switch tables, returns) |
| Thumb | small: parts of the C runtime at the start of .text and a few blocks (e.g. near 0x3007D0) |
| exclusive access | ~87 `ldrex/strex` (atomics, mutexes) |
| coprocessor | `mrc p15, c13` (thread pointer); `svc` (kernel calls, inside the SDK) |

(Counts of svc / mrc / undecodable words also include pool data read as instructions: upper bounds.)

## Architecture

```
launcher Prepare
  extract .code -> game/        (exists)
  recomp: decode + translate    tools/recomp/  -> build/recomp/<code sha1>/*.c   (cached by hash)
  compile (clang, parallel)     -> objects
  link with native layer        tools/link_pe.py (gamedata step mostly disappears)
```

### Guest memory: identity mapping (recommended)
Guest address == host address. The PE moves out of the way (`--image-base 0x10000000` or higher), and
at start-up the runtime reserves and fills the 3DS layout at its own addresses: .code text + rodata
(0x00100000..), .data / .bss (0x006FF000..0x007AFE34), heap (0x08000000), linear heap, stacks,
TLS. Consequences:
- **No relocation of game data at all**: the ROM's data image is copied as is; every pointer in it
  is already right. gen_data.py's pointer heuristics (text words, halfword tables, pool remapping,
  the 0x30000000 fixed copies) go away, and with them that whole class of bugs.
- Literal-pool loads (`ldr rX, [pc, #n]`) are folded to constants at translation time.
- The native layer keeps reading game structures through 32-bit pointers unchanged.
- Function pointers in data stay ARM addresses; indirect calls go through a dispatch table
  (address -> host function), unknown targets fault with the address.
Alternative (base offset: host = base + guest) avoids fixed addresses but costs an add on every
memory access and breaks the native layer's direct pointer use: not recommended.

### CPU state and calling convention
`struct Ctx { u32 r[16]; u8 n, z, c, v, q; u32 ge; float/double vfp[32 s / 16 d]; u32 fpscr; ... }`, one per
guest thread (TLS pointer). Each guest function becomes `void f_XXXXXXXX(Ctx *c)`. Within a
function, registers and flags live in C locals (loaded from / spilled to `c` around calls) so clang
removes dead flag computations. Branches inside a function -> `goto`; `bl` -> direct C call;
returns (`bx lr`, `pop {.., pc}`) -> `return`; tail branches to another function -> call + return.
Conditional execution -> `if`. VFP: SSE single/double with flush-to-zero + default NaN set
(the 3DS runs in RunFast mode), fused multiply-add never contracted.

### Function discovery
Seeds: known starts (decomp jobs/map/usa_start_fixes), `bl`/`blx` targets, entry point, code
addresses found in data (vtables, callback tables; this is how the 3 source-less USA functions are
reached), `ldr pc` / `add pc` switch tables (armcc pattern: bounds check + table after the jump).
Recursive descent per function; ARM/Thumb state from the target's low bit and interworking. A
function that cannot be fully decoded is reported by address at prepare time (not silently stubbed).

### Native layer: what stays
Measured definitions of `func_<ADDR>` by folder: sdk 510, audio 35, runtime 15 (keep: they replace
the 3DS SDK/OS/GPU/sound with PC implementations); render, platform (no game functions; keep).
game ~2200, compilefix ~2500, robust ~800, route/hot/gameplay/framework/core ~770: these exist to
fix wrong Ghidra / converter output. With exact translation they are **dropped**, except deliberate
behaviour changes (widescreen / zoom / single-screen / camera hooks, native/wraps.txt eft
translation): an audit lists those as "hooks" to keep.
Bridges, generated from the native C prototypes (parsed by clang): recompiled -> native (an
override at address X: r0-r3 + stack words + s0-s15 into the C call, result back to r0/r1/s0) and
native -> recompiled (`func_X(args)` stubs that load a Ctx and call `f_X`). The AAPCS-VFP argument
mapping the decomp already assumed (hard float) is the rule. Kernel calls (`svc`) only occur inside
SDK code; every SDK function reached must be a native override (a reached `svc` = prepare-time /
run-time error naming the function).

## Toolchain on the player's PC
The translator is Python (the launcher already is; no new runtime). The decoder is our own table
for the instructions armcc emits (ARMv6K ARM + Thumb-1 + VFPv2), cross-checked during development
against `llvm-objdump --triple=armv6k --mattr=+vfp2` (already in the shipped toolchain).
Output split into a few hundred translation units, compiled in parallel at `-O1`; results cached by
the `.code` SHA-1, so Prepare is slow once (estimate 5-20 min, to be measured in phase 1) and fast
afterwards.

## Phases (each ends with something verifiable)

| Phase | Work | Done when |
|---|---|---|
| 0 Spike | decoder + translator for the ARM subset of ~200 leaf / small functions (math, string, sead) | recompiled versions match the hand-matched sources on randomized inputs (test harness) |
| 1 Coverage | full ARM + Thumb + VFP, discovery, switch tables, whole-.code translation | all 26k+ functions translate and compile; size + compile time measured |
| 2 Runtime | identity memory map, PE rebase, Ctx / threads, dispatch table, p15 TLS, ldrex/strex | a recompiled function runs inside the current build (one override swapped in) |
| 3 Bridges | native <-> recompiled bridges from prototypes; override + hook audit | boots to the title with recompiled game code + native SDK; **title intro animates** |
| 4 Launcher | Prepare step 3 = recompile; cache; progress UI | clean folder prepared from the .3ds only |
| 5 Parity | gameplay, save states (Ctx + guest memory), performance | play-through checks; Linux build decision |

## Risks / open questions
- Compile time and memory on the player's PC (1.46M instructions of C); mitigated by splitting,
  -O1, caching; measured in phase 1.
- Indirect branches into the middle of functions, shared tails, hand-written assembly in the C
  runtime (Thumb): handled as extra entry points; reported when unresolved.
- Threads: the native os.c scheduler runs guest threads on host threads; each needs its Ctx and
  guest stack; ldrex/strex become host atomics.
- Save states from the decomp build will not load (different state layout); acceptable.
- Linux: the same recompiler output works for the ELF build later; until then Linux keeps the decomp.
