# Branch `cloud`

**What it is.** The integration base: posix_server and its VFS, fs_ext2, the network stack, the
runtime and musl, the ports, the build and the tests, plus the cloud profile (`PROFILE=cloud`: a
release kernel, a read-only root, `cloud.img` and a Compute Engine image), native containers
(`molcajete`, `/bin/mol`) and the performance work (B1–B6, the batched calls, the lookup and
stat cache). It has no Linux VM, no fbcon and no desktop: they were removed on 2026-12-04
(c7474ae) and live on `main` and `desktop`.

**Build and test.** `../../dev.sh make` (with `./dev.sh build` once), `make test` (47 tests,
~25 s, on any machine with KVM), `PROFILE=cloud` for the cloud image. Benchmarks:
`tools/bench/bench.py`, one source for GNU/seL4 and Linux in the same VM; the README has the
numbers. CI runs the build from scratch and `make test` on every push.

**Why work here.** A security fix, a faster path or a POSIX feature made on `cloud` reaches the
desktop and the browser build by a merge. The reverse does not hold: a fix made only on `wasm`
stays there. If a branch needs a change in shared code, make it here.

## Critical to repair

1. **One CPU.** The default build uses one core and posix_server is a single thread that serves
   almost every call. Measure 4 vCPUs against Linux before more single-call tuning (`TODO.md`, Now 4).
2. **Slower than Linux wherever a call reaches posix_server**: `fstat` 5.2×, disk write +
   `fsync` 5×, `ls -l` 10×, disk read 2.7× (README table, same VM, debug kernel). The batched
   calls amortize the IPC, but no unmodified program uses them yet.
3. **Benchmarks are one configuration**: debug kernel, a laptop without CPU pinning, no real
   workload. Fix that before quoting a number outside the project (`TODO.md`, Now 3).
4. **posix_server is one big trusted component.** A bug in any of processes, files, network or
   the tty takes the system down, and the jails (`CAP_OP_JAIL`) have no network or process
   namespaces yet. Do not call the containers a security boundary.
5. **The cloud image is not ready for a public network**: it ships the development account
   files and SSH accepts passwords (`TODO.md`, Now 1).
6. **CI's test step may fail without failing the run** (GitHub's AMD runners have read the disk
   as 0 bytes); the build must pass. Make it required once that is understood.
7. **No measure of POSIX conformance.** Run the Open POSIX Test Suite before claiming
   compatibility.
8. **`molcajete` is M1–M2**: native images only; no OCI pull, overlay root, limits or virtual
   networking.

## Rules

- Tests first for what is fixed here; a benchmark number goes with the commit that moves it.
- Logs as `TODO.md` says (JSON Lines, every failure path logs).
- No commit to `main`: it is moved with `git merge --ff-only cloud` after the full test run.
