#ifndef _SEL4POSIX_VDSO_H
#define _SEL4POSIX_VDSO_H

#include <stdint.h>

#define POSIX_VDSO_MAGIC 0x5644534f31303031ULL

struct posix_vdso {
    uint64_t magic;
    int32_t pid, ppid, pgid, sid;
    uint32_t uid, euid, suid, gid, egid, sgid;
};

#endif
