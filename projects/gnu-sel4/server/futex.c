/*
 * posix_server's futex implementation (private futexes for pthreads).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "server.h"

#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif

#define FUTEX_WAIT        0
#define FUTEX_WAKE        1
#define FUTEX_WAIT_BITSET 9
#define FUTEX_WAKE_BITSET 10
#define FUTEX_OP_MASK     0x7f

#define NFUTEX 128

struct futex_waiter {
    bool used;
    int mem_slot;
    uintptr_t uaddr;
    struct proc *p;
};

static struct futex_waiter waiters[NFUTEX];

void futex_cancel(struct proc *p)
{
    for (int i = 0; i < NFUTEX; i++)
        if (waiters[i].used && waiters[i].p == p)
            waiters[i].used = false;
}

long futex_wake_slot(int mem_slot, uintptr_t uaddr, uint32_t n)
{
    uint32_t woken = 0;
    for (int i = 0; i < NFUTEX && woken < n; i++) {
        if (waiters[i].used && waiters[i].mem_slot == mem_slot && waiters[i].uaddr == uaddr) {
            struct proc *p = waiters[i].p;
            waiters[i].used = false;
            p->futex_woken = true;
            proc_wake(p);
            woken++;
        }
    }
    return woken;
}

long sys_futex(uintptr_t uaddr, int op, uint32_t val, int64_t timeout_ns)
{
    int cmd = op & FUTEX_OP_MASK;
    if (cmd == FUTEX_WAKE || cmd == FUTEX_WAKE_BITSET)
        return futex_wake_slot(cur->mem_slot, uaddr, val);

    if (cmd != FUTEX_WAIT && cmd != FUTEX_WAIT_BITSET)
        return -ENOSYS;

    /* If we were already parked and woke up without futex_wake_slot, it was timeout or signal */
    if (cur->futex_pending) {
        if (cur->futex_woken) {
            cur->futex_pending = false;
            cur->futex_woken = false;
            futex_cancel(cur);
            return 0;
        }
        if (cur->sig_pending) {
            cur->futex_pending = false;
            futex_cancel(cur);
            return -EINTR;
        }
        if (timeout_ns > 0) {
            cur->futex_pending = false;
            futex_cancel(cur);
            return -ETIMEDOUT;
        }
        return POSIX_RETRY;
    }

    uint32_t cur_val = 0;
    if (!mem_copy_from_user(cur->mem_slot, uaddr, &cur_val, sizeof cur_val))
        return -EFAULT;
    if (cur_val != val)
        return -EAGAIN;

    int free_idx = -1;
    for (int i = 0; i < NFUTEX; i++) {
        if (!waiters[i].used) { free_idx = i; break; }
    }
    if (free_idx < 0) return -ENOMEM;

    waiters[free_idx].used = true;
    waiters[free_idx].mem_slot = cur->mem_slot;
    waiters[free_idx].uaddr = uaddr;
    waiters[free_idx].p = cur;
    cur->futex_pending = true;
    cur->futex_woken = false;

    if (timeout_ns > 0)
        timer_wait(cur, (uint64_t)timeout_ns);
    return POSIX_RETRY;
}
