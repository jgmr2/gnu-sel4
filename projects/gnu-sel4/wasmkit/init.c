/*
 * /sbin/init on the browser port (TODO item 24) while there is no fork: the console as the
 * terminal of process 1's session, then a login shell in its place (apps/init.c starts it as a
 * child and runs /etc/rc first). When the shell exits, posix_server starts init again.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <stdlib.h>
#include <unistd.h>

int main(void)
{
    /* When a program that had the console exits, the server hangs the terminal up: its SIGHUP
     * reaches this init that replaces it (TODO item 24). Ignored, by the shell too */
    signal(SIGHUP, SIG_IGN);
    setsid();
    int fd = open("/dev/console", O_RDWR);
    if (fd >= 0) {
        ioctl(fd, TIOCSCTTY, 0);
        for (int i = 0; i < 3; i++) dup2(fd, i);
        if (fd > 2) close(fd);
    }
    /* A display (the page's ?text turns it off): the desktop, as the test user */
    int fb = open("/dev/fb0", O_RDWR);
    unsigned char var[160];
    if (fb >= 0 && ioctl(fb, 0x4600, var) == 0) {
        close(fb);
        setgid(1002);
        setuid(1002);
        setenv("HOME", "/home/x", 1);
        setenv("USER", "x", 1);
        setenv("LOGNAME", "x", 1);
        chdir("/home/x");
        execl("/bin/webdesk", "webdesk", (char *)0);
        perror("init: /bin/webdesk");
    }
    printf("\nGNU/seL4 in WebAssembly: posix_server, fs_ext2 and dash, no emulator (no fork yet:\n"
           "builtins and exec only)\n\n");
    fflush(stdout);
    execl("/bin/sh", "-sh", (char *)0);
    perror("init: /bin/sh");
    return 1;
}
