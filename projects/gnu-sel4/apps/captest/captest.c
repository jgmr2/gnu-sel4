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
#include <sys/wait.h>
#include <sel4posix/cap.h>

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
    return failures ? 1 : 0;
}
