# Branch `cloud`

**What it is.** The integration base. It holds everything the other branches share: the
protection domains (fs_ext2, the console, the network stack, the VMM), posix_server and its VFS,
the runtime and musl, the ports, the build and the tests, plus what this branch added to `main`:
the cloud profile (`PROFILE=cloud`: a 9 MiB `cloud.img`, a read-only root), native containers
(`molcajete`, `/bin/mol`, with `docker` and `podman` aliases, on capabilities and jails), and the
performance work B1–B6 (shared `MAP_SHARED` on tmpfs, the syscall batching ring, a loopback TCP
fast path, thread and `.text` caches, write coalescing, the read-only vDSO page).

**Build and test.** `make PROFILE=cloud`; `make test` (47 tests passed at the last run, on a
machine with VT-x; `make LINUX_VM=no` for machines without it). Benchmarks: `tools/bench`,
one source for GNU/seL4 and Linux; the README has the numbers.

**Why work here.** A security fix, a faster path or a POSIX feature made on `cloud` reaches the
desktop and the browser build by a merge. The reverse does not hold: a fix made only on `wasm`
stays there. If a branch needs a change in shared code, make it here.

## Critical to repair

1. **It is slower than Linux where posix_server's IPC is paid per operation.** `posix_spawn`
   2.4x, `pthread` 1.75x, `fsync` writes 1.26x, loopback `sendfile` 2.5x (`TODO.md`, Cloud &
   Performance Roadmap). The wins are real but come from skipping the call (vDSO, batching).
   The structural answer is items 10 and 11: rings, and a split, restartable server.
2. **posix_server is one big trusted component.** A bug in any of processes, files, network or
   the tty takes the system down, and the jails (`CAP_OP_JAIL`) have no network or process
   namespaces yet (item 12). Do not call the containers a security boundary before item 12.
3. **Reliability that is known and open** (`TODO.md`, item 2): about one boot in 12, a SIGABRT of
   `s6rc-oneshot-runner`; reports of `/tmp` access problems on an older disk (check its mode,
   1777 root); the disk reading 0 bytes on GitHub's AMD runners, so CI builds but cannot run the
   whole test run (it needs a self-hosted runner with VT-x).
4. **No measure of POSIX conformance.** Run the Open POSIX Test Suite for a number per area
   before claiming compatibility.
5. **`molcajete` is M1–M2.** No OCI pull, no overlay rootfs, no per-container memory limits or
   virtual networking (M3+). Its images are native ones.
6. **Benchmarks are one QEMU configuration.** Repeat them (different host, KVM on and off)
   before quoting them outside the project.
7. **`make test` is the gate for everything above it.** The desktop and wasmkit have no
   tests in it (see their branches); a change here can break them without any test saying so.
   Until they have tests, merge `cloud` up and look at them by hand.

## Rules

- Tests first for what is fixed here; a benchmark number goes with the commit that moves it.
- Logs as `TODO.md` says (JSON Lines, every failure path logs).
- No commit to `main`: it is moved with `git merge --ff-only cloud` after the full test run.
