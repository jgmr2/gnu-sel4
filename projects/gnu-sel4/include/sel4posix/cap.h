/*
 * GNU/seL4 native capability restriction (Capsicum/unveil) and resource reservations.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once

#include <stdint.h>
#include <sel4posix/protocol.h>

#define SEL4_CAP_FS_READ   (1ULL << 0)
#define SEL4_CAP_FS_WRITE  (1ULL << 1)
#define SEL4_CAP_FS_EXEC   (1ULL << 2)
#define SEL4_CAP_NET       (1ULL << 3)
#define SEL4_CAP_PROC      (1ULL << 4)
#define SEL4_CAP_ADMIN     (1ULL << 5)
#define SEL4_CAP_ALL       0x3FULL

#define SEL4_UNVEIL_R      1U
#define SEL4_UNVEIL_W      2U
#define SEL4_UNVEIL_X      4U

#define CAP_OP_ENTER       0
#define CAP_OP_UNVEIL      1
#define CAP_OP_LOCK        2
#define CAP_OP_RESERVE     3
#define CAP_OP_QUERY       4
#define CAP_OP_JAIL        5

#ifndef SEL4_SERVER
#include <unistd.h>
static inline long sel4_cap_enter(uint64_t keep_mask) {
    return syscall(POSIX_SYS_CAP, CAP_OP_ENTER, (long)keep_mask, 0, 0);
}
static inline long sel4_cap_unveil(const char *path, unsigned perms) {
    return syscall(POSIX_SYS_CAP, CAP_OP_UNVEIL, (long)path, (long)perms, 0);
}
static inline long sel4_cap_lock(void) {
    return syscall(POSIX_SYS_CAP, CAP_OP_LOCK, 0, 0, 0);
}
static inline long sel4_cap_reserve(uint64_t mem_bytes, int prio_high) {
    return syscall(POSIX_SYS_CAP, CAP_OP_RESERVE, (long)mem_bytes, (long)prio_high, 0);
}
static inline long sel4_cap_query(void) {
    return syscall(POSIX_SYS_CAP, CAP_OP_QUERY, 0, 0, 0);
}
static inline long sel4_cap_jail(const char *root, uint32_t cid, const char *hostname, uint64_t keep_mask) {
    return syscall(POSIX_SYS_CAP, CAP_OP_JAIL, (long)root, (long)cid, (long)hostname, (long)keep_mask);
}
#endif
