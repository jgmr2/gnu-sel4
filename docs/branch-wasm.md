# Branch `wasm`

**What it is.** `desktop` (see [`branch-desktop.md`](branch-desktop.md)) plus **wasmkit**
(`projects/gnu-sel4/wasmkit/`): GNU/seL4's POSIX layer compiled to WebAssembly and run in a
browser page. There is no seL4 kernel and no emulator: Microkit's API is implemented on Web Workers
and one shared `WebAssembly.Memory`, each protection domain is a worker, and each process is a
worker with a memory of its own that talks to `posix_server` through a copy of its shared buffer.
The programs are compiled for wasm32 with `sel4-cc` (musl port in `musl/wasm32`). It starts in
about 0.3 s, against minutes for qemu-wasm (kept in `archive/qemu-wasm`).

**What works (December 2026).** A text shell with dash (pipelines, subshells, jobs: `fork`
by binaryen's asyncify); the desktop in a canvas (taskbar, Start menu, files, settings, a
terminal with a shell on a pty); keyboard and mouse; the disk kept in the browser (OPFS) between
visits; a usage log for every visit.

**Build, run, test.**
```
projects/gnu-sel4/wasmkit/make.sh          # docker image gnu-sel4-dev-llvm:local, then post-fork.sh on the host
projects/gnu-sel4/wasmkit/serve.sh 8099    # http://localhost:8099 (COOP/COEP headers; ?text for the shell)
node projects/gnu-sel4/wasmkit/tools/browse.mjs 'http://127.0.0.1:8099/?test=x' --wait 7000 --click 40 778 --shot out.png
python3 projects/gnu-sel4/wasmkit/tools/logs.py           # the last visits' logs (wasmkit/logs/, not in git)
```
Page parameters: `?text` (no display), `?fresh` (drop the saved disk), `?nosave`, `?debug`,
`?test=<name>` (labels the log). The first build needs the network once (`npm` fetches binaryen 132
into `build-wasm/tools`; the image's 120 cannot instrument code with exception handling).

**Where the code is.** `wasmkit/site/` (the page: `wasmkit.js`, `worker.js`, `proc.js`,
`persist.js`, `telemetry.js`), `server/mem_wasm.c` (process memory in place of `mem.c`),
`runtime/wasm.h` and the `__wasm__` parts of `runtime/syscall.c`, `apps/webdesk/` (the desktop's
programs as windows of one process), and the `WEBDESK` parts of `apps/compositor/`.

## Critical to repair

1. **`vim`, `top` and `clear` do not work.** The disk the kit generates has no terminfo and no
   vim runtime, and those programs were built before `fork` and the current runtime. Link
   ncurses, procps and vim again (vim with asyncify, it forks for `:!`) and install terminfo.
2. **No threads.** A wasm process is one thread; `clone` of a thread is `ENOSYS`. Python,
   Rust's `std` and any JVM need them (a worker on the process's own shared memory, `futex` on
   atomics). This is the base for the languages on the roadmap (`TODO.md`, item 24).
3. **It is not a security boundary.** What is decrypted in the page can be read by whoever
   controls the browser (devtools, a modified browser). wasm is good for confidentiality against
   the server and the network, not against the device's owner. For classified data the answer is
   the server side (seL4 plus a remote display), not this branch. There is no authentication
   yet, and the desktop auto-logs in the development account `x` (a known password, see `desktop`).
4. **Every rebuild drops the saved disk** (the disk belongs to one build id). Files in `/home`
   are lost when the images change: give the user a disk of their own.
5. **Nothing tests it in CI.** `post-fork.sh` needs the network the first time, and the headless
   checks (`tools/browse.mjs`) are run by hand. A push should build the kit and run a smoke test
   (boot, a pipeline, open each desktop program).
6. **Code shared with the other branches carries `#ifdef __wasm__`** (posix_server's `proc.c`,
   `fbdev.c`, the runtime). They are small and marked, but every merge from `cloud` can touch
   them; the wasm build is the one that tells first. Do not change shared code only here.
7. **The desktop is a second code path.** `webdesk` compiles the compositor's window manager and
   shell and the programs into one process, so a change on `desktop` can break it. Single terminal
   window, no `molcajete` (its isolation is seL4 capabilities; it needs a wasm engine of its own).
8. **`fork` copies the whole memory** and asyncify makes dash 27% bigger. It is fine for a shell;
   it is why a terminal takes a moment to start, and why only dash and `webdesk` have it.
9. **Cost of a frame.** Each changed row goes through the server in 512 KiB pieces; the compositor
   still composes the full frame. Dragging a window reaches the input rate in tests (the log's
   median latency from input to frame was 3 ms on a real session), but 4K would not.
10. **The kit is 21 MB** with a 64 MiB RAM disk (compressible, not yet served compressed by default).

## Rules

- Shared-code changes go on `cloud` first, then are merged up. Only `wasmkit/`, `apps/webdesk/`
  and the `WEBDESK` parts are changed here.
- A change to the page or the runtime: run it in headless Chrome and look at `tools/logs.py`.
- Never record what a user types in the logs (counts only), and keep them out of git.
