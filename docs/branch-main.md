# Branch `main`

**What it is.** The last whole-system release that was tested: the x86_64 and ARM64 builds, the Linux VM
with Docker, the ARM64 Wayland desktop, the x86 live diagnostics. Nothing is committed here
directly: it moves up with `git merge --ff-only cloud` when `cloud` passes the full test run.

**State (December 2026).** It is behind: `cloud` is 15 commits ahead (cloud profile, native
containers, the performance work B1–B6), `desktop` 19, `wasm` 26. It has none of the benchmarks
in the README table, no `PROFILE=cloud`, no `molcajete`, no Windows-like desktop, no wasmkit
(only its first experiments and the qemu-wasm archive are in `TODO.md`).

**Critical to repair.**
1. Move it up: nothing in `main` is wrong, but it is where people land and it shows a system
   that is months behind. The condition is the full `make test` on a machine with VT-x (the
   public runners cannot run the VM tests: `TODO.md`, item 2).
2. Keep it releasable: tag what is promoted (`v0.N`), so a release can be found.

**Rules.** No direct commits; no history rewrites; the branch is only ever fast-forwarded.
