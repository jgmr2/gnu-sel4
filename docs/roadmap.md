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
Remove the test account x/holamundo and the auto-login; privacy policy for the usage log; Google
login only identifies (scope drive.file first; restricted scopes need verification).

## First step for the next session
List real Java support tickets (application, Java version asked for, the error, today's fix):
the first target is chosen from them.
