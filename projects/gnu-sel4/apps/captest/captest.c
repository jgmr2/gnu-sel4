/*
 * Tests native Capsicum-style capabilities, unveil path restrictions, and MCS/RAM reservations.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <signal.h>
#include <string.h>
#include <sel4posix/cap.h>
#include <sel4posix/batch.h>

static int failures;
#define CHECK(cond, what) do { if (cond) printf("  ok   %s\n", what); \
    else { printf("  FAIL %s (errno=%d)\n", what, errno); failures++; } } while (0)

int main(void)
{
    /* 1. Critical service reservation as root */
    CHECK(sel4_cap_reserve(2 * 1024 * 1024, 1) == 0, "reserve 2 MiB + high MCS prio as root");

    /* 2. Fork a sandboxed child to test unveil, capability drop, and inheritance */
    pid_t pid = fork();
    if (pid == 0) {
        if (sel4_cap_unveil("/ram", SEL4_UNVEIL_R | SEL4_UNVEIL_W) != 0) _exit(1);
        if (sel4_cap_lock() != 0) _exit(2);
        if (sel4_cap_unveil("/etc", SEL4_UNVEIL_R) == 0 || errno != EPERM) _exit(3);

        int fd = open("/ram/captest.txt", O_CREAT | O_RDWR | O_TRUNC, 0644);
        if (fd < 0) _exit(4);
        close(fd);

        if (open("/etc/passwd", O_RDONLY) >= 0 || errno != EACCES) _exit(5);

        /* Drop network & admin capabilities irreversibly */
        if (sel4_cap_enter(SEL4_CAP_FS_READ | SEL4_CAP_FS_WRITE | SEL4_CAP_PROC) != 0) _exit(6);
        if (socket(AF_INET, SOCK_STREAM, 0) >= 0 || errno != EPERM) _exit(7);

        /* Re-enabling dropped capabilities must have no effect */
        sel4_cap_enter(SEL4_CAP_ALL);
        if ((uint64_t)sel4_cap_query() & SEL4_CAP_NET) _exit(8);
        if (sel4_cap_reserve(1024 * 1024, 1) == 0 || errno != EPERM) _exit(9);

        /* Grandchild inherits restrictions */
        pid_t gp = fork();
        if (gp == 0) {
            if (open("/etc/passwd", O_RDONLY) >= 0) _exit(10);
            if (socket(AF_INET, SOCK_STREAM, 0) >= 0) _exit(11);
            _exit(0);
        }
        int gst = 0;
        waitpid(gp, &gst, 0);
        _exit(WIFEXITED(gst) ? WEXITSTATUS(gst) : 12);
    }

    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "unveil + cap_lock + cap_enter + inheritance");
    unlink("/ram/captest.txt");

    /* 3. Container jail isolation (root, cid, uts_name) */
    mkdir("/ram/jail1", 0755);
    mkdir("/ram/jail1/etc", 0755);
    int jf = open("/ram/jail1/etc/id", O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (jf >= 0) { write(jf, "box1\n", 5); close(jf); }
    pid_t jpid = fork();
    if (jpid == 0) {
        if (sel4_cap_jail("/ram/jail1", 42, "box1", SEL4_CAP_ALL) != 0) _exit(20);
        char cwd[64];
        if (!getcwd(cwd, sizeof cwd) || strcmp(cwd, "/") != 0) _exit(21);
        struct utsname u;
        if (uname(&u) != 0 || strcmp(u.nodename, "box1") != 0) _exit(22);
        char buf[16] = {0};
        int fd = open("/etc/id", O_RDONLY);
        if (fd < 0 || read(fd, buf, 4) != 4 || strcmp(buf, "box1") != 0) _exit(23);
        close(fd);
        if (open("/../../etc/passwd", O_RDONLY) >= 0) _exit(24);
        if (kill(1, 0) == 0 || errno != ESRCH) _exit(25);
        struct stat stp;
        if (stat("/proc/1", &stp) == 0) _exit(26);
        if (sel4_cap_jail("/", 0, "host", SEL4_CAP_ALL) == 0) _exit(27);
        _exit(0);
    }
    int jst = 0;
    waitpid(jpid, &jst, 0);
    CHECK(WIFEXITED(jst) && WEXITSTATUS(jst) == 0, "cap_jail (root + cid + uts_name + no escape)");
    unlink("/ram/jail1/etc/id");
    rmdir("/ram/jail1/etc");
    rmdir("/ram/jail1");

    /* 4. Syscall batching ring (POSIX_SYS_BATCH) */
    struct posix_batch_ent b[4] = {
        { .nr = SYS_getpid },
        { .nr = SYS_getuid },
        { .nr = SYS_geteuid },
        { .nr = SYS_getgid },
    };
    long bd = sel4_batch_flush(b, 4);
    CHECK(bd == 4 && b[0].ret == getpid() && b[1].ret == getuid() &&
          b[2].ret == geteuid() && b[3].ret == getgid(), "batch_flush (4 cred/proc syscalls)");
    struct posix_batch_ent b_blk[2] = {
        { .nr = SYS_getpid },
        { .nr = SYS_nanosleep, .a1 = 1000000 },
    };
    long bd2 = sel4_batch_flush(b_blk, 2);
    CHECK(bd2 == 1 && b_blk[0].ret == getpid(), "batch_flush stops before blocking syscall");
    CHECK(sel4_batch_flush(b, 0) == 0 && sel4_batch_flush(b, POSIX_BATCH_MAX + 1) < 0,
          "batch_flush bounds check");

    return failures ? 1 : 0;
}
