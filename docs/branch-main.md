# Branch `main`

**What it is.** The last whole-system release that was tested: the x86_64 and ARM64 builds, the Linux VM
with Docker, the ARM64 Wayland desktop, the x86 live diagnostics. Nothing is committed here
directly: it moves up with `git merge --ff-only cloud` when `cloud` passes the full test run.

**State (2026-12-05).** It is behind: `cloud` is 26 commits ahead (the cloud profile, native
containers, the performance work, the removal of the VM and the desktop from the shared base),
and `desktop` and `wasm` more. Its last CI run passed (2026-12-02).

**Critical to repair.**
1. Move it up: nothing in `main` is wrong, but it is where people land and it shows a system
   that is months behind. The condition is a green CI run of `cloud` (build and `make test`).
   Moving it up also removes the Linux VM from `main` (it stays in history and on `desktop`).
2. Keep it releasable: tag what is promoted (`v0.N`), so a release can be found.

**Rules.** No direct commits; no history rewrites; the branch is only ever fast-forwarded.
