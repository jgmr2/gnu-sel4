/*
 * molcajete (mol): daemonless native container engine for GNU/seL4.
 * Aliased as docker / podman for cross-platform CLI consistency.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <sel4posix/cap.h>

#define MOL_IMG_DIR "/var/lib/mol/images"
#define MOL_CTR_DIR "/ram/mol/c"
#define MOL_CID_SEQ "/ram/mol/next_cid"

static int mkdir_p(const char *path, mode_t mode)
{
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, mode) < 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    return (mkdir(tmp, mode) < 0 && errno != EEXIST) ? -1 : 0;
}

static int copy_file(const char *src, const char *dst, mode_t mode)
{
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    int out = open(dst, O_CREAT | O_WRONLY | O_TRUNC, mode);
    if (out < 0) { close(in); return -1; }
    char buf[8192];
    ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0) {
        if (write(out, buf, (size_t)n) != n) { close(in); close(out); return -1; }
    }
    close(in);
    close(out);
    chmod(dst, mode);
    return 0;
}

static int copy_tree(const char *src, const char *dst)
{
    struct stat st;
    if (lstat(src, &st) < 0) return -1;
    if (S_ISDIR(st.st_mode)) {
        if (mkdir_p(dst, 0755) < 0) return -1;
        DIR *d = opendir(src);
        if (!d) return -1;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char sp[256], dp[256];
            snprintf(sp, sizeof sp, "%s/%s", src, de->d_name);
            snprintf(dp, sizeof dp, "%s/%s", dst, de->d_name);
            if (copy_tree(sp, dp) < 0) { closedir(d); return -1; }
        }
        closedir(d);
        return 0;
    }
    if (S_ISLNK(st.st_mode)) {
        char tgt[256];
        ssize_t n = readlink(src, tgt, sizeof tgt - 1);
        if (n < 0) return -1;
        tgt[n] = 0;
        unlink(dst);
        return symlink(tgt, dst);
    }
    return copy_file(src, dst, st.st_mode & 0777);
}

static void rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
                char p[256];
                snprintf(p, sizeof p, "%s/%s", path, de->d_name);
                rm_rf(p);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static uint32_t next_cid(void)
{
    mkdir_p("/ram/mol", 0755);
    uint32_t cid = 1;
    int fd = open(MOL_CID_SEQ, O_RDWR | O_CREAT, 0644);
    if (fd >= 0) {
        char buf[32] = {0};
        if (read(fd, buf, sizeof buf - 1) > 0) {
            uint32_t v = (uint32_t)atoi(buf);
            if (v >= 1) cid = v;
        }
        lseek(fd, 0, SEEK_SET);
        ftruncate(fd, 0);
        int n = snprintf(buf, sizeof buf, "%u\n", cid + 1);
        write(fd, buf, (size_t)n);
        close(fd);
    }
    return cid;
}

static uint64_t parse_bytes(const char *s)
{
    char *end = NULL;
    uint64_t v = strtoull(s, &end, 10);
    if (end && (*end == 'k' || *end == 'K')) v *= 1024ULL;
    else if (end && (*end == 'm' || *end == 'M')) v *= 1024ULL * 1024ULL;
    else if (end && (*end == 'g' || *end == 'G')) v *= 1024ULL * 1024ULL * 1024ULL;
    return v;
}

static int cmd_init(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: mol init <image-name> <binary-or-dir>\n");
        return 1;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "mol init: root privileges required (run with sudo)\n");
        return 1;
    }
    const char *name = argv[1], *src = argv[2];
    struct stat st;
    if (stat(src, &st) < 0) { perror(src); return 1; }
    char idir[256];
    snprintf(idir, sizeof idir, "%s/%s", MOL_IMG_DIR, name);
    rm_rf(idir);
    if (mkdir_p(idir, 0755) < 0) { perror(idir); return 1; }
    if (S_ISDIR(st.st_mode)) {
        if (copy_tree(src, idir) < 0) { fprintf(stderr, "mol init: failed copying %s\n", src); return 1; }
    } else {
        char dst[256];
        snprintf(dst, sizeof dst, "%s/app", idir);
        if (copy_file(src, dst, 0755) < 0) { perror(dst); return 1; }
    }
    printf("image %s ready in %s\n", name, idir);
    return 0;
}

static int cmd_images(void)
{
    DIR *d = opendir(MOL_IMG_DIR);
    printf("%-20s %s\n", "IMAGE", "PATH");
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        printf("%-20s %s/%s\n", de->d_name, MOL_IMG_DIR, de->d_name);
    }
    closedir(d);
    return 0;
}

static int read_meta(const char *cdir, uint32_t *cid, char *host, size_t hsz,
                     int *net, char *img, size_t isz, char *cmd, size_t csz)
{
    char p[256];
    snprintf(p, sizeof p, "%s/meta", cdir);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    *cid = 0; *net = 1; host[0] = 0; img[0] = 0; cmd[0] = 0;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "cid=", 4)) *cid = (uint32_t)atoi(line + 4);
        else if (!strncmp(line, "net=", 4)) *net = atoi(line + 4);
        else if (!strncmp(line, "host=", 5)) snprintf(host, hsz, "%s", line + 5);
        else if (!strncmp(line, "image=", 6)) snprintf(img, isz, "%s", line + 6);
        else if (!strncmp(line, "cmd=", 4)) snprintf(cmd, csz, "%s", line + 4);
    }
    fclose(f);
    return 0;
}

static int cmd_run(int argc, char **argv)
{
    const char *name = NULL, *hostname = NULL, *vol = NULL;
    int detach = 0, rm = 0, net = 1;
    uint64_t mem_limit = 0, pid_limit = 0;
    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        const char *a = argv[i];
        if (!strcmp(a, "-d") || !strcmp(a, "--detach")) { detach = 1; i++; }
        else if (!strcmp(a, "--rm")) { rm = 1; i++; }
        else if (!strcmp(a, "-i") || !strcmp(a, "-t") || !strcmp(a, "-it") || !strcmp(a, "-ti")) { i++; }
        else if (!strcmp(a, "--net=none") || !strcmp(a, "--network=none")) { net = 0; i++; }
        else if (!strcmp(a, "--network") && i + 1 < argc) { if (!strcmp(argv[i + 1], "none")) net = 0; i += 2; }
        else if (!strcmp(a, "--name") && i + 1 < argc) { name = argv[i + 1]; i += 2; }
        else if (!strncmp(a, "--name=", 7)) { name = a + 7; i++; }
        else if (!strcmp(a, "--hostname") && i + 1 < argc) { hostname = argv[i + 1]; i += 2; }
        else if (!strncmp(a, "--hostname=", 11)) { hostname = a + 11; i++; }
        else if ((!strcmp(a, "-m") || !strcmp(a, "--memory")) && i + 1 < argc) { mem_limit = parse_bytes(argv[i + 1]); i += 2; }
        else if (!strncmp(a, "--memory=", 9)) { mem_limit = parse_bytes(a + 9); i++; }
        else if (!strcmp(a, "--pids-limit") && i + 1 < argc) { pid_limit = (uint64_t)atoll(argv[i + 1]); i += 2; }
        else if (!strcmp(a, "-v") && i + 1 < argc) { vol = argv[i + 1]; i += 2; }
        else { fprintf(stderr, "mol run: unknown flag %s\n", a); return 1; }
    }
    if (i >= argc) { fprintf(stderr, "usage: mol run [opts] <image|dir> [cmd...]\n"); return 1; }
    if (geteuid() != 0) { fprintf(stderr, "mol run: root privileges required (run with sudo)\n"); return 1; }
    const char *image = argv[i++];
    uint32_t cid = next_cid();
    char auto_name[64];
    if (!name) { snprintf(auto_name, sizeof auto_name, "mol-%u", cid); name = auto_name; }
    if (!hostname) hostname = name;

    char cdir[256], rdir[256], logp[256], pidp[256], metap[256];
    snprintf(cdir, sizeof cdir, "%s/%s", MOL_CTR_DIR, name);
    snprintf(rdir, sizeof rdir, "%s/rootfs", cdir);
    snprintf(logp, sizeof logp, "%s/log", cdir);
    snprintf(pidp, sizeof pidp, "%s/pid", cdir);
    snprintf(metap, sizeof metap, "%s/meta", cdir);

    struct stat st;
    if (stat(cdir, &st) == 0) { fprintf(stderr, "mol: container %s already exists\n", name); return 1; }
    if (mkdir_p(rdir, 0755) < 0) { perror(rdir); return 1; }

    char src[256];
    if (image[0] == '/') snprintf(src, sizeof src, "%s", image);
    else snprintf(src, sizeof src, "%s/%s", MOL_IMG_DIR, image);
    if (copy_tree(src, rdir) < 0) {
        fprintf(stderr, "mol: image %s not found\n", image);
        rm_rf(cdir);
        return 1;
    }
    if (vol) {
        const char *colon = strchr(vol, ':');
        if (colon && colon[1] == '/') {
            char hs[256], cs[256];
            size_t hl = (size_t)(colon - vol);
            if (hl < sizeof hs) {
                memcpy(hs, vol, hl); hs[hl] = 0;
                snprintf(cs, sizeof cs, "%s%s", rdir, colon + 1);
                copy_tree(hs, cs);
            }
        }
    }

    char *def_argv[] = { "/app", NULL };
    char **cmd_argv = (i < argc) ? &argv[i] : def_argv;
    FILE *mf = fopen(metap, "w");
    if (mf) {
        fprintf(mf, "cid=%u\nnet=%d\nhost=%s\nimage=%s\ncmd=%s\n", cid, net, hostname, image, cmd_argv[0]);
        fclose(mf);
    }

    pid_t pid = fork();
    if (pid < 0) { perror("fork"); rm_rf(cdir); return 1; }
    if (pid == 0) {
        if (detach) {
            int lfd = open(logp, O_CREAT | O_WRONLY | O_TRUNC, 0644);
            if (lfd >= 0) { dup2(lfd, 1); dup2(lfd, 2); close(lfd); }
            int nfd = open("/dev/null", O_RDONLY);
            if (nfd >= 0) { dup2(nfd, 0); close(nfd); }
        }
        if (mem_limit > 0) {
            struct rlimit rl = { mem_limit, mem_limit };
            setrlimit(RLIMIT_AS, &rl);
        }
        if (pid_limit > 0) {
            struct rlimit rl = { pid_limit, pid_limit };
            setrlimit(RLIMIT_NPROC, &rl);
        }
        uint64_t keep = SEL4_CAP_ALL & ~SEL4_CAP_ADMIN;
        if (!net) keep &= ~SEL4_CAP_NET;
        if (sel4_cap_jail(rdir, cid, hostname, keep) < 0) _exit(126);
        execv(cmd_argv[0], cmd_argv);
        perror(cmd_argv[0]);
        _exit(127);
    }

    FILE *pf = fopen(pidp, "w");
    if (pf) { fprintf(pf, "%d\n", (int)pid); fclose(pf); }
    if (detach) {
        printf("%s\n", name);
        return 0;
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (rm) rm_rf(cdir);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static int cmd_ps(void)
{
    DIR *d = opendir(MOL_CTR_DIR);
    printf("%-16s %-5s %-6s %-10s %-14s %s\n", "NAME", "CID", "PID", "STATUS", "IMAGE", "COMMAND");
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char cdir[256], pidp[256], host[64], img[64], cmd[128];
        uint32_t cid = 0; int net = 1, pid = 0;
        snprintf(cdir, sizeof cdir, "%s/%s", MOL_CTR_DIR, de->d_name);
        if (read_meta(cdir, &cid, host, sizeof host, &net, img, sizeof img, cmd, sizeof cmd) < 0) continue;
        snprintf(pidp, sizeof pidp, "%s/pid", cdir);
        FILE *pf = fopen(pidp, "r");
        if (pf) { fscanf(pf, "%d", &pid); fclose(pf); }
        const char *st = (pid > 0 && kill(pid, 0) == 0) ? "running" : "exited";
        printf("%-16s %-5u %-6d %-10s %-14s %s\n", de->d_name, cid, pid, st, img, cmd);
    }
    closedir(d);
    return 0;
}

static int cmd_logs(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: mol logs <name>\n"); return 1; }
    char p[256];
    snprintf(p, sizeof p, "%s/%s/log", MOL_CTR_DIR, argv[1]);
    int fd = open(p, O_RDONLY);
    if (fd < 0) { perror(p); return 1; }
    char buf[4096]; ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) write(1, buf, (size_t)n);
    close(fd);
    return 0;
}

static int cmd_stop(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: mol stop <name>\n"); return 1; }
    char pidp[256];
    snprintf(pidp, sizeof pidp, "%s/%s/pid", MOL_CTR_DIR, argv[1]);
    FILE *pf = fopen(pidp, "r");
    if (!pf) { fprintf(stderr, "mol stop: %s not found\n", argv[1]); return 1; }
    int pid = 0; fscanf(pf, "%d", &pid); fclose(pf);
    if (pid > 0 && kill(pid, 0) == 0) {
        kill(pid, SIGTERM);
        for (int k = 0; k < 20 && kill(pid, 0) == 0; k++) usleep(50000);
        if (kill(pid, 0) == 0) kill(pid, SIGKILL);
        waitpid(pid, NULL, WNOHANG);
    }
    printf("%s\n", argv[1]);
    return 0;
}

static int cmd_rm(int argc, char **argv)
{
    int force = 0, idx = 1;
    if (idx < argc && (!strcmp(argv[idx], "-f") || !strcmp(argv[idx], "--force"))) { force = 1; idx++; }
    if (idx >= argc) { fprintf(stderr, "usage: mol rm [-f] <name>\n"); return 1; }
    char cdir[256], pidp[256];
    snprintf(cdir, sizeof cdir, "%s/%s", MOL_CTR_DIR, argv[idx]);
    snprintf(pidp, sizeof pidp, "%s/pid", cdir);
    FILE *pf = fopen(pidp, "r");
    if (pf) {
        int pid = 0; fscanf(pf, "%d", &pid); fclose(pf);
        if (pid > 0 && kill(pid, 0) == 0) {
            if (!force) { fprintf(stderr, "mol rm: %s is running (use -f)\n", argv[idx]); return 1; }
            kill(pid, SIGKILL);
            waitpid(pid, NULL, WNOHANG);
        }
    }
    rm_rf(cdir);
    printf("%s\n", argv[idx]);
    return 0;
}

static int cmd_exec(int argc, char **argv)
{
    int idx = 1;
    while (idx < argc && argv[idx][0] == '-') {
        if (!strcmp(argv[idx], "-i") || !strcmp(argv[idx], "-t") ||
            !strcmp(argv[idx], "-it") || !strcmp(argv[idx], "-ti")) idx++;
        else { fprintf(stderr, "mol exec: unknown flag %s\n", argv[idx]); return 1; }
    }
    if (idx + 1 >= argc) { fprintf(stderr, "usage: mol exec [-it] <container> <cmd...>\n"); return 1; }
    if (geteuid() != 0) { fprintf(stderr, "mol exec: root privileges required (run with sudo)\n"); return 1; }
    char cdir[256], rdir[256], host[64], img[64], cmd[128];
    uint32_t cid = 0; int net = 1;
    snprintf(cdir, sizeof cdir, "%s/%s", MOL_CTR_DIR, argv[idx]);
    snprintf(rdir, sizeof rdir, "%s/rootfs", cdir);
    if (read_meta(cdir, &cid, host, sizeof host, &net, img, sizeof img, cmd, sizeof cmd) < 0) {
        fprintf(stderr, "mol exec: container '%s' not found (check 'mol ps')\n", argv[idx]);
        return 1;
    }
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 1; }
    if (pid == 0) {
        uint64_t keep = SEL4_CAP_ALL & ~SEL4_CAP_ADMIN;
        if (!net) keep &= ~SEL4_CAP_NET;
        if (sel4_cap_jail(rdir, cid, host, keep) < 0) _exit(126);
        execv(argv[idx + 1], &argv[idx + 1]);
        perror(argv[idx + 1]);
        _exit(127);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static void usage(void)
{
    puts("molcajete (mol) — native daemonless containers on GNU/seL4 (aliases: docker, podman)\n"
         "Commands:\n"
         "  init <image> <bin|dir>   Create scratch image in /var/lib/mol/images\n"
         "  images                   List local images\n"
         "  run [opts] <img|dir>     Run container (--name, --rm, -d, --memory, --pids-limit, --net=none, --hostname, -v)\n"
         "  ps                       List containers\n"
         "  logs <name>              Show detached container logs\n"
         "  exec <name> <cmd...>     Execute command inside container jail\n"
         "  stop <name>              Stop running container\n"
         "  rm [-f] <name>           Remove container");
}

int main(int argc, char **argv)
{
    if (argc < 2 || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h") || !strcmp(argv[1], "help")) {
        usage();
        return 0;
    }
    const char *sub = argv[1];
    if (!strcmp(sub, "init"))   return cmd_init(argc - 1, argv + 1);
    if (!strcmp(sub, "images")) return cmd_images();
    if (!strcmp(sub, "run"))    return cmd_run(argc - 1, argv + 1);
    if (!strcmp(sub, "ps"))     return cmd_ps();
    if (!strcmp(sub, "logs"))   return cmd_logs(argc - 1, argv + 1);
    if (!strcmp(sub, "stop"))   return cmd_stop(argc - 1, argv + 1);
    if (!strcmp(sub, "rm"))     return cmd_rm(argc - 1, argv + 1);
    if (!strcmp(sub, "exec"))   return cmd_exec(argc - 1, argv + 1);
    fprintf(stderr, "mol: unknown command '%s'\n", sub);
    return 1;
}
