# GNU/seL4

[![Test](https://github.com/jgmr2/gnu-sel4/actions/workflows/test.yml/badge.svg?branch=cloud)](https://github.com/jgmr2/gnu-sel4/actions/workflows/test.yml?query=branch%3Acloud)

A Unix-like operating system on the seL4 microkernel. Upstream programs (dash, zsh, GNU
coreutils and tools, vim, curl, dropbear, s6) are built against a port of musl and run natively;
their system calls are served by `posix_server`, an ordinary seL4 component, and the ext2 file
system and the FreeBSD TCP/IP stack are components of their own.

This is the **`cloud`** branch, the server-side base the other branches build on. It has no
Linux VM and no graphical desktop (those are on `desktop`); it boots to a serial console.
Work plan: [`TODO.md`](TODO.md). The latest measurements and what they mean:
[`docs/roadmap.md`](docs/roadmap.md).

## State (December 2026)

- Boots under QEMU+KVM on x86_64; ARM64 builds and passes a smoke test under QEMU.
  `make test` boots the real system and runs 47 tests in about 25 s.
- **One CPU.** The default build uses a single core, and `posix_server` is one thread that serves
  almost every system call of every process. Processes can already run on several cores (an
  experimental build), but their system calls do not scale (table below). For a cloud system this
  is the largest open problem.
- **Slower than Linux on most operations** (table below). A system call that reaches
  `posix_server` is an IPC round trip (8,000–10,000 cycles under KVM, against ~1,700 for a Linux
  system call), and a file operation adds a second one to `fs_ext2`.
- The default build uses seL4's **debug** configuration; `RELEASE=1` and `PROFILE=cloud` use
  release (the numbers below), which is about 10% faster.
- Not ready to be exposed to a network: see [Security](#security).

## Performance against Linux

Same QEMU/KVM virtual machine and the same ext2 disk (4 KiB blocks, a fresh copy per run):
Alpine Linux 6.18.66 (`linux-virt`) against GNU/seL4 with seL4's release kernel. Both programs
are built with clang -O2, static. Median of 7 runs on a laptop (i5-8350U), QEMU pinned to one host
CPU (frequency governor `powersave`: it could not be fixed without root), so differences under
~15% are noise. Reproduce:
`BUILD_DIR=$PWD/build-release tools/bench/bench.py --reps 7 --disk build-release/fresh-disk.img`
after `make RELEASE=1 NATIVE_LLVM=0 'DISK=$(BUILD_DIR)/fresh-disk.img'`.

| Test (1 vCPU) | Linux | GNU/seL4 | GNU/seL4 against Linux |
|---|---:|---:|---|
| `getuid` ×100k | 70.6 ms | 0.78 ms | 91× faster: answered from a read-only shared page, no call |
| `fstat` ×100k | 83.7 ms | 517.6 ms | 6.2× slower |
| `pthread` create + join ×200 | 7.7 ms | 11.3 ms | 1.5× slower |
| `posix_spawn` ×20 | 2.1 ms | 4.7 ms | 2.2× slower |
| Disk write 16 MiB + `fsync` | 8.0 ms | 53.6 ms | 6.7× slower |
| Disk read 16 MiB | 1.7 ms | 5.5 ms | 3.2× slower |
| `MAP_SHARED` on tmpfs, 12 MiB | 10.4 ms | 14.5 ms | 1.4× slower |
| `ls -l` of 2000 files (readdir + `fstatat`) | 4.4 ms | 50.3 ms | 11× slower |
| TCP loopback `sendfile`, 4 MiB | 1.3 ms | 2.8 ms | 2.2× slower |
| HTTP/1.1 on loopback: 5000 requests, one keep-alive connection | 70.4 ms | 195.0 ms | 2.8× slower |
| HTTP/1.1 on loopback: 500 connections, one request each | 29.0 ms | 47.6 ms | 1.6× slower |
| Arithmetic only, one process (no calls) | 108.1 ms | 142.3 ms | 1.3× slower (not explained yet) |

GNU/seL4's batched calls amortize the IPC over many operations. They have no counterpart in
this benchmark on Linux (the comparison there would be `io_uring`), and no unmodified program
uses them yet:

| Test | GNU/seL4 |
|---|---:|
| 100k no-op calls in batches (`POSIX_SYS_BATCH`) | 6.4 ms |
| `fstat` ×100k in batches of 16 | 35.1 ms |
| `ls -l` of 2000 files with one `POSIX_SYS_STATAT_MANY` | 38.2 ms |

**Several cores.** With an `smp-release` kernel and `SMP_CORES=4`, processes run on 4 cores
(`microkit/0003`; experimental, see TODO). Four processes at once, each with the work one
process does alone (`--smp 4`; GNU/seL4 from a single run):

| Test (4 vCPUs) | Linux, 1 process | Linux, 4 | GNU/seL4, 1 process | GNU/seL4, 4 |
|---|---:|---:|---:|---:|
| Arithmetic only | 122.1 ms | 133.1 ms | 134.4 ms | 152.2 ms |
| 20000 `fstat` each | 19.5 ms | 21.6 ms | 115.0 ms | 1566.5 ms |

Computation scales on both. System calls do not on GNU/seL4: every call still goes to the one
`posix_server` thread on core 0, and a call from another core costs ~20 µs under KVM.

## Build and run

The host needs Docker, and QEMU with KVM to run and test (`sudo apt install qemu-system-x86`).

```sh
git clone https://github.com/jgmr2/gnu-sel4 && cd gnu-sel4
./dev.sh build                  # once: the build image, every dependency of deps.lock in /deps
cd projects/gnu-sel4
../../dev.sh make               # build everything into build/ and install it into disk.img
make test                       # boot it in headless QEMU and run the tests (does not touch disk.img)
make run                        # boot it on the serial console (Ctrl-a x quits)
```

- `make run` forwards `127.0.0.1:2223` to the system's ssh server and `127.0.0.1:8090` to its
  port 8080.
- `NATIVE_LLVM=0` leaves out clang + lld for the guest, the longest part of the build (CI uses it).
- `PROFILE=cloud`: release kernel, read-only root, `cloud.img` and `gcp-image.tar.gz`
  (a Compute Engine custom image).
- `PLATFORM=qemu-arm`: the ARM64 build.
- `make test ONLY=ptytest,jobtest`: just those tests.
- A change in the runtime only relinks the ports (`ports/port-lib.sh`; `PORT_FRESH=1` rebuilds
  them). `sel4-cc` compiles through ccache (`.cache/ccache`).

CI ([`.github/workflows/test.yml`](.github/workflows/test.yml)) runs the same build from scratch
on every push, then `make test`, plus the ARM64 build and its smoke test.
`docker-compose.yml` runs the same steps with the image on Docker Hub (`jgmr2/gnu-sel4-dev`),
which is only updated by hand and can lag behind `deps.lock`.

## Security

- A development disk has one account, `user` (uid 1000, in `wheel`, so it can use `sudo`), with
  no password: at its first console login it has to choose one. `root` is locked. dropbear
  refuses empty passwords, and `make run` forwards ports on 127.0.0.1 only. Do not expose a
  development image to a network.
- `PROFILE=cloud` images still ship the same account files. Before any public deployment, SSH
  has to accept keys only, taken from the instance's metadata (`TODO.md`).
- `posix_server` is one large trusted component, and `mol` containers are not a security
  boundary yet (no network or process namespaces).

## Branches

| Branch | What it is | Details |
|---|---|---|
| `main` | The last release tested as a whole (2026-12-02), with the Linux VM and the ARM64 desktop. Behind `cloud`. | [`docs/branch-main.md`](docs/branch-main.md) |
| `cloud` | This branch: posix_server, the runtime, the ports, the build, the tests, the cloud profile, the performance work. Changes to shared code start here. | [`docs/branch-cloud.md`](docs/branch-cloud.md) |
| `desktop` | `cloud` plus the Wayland desktop (compositor, taskbar, files, settings). | `docs/branch-desktop.md` there |
| `wasm` | `desktop` plus wasmkit: the same POSIX layer on Web Workers in a browser page. | `docs/branch-wasm.md` there |

Shared code is changed on `cloud` and merged up (`cloud` → `desktop` → `wasm`). The build
already separates variants with `PROFILE=`; folding the branches into one with profiles would
remove those merges (`TODO.md`).

## Architecture

```
                 ┌─ processes, created on demand: init, s6, zsh, coreutils, sshd...
posix_server ────┤
                 ├─ fs_ext2 ── blk_virt ── blk_driver (virtio-blk) ── disk: ext2
                 ├─ netstack (FreeBSD TCP/IP) ── copier ── net_virt_rx/tx ── eth_driver (virtio-net)
                 └─ serial_virt_rx/tx ── serial_driver: the console    (also timer_driver, timer_ticker)
```

One seL4 system (Microkit 2.3.1; `x86_64_generic`, or `qemu_virt_aarch64` with
`PLATFORM=qemu-arm`), described in `meta.py` and built by `system.mk` / `system-arm.mk`. The
components talk over IPC and sDDF queues, and each only holds the capabilities it was given.

- **POSIX layer.** A port of musl (`musl/port-musl.sh`): every system call goes to
  `__sel4_syscall()` (`runtime/syscall.c`), which handles it locally (memory, TLS, signals, time,
  the read-only vDSO page) or sends it to `posix_server` over IPC.
  Protocol: `include/sel4posix/protocol.h`.
- **Processes.** Each process runs in a slot (thread + address space + CNode) that `posix_server`
  creates from its untyped memory (`server/mem.c`). Pages are created on first touch and returned
  on exit, exec and munmap. `exec` loads static ELF binaries (and `#!` scripts) from ext2, with
  `.text` shared between processes; `fork` copies pages, `vfork` + `exec` does not.
- **Our own Microkit.** A patch to the Microkit tool (`microkit/*.patch`) gives `posix_server`
  what it needs to create processes: untypeds, its root CNode, an ASID pool, scheduling contexts.
- **Files.** `fs_ext2` (our own ext2) on the sDDF block subsystem
  (`include/sel4posix/fs_protocol.h`); tmpfs at `/ram` and `/proc` inside `posix_server`. After an
  unclean shutdown `/` is mounted read-only until `/etc/rc` has run `e2fsck`.
- **Network.** `netstack` is FreeBSD's TCP/IP stack (from F-Stack) as a component of its own;
  programs use ordinary sockets. DHCP (under QEMU: 10.0.2.16) or `netcfg`. Tools: curl (HTTPS with
  mbedTLS), socat, ssh/scp and an ssh server (dropbear).
- **Boot.** `/sbin/init` runs `/etc/rc` and the s6-rc services (sshd among them) and keeps a
  login on the serial console.
- **Containers.** `molcajete` (`/bin/mol`, with `docker` and `podman` aliases): native images in
  per-container jails built on capabilities (`POSIX_SYS_CAP`). No OCI images yet.

## Building programs for GNU/seL4

`build/sysroot/bin/sel4-cc` is the compiler (like `musl-gcc`):
`./configure --host=x86_64-linux-musl CC=.../sel4-cc`. Our own programs: `apps/<name>/*.c` →
`/bin/<name>`. Third-party ports: `ports/<program>/`.

## Layout

| Path | Contents |
|---|---|
| `deps.lock`, `fetch-deps.sh` | Every dependency with its exact version and hash; the script that fetches and checks them |
| `Dockerfile`, `dev.sh` | The build environment (clang/LLVM 18, make, dtc, sdfgen, e2fsprogs) |
| `projects/gnu-sel4/server/` | posix_server: dispatch, processes, memory, VFS, tmpfs, procfs, tty, pipes, sockets, capabilities |
| `projects/gnu-sel4/fs/ext2/` | `fs_ext2` |
| `projects/gnu-sel4/net/` | netstack (FreeBSD TCP/IP via F-Stack, DHCP) |
| `projects/gnu-sel4/runtime/`, `musl/` | The runtime linked into every program, and the musl port |
| `projects/gnu-sel4/apps/` | init, login, passwd, mount, netcfg, `mol`, man, and the test programs |
| `projects/gnu-sel4/ports/` | dash, coreutils, GNU tools, ncurses, zsh, vim, procps, curl, socat, dropbear, sudo, s6, e2fsprogs, libc++, LLVM |
| `projects/gnu-sel4/rootfs/` | The initial contents of the ext2 root |
| `projects/gnu-sel4/libvmm/` | Our patches to libvmm and sDDF |
| `projects/gnu-sel4/tools/` | `sel4-cc`, `make test` (`test.py`), the benchmark (`bench/`), the ring prototype (`ringproto/`), the seL4 kernel recipe |

Check a disk from the host: `../../dev.sh e2fsck -fn "disk.img?offset=1048576"`.

## License

The code written for GNU/seL4 is under the [BSD-2-Clause](LICENSE) license. Everything else is
the work of other projects under their own licenses; [`THIRD_PARTY.md`](THIRD_PARTY.md) credits
them, and the installed system carries their texts in `/usr/share/licenses/`. Some are GPL (GNU
coreutils and tools, e2fsprogs, procps, socat, the seL4 kernel): whoever distributes a built image
has to offer their corresponding source with it. `deps.lock` pins the exact upstream sources, and
our patches are in this repository.
