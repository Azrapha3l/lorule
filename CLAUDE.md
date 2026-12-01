# Claude collaboration notes

This is Azrapha3l's Lorule fork. Read `ROADMAP.md` and the current request in `CLAUDE_HANDOFF.md` before working. The user wants low token use, focused contributions, and upstream credit preserved.

## Working rules

- Work only on the specifically assigned goal and inspect only the named files plus directly required references. Don't scan or summarize the entire repository.
- Start with a compact answer that names the relevant file/symbol and evidence. Separate confirmed facts from inference. Flag assumptions and unresolved questions.
- Do not repeat setup/context already in `ROADMAP.md` or the handoff. Keep audits to the requested word limit.
- Unless the handoff explicitly asks for a code change, do not edit files, build, or run tests. Codex owns implementation and verification.
- The user's ROM is outside this Git repository at `../rom/`. Never move it into the checkout, stage it, upload it, or include ROM/game-derived data in a patch or release.
- Preserve upstream/decompilation attribution and existing license boundaries. Do not suggest copying emulator code unless a concrete missing capability requires it.
- If proposing a change, give a minimal sequence and identify the one highest-value next action.

## Handoff convention

Codex updates `CLAUDE_HANDOFF.md` with one bounded task and any needed context. Claude returns findings for Codex to apply; do not leave broad independent work running. Keep any reply under the task's word limit.
