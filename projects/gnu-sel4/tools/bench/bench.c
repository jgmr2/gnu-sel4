/* SPDX-License-Identifier: BSD-2-Clause
 *
 * bench.c: one micro-benchmark, the same source on GNU/seL4 and on Linux (tools/bench/bench.py
 * runs both under the same QEMU: KVM, 1 CPU). Every test runs REPS times; bench.py reports the
 * median and the range. Output, one line per repetition:
 *   BENCH <test> <rep> <ms>
 *
 *   bench <ramdir> <diskdir> [reps] [true]   e.g. bench /ram /tmp 7 /ram/true
 *   (true: the program spawn_20 runs; give both systems the same tiny static one, tools/bench/true.c)
 *
 * What each test measures, so the numbers are read for what they are:
 *   getuid_100k       100k getuid(). On GNU/seL4 it is answered from the read-only vDSO page
 *                     (no IPC); on Linux it is a real system call (Linux has no vDSO for it).
 *   fstat_100k        100k fstat() on an open file: a real round trip on both systems.
 *   batch_100k        GNU/seL4 only: 100k getuid in batches of 128 (POSIX_SYS_BATCH).
 *   pthread_200       200 x pthread_create + pthread_join, one after another.
 *   spawn_20          20 x posix_spawn(<true>) + waitpid, from a parent with 16 MiB dirty.
 *   disk_write_16m    16 MiB in 64 KiB writes + fsync, on <diskdir>.
 *   disk_read_16m     the same file read back right away: served from the cache on both.
 *   mmap_shared_12m   4 x (open, ftruncate 3 MiB, mmap MAP_SHARED, memset all of it, munmap,
 *                     close) on <ramdir> (tmpfs): every byte written, the setup inside the timing.
 *   tcp_sendfile_4m   sendfile() of a 4 MiB tmpfs file over TCP loopback to a forked reader,
 *                     until the reader has it all.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <fcntl.h>
#include <dirent.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<sel4posix/batch.h>)
#include <sel4posix/batch.h>
#define HAVE_BATCH 1
#endif
#endif
#if !defined(HAVE_BATCH) && defined(SEL4_BATCH)  /* the guest's cc has no sel4posix headers */
#define POSIX_SYS_BATCH 1004
#define POSIX_BATCH_MAX 128
struct posix_batch_ent { int64_t nr, a1, a2, a3, a4, a5, a6, ret; };
static inline long sel4_batch_flush(struct posix_batch_ent *e, int n)
{
    return syscall(POSIX_SYS_BATCH, (long)e, (long)n, 0, 0, 0, 0);
}
#define HAVE_BATCH 1
#endif

extern char **environ;
static const char *ramdir = "/ram", *diskdir = "/tmp", *truebin = "/bin/true";

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void path(char *out, size_t n, const char *dir, const char *name)
{
    snprintf(out, n, "%s/%s", dir, name);
}

static double t_getuid(void)
{
    volatile long sink = 0;
    double t0 = now_ms();
    for (int i = 0; i < 100000; i++) sink += getuid();
    return now_ms() - t0;
}

static double t_fstat(void)
{
    char p[256];
    path(p, sizeof p, ramdir, "bench_fstat");
    int fd = open(p, O_CREAT | O_RDWR | O_TRUNC, 0644);
    struct stat st;
    volatile long sink = 0;
    double t0 = now_ms();
    for (int i = 0; i < 100000; i++) { fstat(fd, &st); sink += st.st_size; }
    double t = now_ms() - t0;
    close(fd);
    unlink(p);
    return t;
}

#ifdef HAVE_BATCH
static double t_batch(void)
{
    static struct posix_batch_ent e[POSIX_BATCH_MAX];
    double t0 = now_ms();
    for (int left = 100000; left > 0;) {
        int n = left > POSIX_BATCH_MAX ? POSIX_BATCH_MAX : left;
        for (int i = 0; i < n; i++) { memset(&e[i], 0, sizeof e[i]); e[i].nr = SYS_getuid; }
        long d = sel4_batch_flush(e, n);
        if (d <= 0) return -1;
        left -= (int)d;
    }
    return now_ms() - t0;
}

/* 100k fstat in batches of 16: what a real call costs when calls queue up (docs/roadmap.md) */
static double t_batch_fstat(void)
{
    static struct posix_batch_ent e[16];
    static struct stat st[16];
    char p[256];
    path(p, sizeof p, ramdir, "bench_bfstat");
    int fd = open(p, O_CREAT | O_RDWR | O_TRUNC, 0644);
    double t0 = now_ms();
    for (int b = 0; b < 100000 / 16; b++) {
        for (int i = 0; i < 16; i++) {
            memset(&e[i], 0, sizeof e[i]);
            e[i].nr = SYS_fstat; e[i].a1 = fd; e[i].a2 = (int64_t)(uintptr_t)&st[i];
        }
        if (sel4_batch_flush(e, 16) != 16 || e[15].ret != 0) { close(fd); unlink(p); return -1; }
    }
    double t = now_ms() - t0;
    close(fd);
    unlink(p);
    return t;
}
#endif

/* What ls -l does: read a directory of 2000 files on the disk, then fstatat each one. The files
 * are made once (not timed). many=1: GNU/seL4's POSIX_SYS_STATAT_MANY, one call for them all */
#define LS_FILES 2000
static char ls_names[LS_FILES * 16];
static struct stat ls_st[LS_FILES];
static long ls_res[LS_FILES];
static double t_ls(int many)
{
    char d[256], p[300];
    path(d, sizeof d, diskdir, "bench_ls");
    if (mkdir(d, 0755) == 0)
        for (int i = 0; i < LS_FILES; i++) {
            snprintf(p, sizeof p, "%s/f%04d", d, i);
            int fd = open(p, O_CREAT | O_WRONLY, 0644);
            if (fd < 0) return -1;
            close(fd);
        }
    double t0 = now_ms();
    DIR *dir = opendir(d);
    if (!dir) return -1;
    struct dirent *e;
    int n = 0;
    char *q = ls_names;
    while ((e = readdir(dir)) && n < LS_FILES) {
        if (e->d_name[0] == '.') continue;
        size_t l = strlen(e->d_name) + 1;
        memcpy(q, e->d_name, l);
        q += l;
        n++;
    }
    if (n != LS_FILES) { closedir(dir); return -1; }
    if (many) {
#ifdef HAVE_BATCH
        if (syscall(1005, (long)dirfd(dir), (long)ls_names, (long)n, (long)AT_SYMLINK_NOFOLLOW,
                    (long)ls_st, (long)ls_res) != n) { closedir(dir); return -1; }
#endif
    } else {
        q = ls_names;
        for (int i = 0; i < n; i++, q += strlen(q) + 1)
            if (fstatat(dirfd(dir), q, &ls_st[i], AT_SYMLINK_NOFOLLOW)) { closedir(dir); return -1; }
    }
    closedir(dir);
    return now_ms() - t0;
}

static void *noop(void *a) { return a; }

static double t_pthread(void)
{
    double t0 = now_ms();
    for (int i = 0; i < 200; i++) {
        pthread_t th;
        if (pthread_create(&th, NULL, noop, NULL) != 0) return -1;
        pthread_join(th, NULL);
    }
    return now_ms() - t0;
}

static double t_spawn(void)
{
    size_t sz = 16 << 20;
    volatile char *big = malloc(sz);
    for (size_t i = 0; i < sz; i += 4096) big[i] = 1;
    char *av[] = { (char *)truebin, NULL };
    double t0 = now_ms();
    for (int i = 0; i < 20; i++) {
        pid_t pid;
        int st = 0;
        if (posix_spawn(&pid, truebin, NULL, NULL, av, environ) != 0) { free((void *)big); return -1; }
        waitpid(pid, &st, 0);
    }
    double t = now_ms() - t0;
    free((void *)big);
    return t;
}

static double t_disk(double *read_ms)
{
    char p[256];
    path(p, sizeof p, diskdir, "bench_disk.bin");
    char *buf = malloc(65536);
    memset(buf, 'A', 65536);
    double t0 = now_ms();
    int fd = open(p, O_CREAT | O_RDWR | O_TRUNC, 0644);
    for (int i = 0; i < 256; i++) if (write(fd, buf, 65536) != 65536) { *read_ms = -1; return -1; }
    fsync(fd);
    double w = now_ms() - t0;
    lseek(fd, 0, SEEK_SET);
    ssize_t r, tot = 0;
    t0 = now_ms();
    while ((r = read(fd, buf, 65536)) > 0) tot += r;
    *read_ms = tot == (16 << 20) ? now_ms() - t0 : -1;
    close(fd);
    unlink(p);
    free(buf);
    return w;
}

static double t_mmap(void)
{
    char p[256];
    path(p, sizeof p, ramdir, "bench_mmap.bin");
    size_t sz = 3 << 20;
    double t0 = now_ms();
    for (int k = 0; k < 4; k++) {
        int fd = open(p, O_CREAT | O_RDWR | O_TRUNC, 0644);
        if (fd < 0 || ftruncate(fd, sz) != 0) return -1;
        void *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) return -1;
        memset(m, k + 1, sz);
        munmap(m, sz);
        close(fd);
    }
    double t = now_ms() - t0;
    /* check that the bytes reached the file */
    int fd = open(p, O_RDONLY);
    unsigned char c = 0;
    if (pread(fd, &c, 1, sz - 1) != 1 || c != 4) t = -1;
    close(fd);
    unlink(p);
    return t;
}

static double t_tcp(int port)
{
    char p[256];
    path(p, sizeof p, ramdir, "bench_sf.bin");
    size_t sz = 4 << 20;
    char *buf = malloc(65536);
    memset(buf, 'B', 65536);
    int sfd = open(p, O_CREAT | O_RDWR | O_TRUNC, 0644);
    for (int i = 0; i < 64; i++) write(sfd, buf, 65536);
    int srv = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (bind(srv, (struct sockaddr *)&a, sizeof a) || listen(srv, 1)) return -1;
    int cli = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(cli, (struct sockaddr *)&a, sizeof a)) return -1;
    int acc = accept(srv, NULL, NULL);
    pid_t pid = fork();
    if (pid == 0) {
        close(cli);
        close(srv);
        size_t got = 0;
        ssize_t n;
        while (got < sz && (n = read(acc, buf, 65536)) > 0) got += n;
        _exit(got == sz ? 0 : 1);
    }
    close(acc);
    close(srv);
    off_t off = 0;
    double t0 = now_ms();
    while (off < (off_t)sz) if (sendfile(cli, sfd, &off, sz - off) <= 0) break;
    int st = 0;
    waitpid(pid, &st, 0);
    double t = now_ms() - t0;
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) t = -1;
    close(cli);
    close(sfd);
    unlink(p);
    free(buf);
    return t;
}

/* A real workload: an HTTP/1.1 server process on loopback answering a 1 KiB page, and a client
 * sending requests. conns connections with per_conn requests each: one connection and many
 * requests is keep-alive; many connections with one request each pays accept/close every time */
static const char http_req[] = "GET /index.html HTTP/1.1\r\nHost: bench\r\nConnection: keep-alive\r\n\r\n";
static int io_n(int fd, char *b, size_t n, int wr)
{
    for (size_t g = 0; g < n;) {
        ssize_t k = wr ? write(fd, b + g, n - g) : read(fd, b + g, n - g);
        if (k <= 0) return -1;
        g += k;
    }
    return 0;
}
static double t_http(int port, int conns, int per_conn)
{
    static char resp[2048], req[sizeof http_req];
    int hl = snprintf(resp, sizeof resp, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 1024\r\n\r\n");
    memset(resp + hl, 'x', 1024);
    size_t rlen = hl + 1024, qlen = sizeof http_req - 1;
    int srv = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (bind(srv, (struct sockaddr *)&a, sizeof a) || listen(srv, 64)) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        for (int c = 0; c < conns; c++) {
            int acc = accept(srv, NULL, NULL);
            if (acc < 0) _exit(1);
            setsockopt(acc, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
            for (int i = 0; i < per_conn; i++)
                if (io_n(acc, req, qlen, 0) || io_n(acc, resp, rlen, 1)) _exit(2);
            close(acc);
        }
        _exit(0);
    }
    close(srv);
    static char got[2048];
    double t0 = now_ms();
    int bad = 0;
    for (int c = 0; c < conns && !bad; c++) {
        int cli = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(cli, (struct sockaddr *)&a, sizeof a)) { bad = 1; break; }
        setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
        for (int i = 0; i < per_conn && !bad; i++)
            bad = io_n(cli, (char *)http_req, qlen, 1) || io_n(cli, got, rlen, 0) || got[rlen - 1] != 'x';
        close(cli);
    }
    int st = 0;
    if (bad) kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    double t = now_ms() - t0;
    return bad || !WIFEXITED(st) || WEXITSTATUS(st) ? -1 : t;
}

/* Scaling: n processes at once, each with the same work; on n cores the time should stay what one
 * takes alone. cpu: arithmetic only (no calls); fstat: 20000 system calls each */
static volatile unsigned long par_sink;
static double t_par(int n, int calls)
{
    char p[256];
    path(p, sizeof p, ramdir, "bench_par");
    int fd = open(p, O_CREAT | O_RDWR, 0644);
    double t0 = now_ms();
    for (int i = 0; i < n; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            struct stat st;
            unsigned long x = 88172645463325252UL + i;
            if (calls)
                for (int k = 0; k < 20000; k++) fstat(fd, &st);
            else
                for (long k = 0; k < 60000000; k++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; }
            par_sink = x;
            _exit(0);
        }
        if (pid < 0) return -1;
    }
    int st, bad = 0;
    for (int i = 0; i < n; i++)
        if (wait(&st) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) bad = 1;
    double t = now_ms() - t0;
    close(fd);
    unlink(p);
    return bad ? -1 : t;
}

static void out(const char *name, int rep, double ms)
{
    printf("BENCH %s %d %.3f\n", name, rep, ms);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    if (argc > 1) ramdir = argv[1];
    if (argc > 2) diskdir = argv[2];
    int reps = argc > 3 ? atoi(argv[3]) : 5;
    if (argc > 4) truebin = argv[4];
    int par = argc > 5 ? atoi(argv[5]) : 1;     /* the number of CPUs, for the scaling tests */
    char pc[32], pf[32];
    snprintf(pc, sizeof pc, "par_cpu_x%d", par);
    snprintf(pf, sizeof pf, "par_fstat_x%d", par);
    for (int r = 0; r < reps; r++) {
        double rd;
        out("getuid_100k", r, t_getuid());
        out("fstat_100k", r, t_fstat());
#ifdef HAVE_BATCH
        out("batch_100k", r, t_batch());
        out("batch_fstat_100k", r, t_batch_fstat());
#endif
        out("pthread_200", r, t_pthread());
        out("spawn_20", r, t_spawn());
        out("disk_write_16m", r, t_disk(&rd));
        out("disk_read_16m", r, rd);
        out("mmap_shared_12m", r, t_mmap());
        out("ls_2000", r, t_ls(0));
#ifdef HAVE_BATCH
        out("ls_2000_many", r, t_ls(1));
#endif
        out("tcp_sendfile_4m", r, t_tcp(19100 + r));
        out("http_keepalive_5000", r, t_http(19200 + r, 1, 5000));
        out("http_conns_500", r, t_http(19300 + r, 500, 1));
        out("par_cpu_x1", r, t_par(1, 0));
        out("par_fstat_x1", r, t_par(1, 1));
        if (par > 1) {
            out(pc, r, t_par(par, 0));
            out(pf, r, t_par(par, 1));
        }
    }
    printf("BENCH-END\n");
    return 0;
}
