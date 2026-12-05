#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""GNU/seL4 against Linux, the same benchmark (tools/bench/bench.c) under the same QEMU: KVM,
-cpu host, 1 CPU, virtio-blk on an ext2 image with 4 KiB blocks, tmpfs for the RAM tests.

  usage: tools/bench/bench.py [both|sel4|linux] [--reps N] [--json FILE]

  options: --pin CPUS (QEMU on those host CPUs only; default 2, or 0-N for --smp; "none")
           --smp N (N virtual CPUs on both systems; GNU/seL4 needs an smp-* build)
           --disk IMG (GNU/seL4: test on a copy of IMG, e.g. a fresh build's disk)
           BUILD_DIR=... in the environment: which GNU/seL4 build (default build/)

Both programs are built with clang -O2, static. GNU/seL4: with the build's sel4-cc in the
development image (IMAGE, default gnu-sel4-dev:local or gnu-sel4-dev-llvm:local), copied onto
the test disk and run through tools/test.py --script (/tmp is on the ext2 root, /ram is tmpfs).
Linux: Alpine's linux-virt kernel and initramfs (netboot, KERNEL_DIR or downloaded into
.cache/bench-linux), with an extra cpio whose /init mounts an ext2 image at /mnt and tmpfs at
/dev/shm and runs the bench built with Alpine's clang (docker image alpine:3.24).

Prints, per test, the median and the range over N repetitions on each system and the ratio of
medians (>1: GNU/seL4 is faster). Nothing is compared that does not do the same work on both.
"""
import json, os, select, shutil, statistics, subprocess, sys, tempfile, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(os.path.dirname(HERE))
ROOT = os.path.dirname(os.path.dirname(PROJ))
CACHE = os.environ.get("KERNEL_DIR") or os.path.join(ROOT, ".cache", "bench-linux")
NETBOOT = "https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/x86_64/netboot/"
LINUX_VIRT = "linux-virt-6.18.66-r0.apk"           # the kernel and its modules (netboot's initramfs lacks ext4)
LINUX_VIRT_URL = "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/" + LINUX_VIRT
ALPINE = "alpine:3.24"

args = sys.argv[1:]
REPS = int(args[args.index("--reps") + 1]) if "--reps" in args else 7
JSON = args[args.index("--json") + 1] if "--json" in args else None
WHAT = args[0] if args and not args[0].startswith("-") else "both"
SMP = int(args[args.index("--smp") + 1]) if "--smp" in args else 1
PIN = args[args.index("--pin") + 1] if "--pin" in args else ("2" if SMP == 1 else "0-%d" % (SMP - 1))
PIN = None if PIN == "none" else PIN
DISK = os.path.abspath(args[args.index("--disk") + 1]) if "--disk" in args else None
BUILD = os.environ.get("BUILD_DIR") or os.path.join(PROJ, "build")


def dev_image():
    if os.environ.get("IMAGE"): return os.environ["IMAGE"]
    for i in ("gnu-sel4-dev:local", "gnu-sel4-dev-llvm:local"):
        if subprocess.run(["docker", "image", "inspect", i], capture_output=True).returncode == 0: return i
    sys.exit("no development image: ./dev.sh build")


def parse(text):
    res = {}
    for l in text.replace("\r", "\n").splitlines():
        p = l.split()
        if len(p) == 4 and p[0] == "BENCH" and "$" not in l:
            res.setdefault(p[1], []).append(float(p[3]))
    return res


def sel4():
    out = os.path.join(BUILD, "bench-bin")
    os.makedirs(out, exist_ok=True)
    rel = lambda p: "/work/" + os.path.relpath(p, ROOT)
    cc = rel(os.path.join(BUILD, "sysroot", "bin", "sel4-cc"))
    subprocess.run(["docker", "run", "--rm", "-v", ROOT + ":/work", "-w", "/work", dev_image(), "sh", "-c",
                    "%s -O2 %s -o %s && %s -O2 -DSEL4_BATCH %s -o %s -lpthread" %
                    (cc, rel(os.path.join(HERE, "true.c")), rel(os.path.join(out, "true")),
                     cc, rel(os.path.join(HERE, "bench.c")), rel(os.path.join(out, "bench")))], check=True)
    with tempfile.NamedTemporaryFile("w", suffix=".sh", delete=False) as f:
        f.write("touch /tmp/.bench-rw && rm /tmp/.bench-rw || echo BENCH-ERROR tmp-not-writable\n")
        f.write("cp /etc/bench /etc/true /ram/ && chmod 755 /ram/bench /ram/true && /ram/bench /ram /tmp %d /ram/true %d\n" % (REPS, SMP))
    env = dict(os.environ, BUILD_DIR=BUILD,
               TEST_FILES="%s:/etc/bench %s:/etc/true" % (os.path.join(out, "bench"), os.path.join(out, "true")))
    if PIN: env["QEMU_PIN"] = PIN
    if DISK: env["TEST_DISK"] = DISK
    if SMP > 1: env["QEMU_SMP"] = str(SMP)
    try:
        r = subprocess.run([os.path.join(PROJ, "tools", "test.py"), "--script", f.name, "--timeout", "120"],
                           capture_output=True, text=True, env=env)
    finally:
        os.remove(f.name)
    if "BENCH-END" not in r.stdout or "BENCH-ERROR" in r.stdout:
        sys.exit("GNU/seL4 run did not finish:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    return parse(r.stdout)


def fetch(name, url=None):
    os.makedirs(CACHE, exist_ok=True)
    path = os.path.join(CACHE, name)
    if not os.path.exists(path):
        with urllib.request.urlopen(url or NETBOOT + name) as u, open(path + ".part", "wb") as o:
            shutil.copyfileobj(u, o)
        os.rename(path + ".part", path)
    return path


INIT = """#!/usr/bin/busybox sh
/usr/bin/busybox --install -s
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev
modprobe virtio_blk 2>/dev/null; modprobe ext4 2>/dev/null; sleep 1
mkdir -p /mnt /dev/shm; mount -t ext4 /dev/vda /mnt; mount -t tmpfs tmpfs /dev/shm
ip link set lo up
grep -q ' /mnt ' /proc/mounts || echo BENCH-ERROR no-disk
/bench /dev/shm /mnt %d /true %d
poweroff -f
"""


def linux():
    initrd = fetch("initramfs-virt")                # busybox and the init glue
    apk = fetch(LINUX_VIRT, LINUX_VIRT_URL)
    lv = os.path.join(CACHE, "lv")
    if not os.path.isdir(lv):
        os.makedirs(lv)
        subprocess.run(["tar", "xzf", apk, "-C", lv], stderr=subprocess.DEVNULL)   # signature segment warns
    kernel = os.path.join(lv, "boot", "vmlinuz-virt")
    kver = os.listdir(os.path.join(lv, "lib", "modules"))[0]
    work = tempfile.mkdtemp(prefix="bench-linux-")
    try:
        shutil.copy(os.path.join(HERE, "bench.c"), work)
        shutil.copy(os.path.join(HERE, "true.c"), work)
        subprocess.run(["docker", "run", "--rm", "-v", work + ":/w", ALPINE, "sh", "-c",
                        "apk add --no-cache clang gcc musl-dev >/dev/null && cd /w && clang --version | head -1 && "
                        "clang -O2 -static true.c -o true && clang -O2 -static bench.c -o bench -pthread && "
                        "chmod 755 true bench"], check=True)
        root = os.path.join(work, "root")
        os.makedirs(root)
        for b in ("bench", "true"):
            shutil.copy(os.path.join(work, b), root)
        mods = os.path.join(root, "usr", "lib", "modules")
        os.makedirs(mods)
        shutil.copytree(os.path.join(lv, "lib", "modules", kver), os.path.join(mods, kver),
                        symlinks=True, ignore=shutil.ignore_patterns("vmlinuz"))   # kmod reads modules.dep.bin
        with open(os.path.join(root, "init"), "w") as f:
            f.write(INIT % (REPS, SMP))
        os.chmod(os.path.join(root, "init"), 0o755)
        extra = os.path.join(work, "extra.cpio")
        subprocess.run("cd %s && find . | cpio -o -H newc --quiet | gzip -1 > %s" % (root, extra), shell=True, check=True)
        full = os.path.join(work, "initrd")
        with open(full, "wb") as o:
            for p in (initrd, extra):
                with open(p, "rb") as i: shutil.copyfileobj(i, o)
        disk = os.path.join(work, "disk.img")
        with open(disk, "wb") as f: f.truncate(1200 << 20)
        mke2fs = shutil.which("mke2fs") or "/sbin/mke2fs"
        subprocess.run([mke2fs, "-q", "-F", "-t", "ext2", "-b", "4096", disk], check=True)
        q = subprocess.Popen((["taskset", "-c", PIN] if PIN else []) + ["qemu-system-x86_64", "-machine", "q35", "-accel", "kvm", "-cpu", "host", "-smp", str(SMP),
                              "-m", "2G", "-kernel", kernel, "-initrd", full,
                              "-append", "console=ttyS0 rdinit=/init quiet",
                              "-drive", "file=%s,format=raw,if=virtio" % disk,
                              "-display", "none", "-serial", "stdio", "-monitor", "none", "-nic", "none"],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        out, t0 = b"", time.time()
        while time.time() - t0 < 60 and b"BENCH-END" not in out and q.poll() is None:
            if select.select([q.stdout], [], [], 1)[0]: out += os.read(q.stdout.fileno(), 65536)
        q.kill()
        text = out.decode(errors="replace")
        if "BENCH-END" not in text or "BENCH-ERROR" in text:
            sys.exit("Linux run did not finish:\n" + text[-3000:])
        return parse(text)
    finally:
        shutil.rmtree(work, ignore_errors=True)


def preflight():
    """A clean environment, checked in a second, before minutes of measuring"""
    q = subprocess.run(["pgrep", "-x", "qemu-system-x86_64"], capture_output=True, text=True).stdout.split()
    if q:
        sys.exit("preflight: another QEMU is running (pid %s): it takes CPU and holds disk.img" % " ".join(q))
    if WHAT in ("both", "sel4"):
        import struct
        with open(DISK or os.path.join(PROJ, "disk.img"), "rb") as f:
            f.seek((1 << 20) + 1024)                  # partition 1 at 1 MiB, its superblock
            sb = f.read(1024)
        magic, state = struct.unpack_from("<HH", sb, 56)
        if magic != 0xEF53 or state & 2:
            sys.exit("preflight: the disk's file system has errors (state %d): run e2fsck on it first" % state)
        if not state & 1:
            print("preflight: the disk was not cleanly unmounted (the guest checks its copy at boot)", file=sys.stderr)


def main():
    preflight()
    gov = "?"
    try: gov = open("/sys/devices/system/cpu/cpu%s/cpufreq/scaling_governor" % (PIN or "0")).read().strip()
    except OSError: pass
    print("build %s, disk %s, %d CPU(s), QEMU on host CPU %s (governor %s), %d reps" %
          (os.path.relpath(BUILD, PROJ), os.path.relpath(DISK, PROJ) if DISK else "disk.img", SMP, PIN or "any", gov, REPS))
    res = {}
    if WHAT in ("both", "sel4"): res["sel4"] = sel4()
    if WHAT in ("both", "linux"): res["linux"] = linux()
    if JSON:
        with open(JSON, "w") as f: json.dump({"reps": REPS, "results": res}, f, indent=1)
    names = list(dict.fromkeys(k for r in res.values() for k in r))
    cell = lambda v: "%.2f ms (%.2f-%.2f)" % (statistics.median(v), min(v), max(v)) if v else "-"
    print("| test | Linux | GNU/seL4 | Linux/seL4 |")
    print("|---|---:|---:|---:|")
    for n in names:
        l, s = res.get("linux", {}).get(n), res.get("sel4", {}).get(n)
        bad = any(x < 0 for x in (l or []) + (s or []))
        ratio = "%.2fx" % (statistics.median(l) / statistics.median(s)) if l and s and not bad else "-"
        print("| %s | %s | %s | %s%s |" % (n, cell(l), cell(s), ratio, " (error)" if bad else ""))


if __name__ == "__main__":
    main()
