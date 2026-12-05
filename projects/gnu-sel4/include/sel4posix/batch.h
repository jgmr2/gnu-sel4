#ifndef _SEL4POSIX_BATCH_H
#define _SEL4POSIX_BATCH_H

#include <stdint.h>
#include <sel4posix/protocol.h>

#define POSIX_BATCH_MAX 128

struct posix_batch_ent {
    int64_t nr;
    int64_t a1, a2, a3, a4, a5, a6;
    int64_t ret;
};

#if defined(__has_include)
#if __has_include(<unistd.h>) && __has_include(<sys/syscall.h>)
#include <sys/syscall.h>
#include <unistd.h>

static inline long sel4_batch_flush(struct posix_batch_ent *ents, int n) {
    return syscall(POSIX_SYS_BATCH, (long)ents, (long)n, 0, 0, 0, 0);
}

/* fstatat(dirfd, name, st, flags) for count names packed NUL-separated: one IPC instead of count.
 * res[i] is 0 or -errno; returns the number done (< 0: not supported, fall back to fstatat) */
struct stat;
static inline long sel4_fstatat_many(int dirfd, const char *names, long count, int flags,
                                     struct stat *st, long *res) {
    return syscall(POSIX_SYS_STATAT_MANY, (long)dirfd, (long)names, count, (long)flags, (long)st, (long)res);
}
#endif
#endif

#endif
