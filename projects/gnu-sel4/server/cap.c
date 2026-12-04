/*
 * Native capability restriction (Capsicum/unveil) and resource reservations.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define SEL4_SERVER
#include "server.h"
#include "syscall_nr.h"
#include <sel4posix/cap.h>

void cap_init_proc(struct proc *p)
{
    p->cap_rights = SEL4_CAP_ALL;
    p->cap_unveiled = false;
    p->cap_locked = false;
    p->cap_nrules = 0;
    p->mem_reserve_pages = 0;
    p->prio_reserved = false;
    p->cid = 0;
    p->root[0] = 0;
    p->uts_name[0] = 0;
}

void cap_fork(struct proc *dst, const struct proc *src)
{
    dst->cap_rights = src->cap_rights;
    dst->cap_unveiled = src->cap_unveiled;
    dst->cap_locked = src->cap_locked;
    dst->cap_nrules = src->cap_nrules;
    memcpy(dst->cap_rules, src->cap_rules, sizeof dst->cap_rules);
    dst->cid = src->cid;
    memcpy(dst->root, src->root, sizeof dst->root);
    memcpy(dst->uts_name, src->uts_name, sizeof dst->uts_name);
    /* Critical resource reservations stay with the service itself unless re-requested */
    dst->mem_reserve_pages = 0;
    dst->prio_reserved = false;
}

bool cap_handles(long nr)
{
    return nr == POSIX_SYS_CAP;
}

long cap_check_syscall(struct proc *p, long nr, long a1)
{
    uint64_t r = p->cap_rights;
    switch (nr) {
    case __NR_socket:
        /* Allow AF_UNIX (1) unless FS is restricted; require SEL4_CAP_NET for AF_INET/AF_INET6 */
        if (a1 != 1 && !(r & SEL4_CAP_NET)) return -EPERM;
        return 0;
    case __NR_connect: case __NR_bind: case __NR_listen: case __NR_accept: case __NR_accept4:
    case __NR_sendto: case __NR_recvfrom: case __NR_setsockopt: case __NR_getsockopt:
        /* AF_UNIX sockets are still checked by path; network sockets need SEL4_CAP_NET */
        return 0;
    case __NR_fork: case __NR_vfork: case __NR_clone: case POSIX_SYS_VFORK:
        return (r & SEL4_CAP_PROC) ? 0 : -EPERM;
    case __NR_reboot: case __NR_mount: case __NR_umount2:
        return (r & SEL4_CAP_ADMIN) ? 0 : -EPERM;
    default:
        return 0;
    }
}

static bool path_prefix_match(const char *abs, const char *prefix)
{
    size_t n = strlen(prefix);
    if (n == 1 && prefix[0] == '/') return abs[0] == '/';
    if (strncmp(abs, prefix, n) != 0) return false;
    return abs[n] == '\0' || abs[n] == '/';
}

long cap_check_path(struct proc *p, const char *abs, unsigned need)
{
    if (!p) return 0;
    if ((need & SEL4_UNVEIL_R) && !(p->cap_rights & SEL4_CAP_FS_READ)) goto deny;
    if ((need & SEL4_UNVEIL_W) && !(p->cap_rights & SEL4_CAP_FS_WRITE)) goto deny;
    if ((need & SEL4_UNVEIL_X) && !(p->cap_rights & SEL4_CAP_FS_EXEC)) goto deny;
    if (!p->cap_unveiled) return 0;

    /* Longest matching unveil rule wins */
    int best_len = -1;
    uint8_t best_perms = 0;
    for (int i = 0; i < p->cap_nrules; i++) {
        if (path_prefix_match(abs, p->cap_rules[i].path)) {
            int len = (int)strlen(p->cap_rules[i].path);
            if (len > best_len) {
                best_len = len;
                best_perms = p->cap_rules[i].perms;
            }
        }
    }
    if (best_len >= 0 && (best_perms & need) == need) return 0;

deny:
    slog("warn", "cap-denied", abs, "\"pid\":%d,\"need\":%u", p->pid, need);
    return -EACCES;
}

long cap_syscall(long op, long a1, long a2, long a3)
{
    (void)a3;
    switch (op) {
    case CAP_OP_ENTER:
        /* Irreversible: may only drop bits, never add */
        cur->cap_rights &= (uint64_t)a1 & SEL4_CAP_ALL;
        return 0;
    case CAP_OP_UNVEIL: {
        if (cur->cap_locked) return -EPERM;
        const char *raw = (const char *)client_buf;
        if (!raw[0] || raw[0] != '/') return -EINVAL;
        size_t n = strlen(raw);
        if (n >= sizeof cur->cap_rules[0].path) return -ENAMETOOLONG;
        uint8_t perms = (uint8_t)(a2 & (SEL4_UNVEIL_R | SEL4_UNVEIL_W | SEL4_UNVEIL_X));
        for (int i = 0; i < cur->cap_nrules; i++) {
            if (!strcmp(cur->cap_rules[i].path, raw)) {
                cur->cap_rules[i].perms = perms;
                cur->cap_unveiled = true;
                return 0;
            }
        }
        if (cur->cap_nrules >= 16) return -ENOMEM;
        memcpy(cur->cap_rules[cur->cap_nrules].path, raw, n + 1);
        cur->cap_rules[cur->cap_nrules].perms = perms;
        cur->cap_nrules++;
        cur->cap_unveiled = true;
        return 0;
    }
    case CAP_OP_LOCK:
        cur->cap_locked = true;
        return 0;
    case CAP_OP_RESERVE: {
        if (cur->euid != 0 || !(cur->cap_rights & SEL4_CAP_ADMIN)) return -EPERM;
        uint64_t pages = (uint64_t)a1 / 4096;
        uint64_t max_reserve = mem_total() / 4096 / 2;
        if (pages > max_reserve) return -ENOMEM;
        cur->mem_reserve_pages = pages;
        cur->prio_reserved = (a2 != 0);
        proc_apply_nice(cur);
        return 0;
    }
    case CAP_OP_QUERY:
        return (long)cur->cap_rights;
    case CAP_OP_JAIL: {
        if (cur->euid != 0 || !(cur->cap_rights & SEL4_CAP_ADMIN) || cur->cid != 0) return -EPERM;
        const char *root = (const char *)client_buf;
        const char *host = (const char *)(client_buf + POSIX_BUF_PATH2);
        if (!root[0] || root[0] != '/') return -EINVAL;
        size_t rn = strlen(root);
        bool dotdot = false;
        for (size_t i = 0; i + 1 < rn; i++) if (root[i] == '.' && root[i + 1] == '.') dotdot = true;
        if (rn >= sizeof cur->root || dotdot) return -EINVAL;
        if (a2 <= 0) return -EINVAL;
        cur->cid = (uint32_t)a2;
        memcpy(cur->root, root, rn + 1);
        if (rn > 1 && cur->root[rn - 1] == '/') cur->root[rn - 1] = 0;
        memcpy(cur->cwd, cur->root, strlen(cur->root) + 1);
        if (host[0]) {
            size_t hn = strlen(host);
            if (hn >= sizeof cur->uts_name) hn = sizeof cur->uts_name - 1;
            memcpy(cur->uts_name, host, hn);
            cur->uts_name[hn] = 0;
        }
        cur->cap_nrules = 0;
        memcpy(cur->cap_rules[0].path, cur->root, strlen(cur->root) + 1);
        cur->cap_rules[0].perms = SEL4_UNVEIL_R | SEL4_UNVEIL_W | SEL4_UNVEIL_X;
        memcpy(cur->cap_rules[1].path, "/proc", 6);
        cur->cap_rules[1].perms = SEL4_UNVEIL_R;
        memcpy(cur->cap_rules[2].path, "/dev", 5);
        cur->cap_rules[2].perms = SEL4_UNVEIL_R | SEL4_UNVEIL_W;
        cur->cap_nrules = 3;
        cur->cap_unveiled = true;
        cur->cap_locked = true;
        cur->cap_rights &= ((uint64_t)a3 & SEL4_CAP_ALL) & ~SEL4_CAP_ADMIN;
        return 0;
    }
    default:
        return -EINVAL;
    }
}
