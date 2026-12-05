/*
 * GNU/seL4 init (pid 1): runs /etc/rc (services, such as 9pd) and keeps a
 * login prompt (/bin/login) on the console, starting it again when the session
 * ends. Without /bin/login: root's shell from /etc/passwd (or /bin/sh).
 * With a screen (/dev/fb0) and /bin/greeter, the graphical login takes the place of
 * /bin/login; it exits 2 to leave the console to /bin/login once (Ctrl+Alt+F1), and if it
 * keeps failing, init goes back to /bin/login for good.
 * Like getty, each login is a session of its own with the console as its controlling
 * terminal (job control: Ctrl-Z, fg, bg); when it ends, the console is free for the next.
 * posix_server reaps orphaned processes, so no wait is needed here.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static pid_t run(const char *path, char *const argv[], int session)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (session) {                      /* a new session; the console is its terminal */
            setsid();
            int fd = open("/dev/console", O_RDWR);
            if (fd >= 0) {
                for (int i = 0; i < 3; i++) dup2(fd, i);
                if (fd > 2) close(fd);
            }
        }
        execv(path, argv);
        perror(path);
        _exit(127);
    }
    return pid;
}

int main(void)
{
    if (getpid() != 1) {
        fprintf(stderr, "init: must be process 1\n");
        return 1;
    }
    if (access("/etc/rc", R_OK) == 0) {
        char *rc[] = { "sh", "/etc/rc", NULL };
        pid_t pid = run("/bin/sh", rc, 0);
        while (pid > 0 && waitpid(pid, NULL, 0) < 0) ;
    }
    int greeter_fails = 0, text_once = 0;
    for (;;) {
        /* the console: login (it becomes the user and starts its shell); without it, root's
         * shell per /etc/passwd (argv[0] starting with "-" = login shell) */
        static char shell[256], arg0[64];
        char *login[] = { "login", NULL };
        pid_t pid;
        int graphical = !text_once && greeter_fails < 3 && access("/dev/fb0", F_OK) == 0 &&
                        access("/bin/greeter", X_OK) == 0;
        text_once = 0;
        if (graphical) {
            char *greeter[] = { "greeter", NULL };
            pid = run("/bin/greeter", greeter, 1);
        } else if (access("/bin/login", X_OK) == 0) {
            pid = run("/bin/login", login, 1);
        } else {
            struct passwd *pw = getpwuid(0);
            snprintf(shell, sizeof shell, "%s", pw && pw->pw_shell && access(pw->pw_shell, X_OK) == 0 ? pw->pw_shell : "/bin/sh");
            const char *base = strrchr(shell, '/') ? strrchr(shell, '/') + 1 : shell;
            snprintf(arg0, sizeof arg0, "-%s", base);
            char *sh[] = { arg0, NULL };
            pid = run(shell, sh, 1);
        }
        if (pid < 0) { sleep(1); continue; }
        int st;
        while (wait(&st) != pid) ;
        if (graphical) {
            int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            if (code == 2) text_once = 1;
            else greeter_fails = code == 0 ? 0 : greeter_fails + 1;
        }
        sleep(1);                           /* avoid a tight loop if the shell fails */
    }
}
