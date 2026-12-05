# Roadmap: Linux compatibility as the product (ideas of December 2026)

Shared by all branches (written on `cloud`, merged up). Not a promise: a record of the reasoning.

## Goal
GNU/wasm (the browser port, never "seL4 in the browser": it has no kernel) as a delivery layer for
legacy and internal enterprise software: one site and one app repository, updated with F5 (with
pinned versions and channels, because a certified ERP cannot change overnight). Starting case:
**Java** (JNLP, JARs, one pinned JRE per application). Known competitors to check before
positioning: CheerpJ, CheerpX, VDI/Guacamole. What differs: open, auditable, an seL4-based model.

## Principle
Make the system behave like Linux (syscalls, /proc, epoll, futex, shm) instead of patching programs
(Chromium, JVM, Python, Rust). Develop on `cloud`, merge up (cloud -> desktop -> wasm).
1. Shared logic goes behind the existing interfaces (`mem_*`, `slot_*`), never straight to the kernel.
2. A new `mem_*` function on `cloud` gets its `mem_wasm.c` version in the same commit (`-ENOSYS` if need be).
3. After each merge up: rebuild the wasm kit and run the smoke test (a CI job is missing).
4. What wasm cannot give (shared memory between processes, threads for now) is documented in
   `docs/branch-wasm.md`, not hidden behind `#ifdef`. Merge up often, in small steps.
5. Every port is a recipe (`ports/<package>.sh`: version, patches, flags) so the community can send one.

## Order
terminal (terminfo, vim/top/clear) -> threads + futex -> network bridge (WebSocket to TCP gateway with
a destination policy) -> git/curl -> C/C++ toolchain -> Python -> Java (OpenJDK Zero + IcedTea-Web,
to be verified) -> identity (OIDC, Kerberos/AD) -> encrypted remote FS (key custody: undecided).
Big GUI: SDL2 with its own backend, DOOM as the demo (doom1.wad or Freedoom, GPL), audio, then
PSX (user-supplied BIOS). Chromium last, on `cloud`/`desktop` only (`--no-sandbox --disable-gpu`).

## Candidate GNU tools (verify what the disk has)
ncurses, nano, coreutils, bash, findutils, grep, sed, gawk, diffutils, tar, gzip, xz, make, m4,
autoconf/automake (need perl), binutils, git, curl, openssl/mbedTLS, sqlite, jq, gettext, bc.

## Before anything public
Remove the desktop branch's test account and its auto-login; privacy policy for the usage log;
GitHub login only identifies (no repository scopes).

## First step for the next session
List real Java support tickets (application, Java version asked for, the error, today's fix):
the first target is chosen from them.

## Measured on December 5, 2026 (one laptop, i5-8350U, QEMU+KVM; repeat before quoting)
Same VM for both systems (tools/bench/bench.py, preflight checks, ~27 s): GNU/seL4 was 1.8x to 8.6x
slower than Linux in every test; the README's table compared against Linux in Docker.
- A system call costs ~9,800 cycles round trip and posix_server works ~400 of them. Fixed: the vDSO
  was lost after vfork+exec (posix_spawn); a timer IPC on every call (load average); 4-word messages.
  fstat went from 8.6x to ~6x Linux. Not the cause: message length (fastpath), debug kernel (~13%).
- PCID (tools/sel4-kernel.sh pcid): -14%. The SDK has it off; this CPU needs the Meltdown mitigation.
- A passive posix_server (MCS: no scheduling-context switch per call) hangs at boot: to investigate.
- SMP kernel: the plain IPC gets 60% dearer (the kernel lock).
- Rings (tools/ringproto): a request through shared memory with both sides spinning on two cores
  costs 200-400 cycles (Linux's syscall here ~1,700). Any cross-core wake-up costs >= 20 us under
  KVM (~60 us after a long idle; ~23 us with the idle thread spinning, tools/sel4-kernel.sh idle-poll).
  The server must spin longer than the gap between requests; the design: one wake-up per burst (the
  server drains every process's ring, spins a short while, sleeps), work piggybacked on wake-ups that
  happen anyway, asynchronous calls, and a dedicated spinning core only under sustained load, chosen
  by a control-plane "master" (never on the data path). Desktop idea: the master and system services
  on efficiency cores, the rings of heavy processes on performance cores.
- Burst mode, no dedicated core (MODE=burst-same / burst-other tools/ringproto/run.sh): K requests
  queued at once and one wake-up per burst. Same core: 12,943 cycles per request at K=1, 3,321 at 4,
  880 at 16, 206 at 64 (below Linux's syscall from K~8). Server on another core that sleeps between
  bursts: 46,806 / 11,529 / 2,829 / 696 (the cross-core wake-up). It pays only when calls queue up:
  many processes at once, or calls that need no immediate answer (asynchronous).
- The real system already has the same-core burst: POSIX_SYS_BATCH (up to 128 calls in the shared
  buffer, run in order, one IPC). fstat per call: 10,284 cycles plain, 2,567 in batches of 4, 700 of
  16, 224 of 64, 148 of 128; posix_server's own work is ~100-150. bench.py's batch_fstat_100k
  (batches of 16): 37.7 ms against Linux's ~90-100 ms of plain fstat. The mechanism exists; what is
  missing is programs using it without being changed (next: where libc and the runtime can batch on
  their own without changing POSIX semantics, and a ring the server drains on every entry).

### Lookup and stat cache in posix_server (December 5, 2026)

`ls -l` of 2000 files on ext2 (readdir + fstatat each), warm:

| | before | with the cache |
|---|---:|---:|
| one by one | 50–57 ms | 20–21 ms |
| `POSIX_SYS_STATAT_MANY` | 38–43 ms | 9.2–9.4 ms |

- Path + follow + credentials -> inode, and inode -> stat, in posix_server (4096 entries each; 1024 thrashed on a 2000-file pass).
- Operations on names, links or permissions empty both; writes, truncate and times drop only that inode's stat.
- The first (cold) pass still costs one `fs_ext2` IPC per lookup and per stat.

### Quotable benchmark and the first multi-core step (December 5, 2026, night)

Method: release kernel, clang -O2 on both sides, QEMU pinned (`--pin`), a fresh disk, 7 runs
(README has the table). Release is ~10% faster than debug; the gap to Linux barely moves.
New real workload: HTTP/1.1 on loopback, 5000 requests over keep-alive: Linux 70 ms, GNU/seL4
195 ms (2.8×); 500 connections with one request each: 29 against 48 ms (1.6×).

Multi-core, phase A (processes on other cores, `SMP_CORES=4`, smp-release kernel):

| 4 vCPUs | Linux x1 | Linux x4 | GNU/seL4 x1 | GNU/seL4 x4 |
|---|---:|---:|---:|---:|
| arithmetic only | 122 ms | 133 ms | 134 ms | 152 ms |
| 20000 `fstat` per process | 19.5 ms | 21.6 ms | 115 ms | 1566 ms |

Computation scales; system calls do not, because they all go to posix_server on core 0 and a
cross-core call costs ~20 µs under KVM. Phase B has to serve calls on the caller's core. Phase A
also has an intermittent hang (TODO, Now 4), so it stays off by default.
