/*
 * posix_server's memory manager: process slots and their pages, on demand,
 * from the memory of its untypeds (<cap_untyped> in meta.py).
 *
 * Slot: TCB, address space (PML4 with an ASID), 128-entry CNode, notification
 * and a scheduling context from the pool Microkit provides. It is created the
 * first time it is used and then reused: the process's page tables stay for
 * the next one.
 *
 * Process page: two capabilities to the same frame, one mapped in the process
 * and the other in the server. The server's one is mapped once, when the frame
 * is created, in a direct map indexed by the frame (DMAP_BASE), and stays there
 * while the frame is recycled: creating or freeing a page costs one mapping
 * operation, not two. Only the buffer shared with the process (and its IPC
 * buffer) is seen through the slot's window (PROC_WIN_BASE), contiguous; those
 * frames stay with the slot. A directory per slot (vaddr < 4 GiB -> 1024 leaves
 * of 1024 entries) records which frame backs each page. Freed frames are kept
 * on a stack and zeroed when reused; new ones already come zeroed.
 *
 * CSpace: new capabilities go into 2^14-entry CNodes that the manager creates
 * and places in its root CNode (entries SRV_FREE_ROOT_SLOT..63). A CNode with
 * 2^r entries at root[n] has guard 58 - r, so the cptr (n << 58) | i names its
 * entry i, and (SRV_ROOT_CNODE_SLOT << 58) | n names the CNode itself.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <microkit.h>
#include <string.h>
#include <sddf/util/printf.h>
#include <sel4/sel4_arch/mapping.h>
#include "server.h"
#include "arch.h"

#define ROOT_CNODE   (((seL4_CPtr)SRV_ROOT_CNODE_SLOT << 58) | SRV_ROOT_CNODE_SLOT)
#define ROOT_REF(n)  (((seL4_CPtr)SRV_ROOT_CNODE_SLOT << 58) | (n))   /* names root[n] */
#define ROOT_DEPTH   58                 /* guard + radix of any root entry */
#define SELF_VSPACE  3                  /* Microkit's PD_VSPACE_CAP_IDX */
#define SELF_TCB     ((seL4_CPtr)SRV_TCB_SLOT << 58)
#define ASID_POOL    ((seL4_CPtr)SRV_ASID_POOL_SLOT << 58)
#define SCHED_POOL(i) (((seL4_CPtr)SRV_SCHED_POOL_SLOT << 58) | (i))

#define BADGE_PPC    (1ULL << 63)       /* protected(): channel = badge & 0xff (server/microkit_main.c) */
#define BADGE_FAULT  (1ULL << 62)       /* libmicrokit's fault(): child = badge & 0xff */

/* ---------------- CSpace ---------------- */

#define CNODE_BITS   14
#define CAP_IDX(c)   ((uint32_t)(((c) >> 58) << CNODE_BITS | ((c) & ((1u << CNODE_BITS) - 1))))
#define CAP_PTR(x)   ((seL4_CPtr)((x) >> CNODE_BITS) << 58 | ((x) & ((1u << CNODE_BITS) - 1)))

static unsigned next_root = SRV_FREE_ROOT_SLOT;
static uint64_t ut_used;                /* bytes taken from the untypeds */
static unsigned cur_root;
static unsigned cur_used = 1u << CNODE_BITS;
static int cur_pool;

/* Creates an object at CSpace entry (n, i), from the first untyped that has room */
static seL4_Error ut_retype(seL4_Word type, seL4_Word bits, seL4_Word node, seL4_Word node_depth, seL4_Word i)
{
    for (; cur_pool < SRV_NPOOLS; cur_pool++) {
        seL4_CPtr pool = (seL4_CPtr)(SRV_POOL_SLOT + cur_pool) << 58;
        seL4_Error e = seL4_Untyped_Retype(pool, type, bits, ROOT_CNODE, node, node_depth, i, 1);
        if (e == seL4_NoError) {
            ut_used += type == seL4_CapTableObject ? 1UL << (bits + seL4_SlotBits)
                     : type == seL4_TCBObject ? 1UL << seL4_TCBBits
                     : type == seL4_NotificationObject ? 1UL << seL4_NotificationBits : 4096;
        }
        if (e != seL4_NotEnoughMemory) return e;
    }
    return seL4_NotEnoughMemory;
}

static bool new_cnode(void)
{
    if (next_root > 62) return false;              /* root[63]: temporary entry */
    unsigned n = next_root;
    if (ut_retype(seL4_CapTableObject, CNODE_BITS, 0, 0, 63)) return false;
    if (seL4_CNode_Mutate(ROOT_CNODE, n, ROOT_DEPTH, ROOT_CNODE, 63, ROOT_DEPTH,
                          seL4_CNode_CapData_new(0, ROOT_DEPTH - CNODE_BITS).words[0]))
        return false;
    next_root++;
    cur_root = n;
    cur_used = 0;
    return true;
}

/* n consecutive entries of the same CNode */
static seL4_CPtr cslots(unsigned n)
{
    if (cur_used + n > 1u << CNODE_BITS && !new_cnode()) return 0;
    seL4_CPtr c = (seL4_CPtr)cur_root << 58 | cur_used;
    cur_used += n;
    return c;
}

static seL4_CPtr make(seL4_Word type, seL4_Word bits)
{
    seL4_CPtr c = cslots(1);
    if (!c || ut_retype(type, bits, c >> 58, ROOT_DEPTH, c & ((1u << CNODE_BITS) - 1))) return 0;
    return c;
}

/* CNode operations on an entry of our CSpace: (root, index, depth) */
#define CN(c)  ROOT_REF((c) >> 58), ((c) & ((1u << CNODE_BITS) - 1)), ROOT_DEPTH

/* ---------------- mapping ---------------- */

/* Maps frame at vaddr in vspace, creating any missing page tables */
static bool map_frame(seL4_CPtr frame, seL4_CPtr vspace, uintptr_t vaddr, seL4_CapRights_t rights)
{
    for (;;) {
        seL4_Error e = arch_page_map(frame, vspace, vaddr, rights);
        if (e == seL4_NoError) return true;
        if (e != seL4_FailedLookup || !arch_add_table(make, vspace, vaddr)) return false;
    }
}

/* The server's own memory, growing on demand (directory leaves). aarch64 with the hypervisor
 * extensions gives user mode 40 bits (1 TiB): everything there stays below it */
#ifdef __aarch64__
#define META_BASE 0x7000000000UL
#else
#define META_BASE 0x8000000000UL
#endif
static uintptr_t meta_top = META_BASE;

static void *meta_page(void)
{
    seL4_CPtr f = make(ARCH_FRAME_OBJECT, 0);
    if (!f || !map_frame(f, SELF_VSPACE, meta_top, seL4_ReadWrite)) return NULL;
    void *p = (void *)meta_top;
    meta_top += 4096;
    return p;
}

/* ---------------- frames ---------------- */

/* The direct map: frame x (an even CSpace index; x + 1 is its server capability) at */
#ifdef __aarch64__
#define DMAP_BASE 0x8000000000UL
#else
#define DMAP_BASE 0x20000000000UL
#endif
static inline uint8_t *dptr(uint32_t x) { return (uint8_t *)(DMAP_BASE + (uintptr_t)(x >> 1) * 4096); }

#define MAX_FRAMES (1u << 18)           /* 1 GiB of 4 KiB frames */
static uint32_t free_frames[MAX_FRAMES];
static const char *frame_why = "frame";   /* why frame_get last failed (for the log) */
static uint32_t nfree;
unsigned long mem_pages_used;

/* A frame: entry x (the process's capability) and x + 1 (the window's).
 * *recycled says whether it has to be zeroed. */
static uint32_t frame_get(bool *recycled)
{
    if (nfree) {
        *recycled = true;
        return free_frames[--nfree];
    }
    *recycled = false;
    if (cur_used & 1) cur_used++;                  /* aligned pairs */
    seL4_CPtr c = cslots(2);
    if (!c) { frame_why = "frame:cslots"; return 0; }
    if (ut_retype(ARCH_FRAME_OBJECT, 0, c >> 58, ROOT_DEPTH, c & ((1u << CNODE_BITS) - 1))) {
        frame_why = "frame:pool";
        return 0;
    }
    if (seL4_CNode_Copy(CN(c + 1), CN(c), seL4_AllRights)) { frame_why = "frame:copy"; return 0; }
    if (!map_frame(c + 1, SELF_VSPACE, (uintptr_t)dptr(CAP_IDX(c)), seL4_ReadWrite)) {
        frame_why = "frame:map";
        return 0;
    }
    return CAP_IDX(c);
}

/* A new frame whose server capability is NOT in the direct map (for the slot's window) */
static uint32_t frame_new_unmapped(void)
{
    if (cur_used & 1) cur_used++;
    seL4_CPtr c = cslots(2);
    if (!c) return 0;
    if (ut_retype(ARCH_FRAME_OBJECT, 0, c >> 58, ROOT_DEPTH, c & ((1u << CNODE_BITS) - 1))) return 0;
    if (seL4_CNode_Copy(CN(c + 1), CN(c), seL4_AllRights)) return 0;
    return CAP_IDX(c);
}

static void frame_put(uint32_t x)
{
    arch_page_unmap(CAP_PTR(x));        /* the server's mapping stays (direct map) */
    free_frames[nfree++] = x;
}

/* ---------------- slots ---------------- */

static struct slot {
    bool made;
    bool bound_to_leader;               /* true if tcb currently uses a leader's vspace/ipcbuf */
    int leader_slot;                    /* -1 = process leader; >= 0 = thread sharing leader's vspace */
    int cached_leader;                  /* -1 = none; >= 0 = last leader whose vspace/ipcbuf is still set */
    seL4_CPtr tcb, vspace, cnode, ntfn, fault_ep;
    uint32_t *dir[1024];                /* vaddr >> 22 -> leaf; leaf[(vaddr >> 12) & 1023] = frame */
    uint32_t npages;                    /* the process's pages (excluding the shared and IPC buffers) */
} slots[PROC_SLOTS];

static uint32_t *free_leaves;           /* list of free leaves (linked through their first word) */

uintptr_t proc_win(int s, uintptr_t vaddr)
{
    return PROC_WIN_BASE + ((uintptr_t)s << PROC_WIN_SHIFT) + vaddr;
}

seL4_CPtr slot_tcb(int s) { return slots[s].tcb; }
void slot_signal(int s) { seL4_Signal(slots[s].ntfn); }
void slot_drain(int s) { seL4_Word b; seL4_Poll(slots[s].ntfn, &b); }
void slot_suspend(int s) { seL4_TCB_Suspend(slots[s].tcb); }
void slot_resume(int s) { seL4_TCB_Resume(slots[s].tcb); }
void slot_halt(int s) { seL4_TCB_Suspend(slots[s].tcb); }

static uint32_t *leaf(struct slot *sl, uintptr_t v, bool create)
{
    uint32_t **d = &sl->dir[v >> 22];
    if (!*d && create) {
        if (free_leaves) {
            *d = free_leaves;
            free_leaves = *(uint32_t **)free_leaves;
            memset(*d, 0, 4096);
        } else {
            *d = meta_page();
        }
    }
    return *d;
}

static bool keep(uintptr_t v) { return v >= PROC_BUF_BASE && v < 0x39000000UL; }

/* ---------------- shared memory (memfd) ----------------
 *
 * A memfd is an object with its own pages (frame x of each one is not mapped
 * in any process: it is the original; the server reaches it through the direct
 * map). Each time a page is mapped into a process, a copy of its capability is
 * made, in a pair of CSpace entries (the second one unused); in the slot's
 * directory the entry holds SHARED | pair, and pair_meta[pair] says which
 * memfd and page it is. */
#define SHARED       0x80000000u
#define SHARED_RO    0x40000000u
#define ENTRY_IDX    0x000fffffu
#define SHM_MAX      128
#define SHM_DIR      64                       /* x 1024 pages: up to 256 MiB per memfd */

static struct shm {
    bool used;
    int refs;                                 /* open file descriptions (vfs.c) */
    uint32_t maps;                            /* pages mapped into processes */
    uint32_t npages;
    uint64_t size;                            /* in bytes, as ftruncate/write left it (<= npages * 4096) */
    uint32_t *dir[SHM_DIR];
} shms[SHM_MAX];

static uint32_t pair_meta[1u << 19];         /* (memfd << 20) | page, per CSpace pair */
static uint32_t free_pairs[4096], nfree_pairs;

static uint32_t *shm_slot(struct shm *m, uint32_t pg, bool create)
{
    uint32_t **d = &m->dir[pg >> 10];
    if (!*d && create) {
        if (free_leaves) {
            *d = free_leaves;
            free_leaves = *(uint32_t **)free_leaves;
            memset(*d, 0, 4096);
        } else {
            *d = meta_page();
        }
    }
    return *d ? &(*d)[pg & 1023] : NULL;
}

/* Copies or clears a memfd page (through the direct map) */
static bool shm_touch(uint32_t x, void *buf, size_t off, size_t len, int op)   /* 0 clear, 1 read, 2 write */
{
    uint8_t *pg = dptr(x);
    if (op == 0) memset(pg, 0, 4096);
    else if (op == 1) memcpy(buf, pg + off, len);
    else memcpy(pg + off, buf, len);
    return true;
}

static void shm_maybe_free(int id)
{
    struct shm *m = &shms[id];
    if (m->refs || m->maps) return;
    for (uint32_t pg = 0; pg < m->npages; pg++) {
        uint32_t *e = shm_slot(m, pg, false);
        if (e && *e) { frame_put(*e); mem_pages_used--; }
    }
    for (int d = 0; d < SHM_DIR; d++)
        if (m->dir[d]) { *(uint32_t **)m->dir[d] = free_leaves; free_leaves = m->dir[d]; m->dir[d] = NULL; }
    m->used = false;
}

long mem_shm_new(void)
{
    for (int i = 0; i < SHM_MAX; i++)
        if (!shms[i].used) {
            memset(&shms[i], 0, sizeof shms[i]);
            shms[i].used = true;
            shms[i].refs = 1;
            return i;
        }
    return -ENFILE;
}

void mem_shm_ref(int id) { shms[id].refs++; }
void mem_shm_unref(int id) { shms[id].refs--; shm_maybe_free(id); }
uint64_t mem_shm_size(int id) { return shms[id].size; }

/* ftruncate: growing creates zeroed pages; shrinking only if nobody has them mapped */
long mem_shm_truncate(int id, uint64_t size)
{
    struct shm *m = &shms[id];
    uint32_t want = (size + 4095) / 4096;
    if (want > SHM_DIR * 1024) return -EFBIG;
    while (m->npages < want) {
        uint32_t *e = shm_slot(m, m->npages, true);
        bool recycled;
        uint32_t x = e ? frame_get(&recycled) : 0;
        if (!x) return -ENOMEM;
        if (recycled && !shm_touch(x, NULL, 0, 0, 0)) { frame_put(x); return -ENOMEM; }
        *e = x;
        mem_pages_used++;
        m->npages++;
    }
    while (m->npages > want && !m->maps) {
        uint32_t *e = shm_slot(m, --m->npages, false);
        if (e && *e) { frame_put(*e); *e = 0; mem_pages_used--; }
    }
    /* the byte size, not the pages' (a heredoc of 10000 bytes read back as 12288 with zeros) */
    m->size = size < (uint64_t)m->npages * 4096 ? size : (uint64_t)m->npages * 4096;
    return 0;
}

/* read/write/pread/pwrite of a memfd */
long mem_shm_rw(int id, uint64_t off, void *buf, size_t len, bool write)
{
    struct shm *m = &shms[id];
    uint64_t size = write ? (uint64_t)m->npages * 4096 : m->size;   /* a write grew it first (vfs.c) */
    if (off >= size) return write ? -ENOSPC : 0;
    if (len > size - off) len = size - off;
    size_t done = 0;
    while (done < len) {
        uint32_t pg = (off + done) / 4096, po = (off + done) % 4096;
        size_t n = 4096 - po < len - done ? 4096 - po : len - done;
        uint32_t *e = shm_slot(m, pg, false);
        if (!e || !*e || !shm_touch(*e, (char *)buf + done, po, n, write ? 2 : 1)) break;
        done += n;
    }
    return done;
}

/* Maps memfd page pg at vaddr of slot s (two copies of its capability) */
static bool shared_map(int s, uintptr_t v, int id, uint32_t pg, bool ro)
{
    struct slot *sl = &slots[s];
    struct shm *m = &shms[id];
    uint32_t *src = shm_slot(m, pg, false);
    uint32_t *l = leaf(sl, v, true);
    if (!src || !*src || !l) return false;
    uint32_t *e = &l[(v >> 12) & 1023];
    if (*e) return false;
    seL4_CPtr c;
    if (nfree_pairs) {
        uint32_t x = free_pairs[--nfree_pairs];
        c = CAP_PTR(x);
    }
    else {
        if (cur_used & 1) cur_used++;
        c = cslots(2);
        if (!c) return false;
    }
    seL4_CPtr master = CAP_PTR(*src);
    if (seL4_CNode_Copy(CN(c), CN(master), seL4_AllRights) ||
        !map_frame(c, sl->vspace, v, ro ? seL4_CanRead : seL4_ReadWrite)) {
        seL4_CNode_Delete(CN(c));
        free_pairs[nfree_pairs++] = CAP_IDX(c);
        return false;
    }
    pair_meta[CAP_IDX(c) >> 1] = (uint32_t)id << 20 | pg;
    *e = SHARED | (ro ? SHARED_RO : 0) | CAP_IDX(c);
    m->maps++;
    return true;
}

static void shared_unmap(uint32_t entry)
{
    uint32_t pair = entry & ENTRY_IDX;
    seL4_CPtr c = CAP_PTR(pair);
    arch_page_unmap(c);
    seL4_CNode_Delete(CN(c));
    if (nfree_pairs < sizeof free_pairs / sizeof *free_pairs) free_pairs[nfree_pairs++] = pair;
    uint32_t meta = pair_meta[pair >> 1];
    if (!(meta & 0x80000000U)) {
        int id = meta >> 20;
        shms[id].maps--;
        shm_maybe_free(id);
    }
}

bool mem_map_kframe(int s, uintptr_t v, uint32_t frame, bool write)
{
    if (slots[s].leader_slot >= 0) s = slots[s].leader_slot;
    struct slot *sl = &slots[s];
    uint32_t *l = leaf(sl, v, true);
    if (!frame || !l) return false;
    uint32_t *e = &l[(v >> 12) & 1023];
    if (*e) return false;
    seL4_CPtr c;
    if (nfree_pairs) {
        uint32_t x = free_pairs[--nfree_pairs];
        c = CAP_PTR(x);
    } else {
        if (cur_used & 1) cur_used++;
        c = cslots(2);
        if (!c) return false;
    }
    seL4_CPtr master = CAP_PTR(frame);
    if (seL4_CNode_Copy(CN(c), CN(master), seL4_AllRights) ||
        !map_frame(c, sl->vspace, v, write ? seL4_ReadWrite : seL4_CanRead)) {
        seL4_CNode_Delete(CN(c));
        if (nfree_pairs < sizeof free_pairs / sizeof *free_pairs) free_pairs[nfree_pairs++] = CAP_IDX(c);
        return false;
    }
    pair_meta[CAP_IDX(c) >> 1] = 0x80000000U | frame;
    *e = SHARED | (write ? 0 : SHARED_RO) | CAP_IDX(c);
    return true;
}

/* mmap(MAP_SHARED) of a memfd: [vaddr, vaddr + len) <- pages from off */
long mem_shm_map(int s, int id, uintptr_t vaddr, size_t len, uint64_t off, bool write)
{
    struct shm *m = &shms[id];
    if ((vaddr | off) & 0xfff) return -EINVAL;
    if (vaddr < PROC_MMAP_BASE || vaddr + len > PROC_MMAP_BASE + PROC_MMAP_SIZE) return -ENOMEM;
    uint32_t first = off / 4096, n = (len + 4095) / 4096;
    if (first + n > m->npages) return -ENXIO;           /* beyond the memfd's size */
    mem_free_range(s, vaddr, (size_t)n * 4096);          /* replaces whatever was there */
    for (uint32_t i = 0; i < n; i++) {
        if (!shared_map(s, vaddr + (uintptr_t)i * 4096, id, first + i, !write)) {
            mem_free_range(s, vaddr, (size_t)i * 4096);
            return -ENOMEM;
        }
    }
    return 0;
}

uint32_t mem_slot_pages(int s) { return slots[s].npages; }

void mem_slot_set_prio(int s, int prio) { seL4_TCB_SetPriority(slots[s].tcb, SELF_TCB, prio); }

uint64_t mem_slot_consumed_us(int s)
{
    seL4_SchedContext_Consumed_t c = seL4_SchedContext_Consumed(SCHED_POOL(s));
    return c.error ? 0 : c.consumed;
}

/* Process page at vaddr (created if it does not exist). zero = clear it if it is recycled. */
/* Why a page could not be had: one log line (budget, capability slots, the pool, mapping) */
static bool page_fail(int s, uintptr_t v, const char *why)
{
    slog("info", "page-denied", why, "\"slot\":%d,\"v\":\"0x%lx\",\"used\":%lu,\"free\":%u,\"mine\":%u",
         s, (unsigned long)v, mem_pages_used, nfree, slots[s].npages);
    return false;
}

static bool page(int s, uintptr_t v, bool zero)
{
    struct slot *sl = &slots[s];
    v &= ~0xfffUL;
    uint32_t *l = leaf(sl, v, true);
    if (!l) return page_fail(s, v, "leaf");
    uint32_t *e = &l[(v >> 12) & 1023];
    if (*e) return true;
    bool recycled = false;
    uint32_t x;
    if (!keep(v) && !proc_page_allowed(s)) return page_fail(s, v, "budget");   /* RLIMIT_AS, its user's */
    if (keep(v)) {                                   /* the shared buffer: through the window */
        x = frame_new_unmapped();
        if (!x || !map_frame(CAP_PTR(x) + 1, SELF_VSPACE, proc_win(s, v), seL4_ReadWrite))
            return page_fail(s, v, "window");
    } else {
        x = frame_get(&recycled);
    }
    if (!x) return page_fail(s, v, frame_why);
    if (!map_frame(CAP_PTR(x), sl->vspace, v, v == PROC_VDSO ? seL4_CanRead : seL4_ReadWrite)) {
        frame_put(x);
        return page_fail(s, v, "map");
    }
    if (recycled && zero) memset(dptr(x), 0, 4096);
    *e = x;
    mem_pages_used++;
    if (!keep(v)) sl->npages++;
    return true;
}

/* The first len bytes of slot s's shared buffer exist (for a call that fills them) */
bool mem_buf_ensure(int s, uintptr_t buf_base, size_t len)
{
    if (len > POSIX_BUF_SIZE) len = POSIX_BUF_SIZE;
    return len <= 0x10000 || mem_ensure(s, buf_base + 0x10000, len - 0x10000);
}

bool mem_ensure(int s, uintptr_t vaddr, size_t len)
{
    for (uintptr_t v = vaddr & ~0xfffUL; v < vaddr + len; v += 4096)
        if (!page(s, v, true)) return false;
    return true;
}

/* Where the server sees byte v of slot s (its page must exist), or NULL */
uint8_t *mem_page_ptr(int s, uintptr_t v)
{
    if (keep(v)) return (uint8_t *)proc_win(s, v);
    uint32_t *l = slots[s].dir[v >> 22];
    uint32_t e = l ? l[(v >> 12) & 1023] : 0;
    if (!e) return NULL;
    if (e & SHARED) {
        uint32_t meta = pair_meta[(e & ENTRY_IDX) >> 1];
        if (meta & 0x80000000U) {
            e = meta & 0x7fffffffU;
        } else {
            uint32_t *src = shm_slot(&shms[meta >> 20], meta & 0xfffff, false);
            if (!src || !*src) return NULL;
            e = *src;
        }
    }
    return dptr(e) + (v & 0xfff);
}

bool mem_has_page(int s, uintptr_t v)
{
    uint32_t *l = slots[s].dir[v >> 22];
    return l && l[(v >> 12) & 1023];
}

/* Copies n bytes into the process at v (the pages are created if missing), or clears them */
bool mem_copy_in(int s, uintptr_t v, const void *src, size_t n)
{
    while (n) {
        size_t k = 4096 - (v & 0xfff) < n ? 4096 - (v & 0xfff) : n;
        if (!page(s, v, true)) return false;
        uint8_t *d = mem_page_ptr(s, v);
        if (!d) return false;
        if (src) { memcpy(d, src, k); src = (const uint8_t *)src + k; }
        else memset(d, 0, k);
        v += k;
        n -= k;
    }
    return true;
}

/* Like mem_copy_in, for a buffer the program named: only into its own regions (not the shared
 * buffer), and not into a read-only shared mapping */
bool mem_copy_user(int s, uintptr_t v, const void *src, size_t n)
{
    static const uintptr_t r[][2] = {
        { PROC_IMG_BASE, PROC_IMG_BASE + PROC_IMG_SIZE }, { PROC_HEAP_BASE, PROC_HEAP_BASE + PROC_HEAP_SIZE },
        { PROC_STACK_BASE, PROC_STACK_BASE + PROC_STACK_SIZE }, { PROC_MMAP_BASE, PROC_MMAP_BASE + PROC_MMAP_SIZE },
    };
    bool in = false;
    for (size_t i = 0; i < sizeof r / sizeof *r; i++)
        if (v >= r[i][0] && n <= r[i][1] - v) in = true;
    if (!in) return false;
    for (uintptr_t p = v & ~0xfffUL; p < v + n; p += 4096) {
        uint32_t *l = slots[s].dir[p >> 22];
        if (l && (l[(p >> 12) & 1023] & SHARED_RO)) return false;
    }
    return mem_copy_in(s, v, src, n);
}

/* Copies n bytes from the program's memory at v (its own regions) to dst; a page it never touched
 * reads as zeros (and is made, as touching it would). dst NULL: only checks and makes the pages,
 * so a copy right after cannot fail */
bool mem_copy_from_user(int s, uintptr_t v, void *dst, size_t n)
{
    static const uintptr_t r[][2] = {
        { PROC_IMG_BASE, PROC_IMG_BASE + PROC_IMG_SIZE }, { PROC_HEAP_BASE, PROC_HEAP_BASE + PROC_HEAP_SIZE },
        { PROC_STACK_BASE, PROC_STACK_BASE + PROC_STACK_SIZE }, { PROC_MMAP_BASE, PROC_MMAP_BASE + PROC_MMAP_SIZE },
    };
    bool in = false;
    for (size_t i = 0; i < sizeof r / sizeof *r; i++)
        if (v >= r[i][0] && n <= r[i][1] - v) in = true;
    if (!in) return false;
    while (n) {
        size_t k = 4096 - (v & 0xfff) < n ? 4096 - (v & 0xfff) : n;
        if (!page(s, v, true)) return false;
        const uint8_t *p = mem_page_ptr(s, v);
        if (!p) return false;
        if (dst) { memcpy(dst, p, k); dst = (uint8_t *)dst + k; }
        v += k;
        n -= k;
    }
    return true;
}

void mem_free_range(int s, uintptr_t vaddr, size_t len)
{
    struct slot *sl = &slots[s];
    uintptr_t end = vaddr + len;
    if (end > 1UL << 32 || end < vaddr) end = 1UL << 32;
    for (uintptr_t v = vaddr & ~0xfffUL; v < end; ) {
        uint32_t *l = sl->dir[v >> 22];
        if (!l) { v = (v | 0x3fffff) + 1; continue; }
        uint32_t *e = &l[(v >> 12) & 1023];
        if (*e && (*e & SHARED)) {
            shared_unmap(*e);
            *e = 0;
        } else if (*e && !keep(v)) {
            frame_put(*e);
            *e = 0;
            mem_pages_used--;
            sl->npages--;
        }
        v += 4096;
    }
}

/* Everything but the shared buffer and the IPC buffer (exit and exec) */
void mem_free_all(int s)
{
    uint64_t t0 = clock_rdtsc();
    struct slot *sl = &slots[s];
    mem_free_range(s, 0, 1UL << 32);
    for (int d = 0; d < 1024; d++) {
        if (!sl->dir[d] || (d >= (PROC_BUF_BASE >> 22) && d < (0x39000000UL >> 22))) continue;
        *(uint32_t **)sl->dir[d] = free_leaves;
        free_leaves = sl->dir[d];
        sl->dir[d] = NULL;
    }
    for (int i = 0; i < PROC_SLOTS; i++)
        if (slots[i].cached_leader == s) slots[i].cached_leader = -1;
    perf_add(&perf_free_all, 1, t0);
}

/* fork: copies every page of slot ps into slot cs */
bool mem_fork(int cs, int ps)
{
    struct slot *p = &slots[ps];
    for (int d = 0; d < 1024; d++) {
        if (!p->dir[d]) continue;
        for (int i = 0; i < 1024; i++) {
            if (!p->dir[d][i]) continue;
            uintptr_t v = (uintptr_t)d << 22 | (uintptr_t)i << 12;
            if (v >= PROC_BUF_BASE && v < 0x39000000UL) continue;
            uint32_t e = p->dir[d][i];
            if (e & SHARED) {                            /* MAP_SHARED: the child sees the same pages */
                uint32_t meta = pair_meta[(e & ENTRY_IDX) >> 1];
                if (meta & 0x80000000U) {
                    if (!mem_map_kframe(cs, v, meta & 0x7fffffffU, !(e & SHARED_RO))) return false;
                    continue;
                }
                if (!shared_map(cs, v, meta >> 20, meta & 0xfffff, e & SHARED_RO)) return false;
                continue;
            }
            uint64_t t0 = clock_rdtsc();
            if (!page(cs, v, false)) return false;
            memcpy(dptr(slots[cs].dir[d][i]), dptr(e), 4096);
            if (v >= PROC_IMG_BASE && v < PROC_IMG_BASE + PROC_IMG_SIZE)   /* the program's code */
                arch_sync_icache(CAP_PTR(slots[cs].dir[d][i]));
            perf_add(&perf_fork_copy, 1, t0);
        }
    }
    return true;
}

/* The page at v of slot s now holds code the server wrote: its instruction cache (ARM; nothing
 * on x86) */
void mem_sync_code(int s, uintptr_t v)
{
    uint32_t *l = slots[s].dir[v >> 22];
    uint32_t e = l ? l[(v >> 12) & 1023] : 0;
    if (e && !(e & SHARED)) arch_sync_icache(CAP_PTR(e));
}

/* Page fault of the process in slot s: if it falls in a region, the page is created */
bool mem_fault(int s, uintptr_t addr)
{
    int ms = slots[s].leader_slot >= 0 ? slots[s].leader_slot : s;
    bool ok = (addr >= PROC_IMG_BASE && addr < PROC_IMG_BASE + PROC_IMG_SIZE) ||
              (addr >= PROC_HEAP_BASE && addr < PROC_HEAP_BASE + PROC_HEAP_SIZE) ||
              (addr >= PROC_STACK_BASE && addr < PROC_STACK_BASE + PROC_STACK_SIZE) ||
              (addr >= PROC_MMAP_BASE && addr < PROC_MMAP_BASE + PROC_MMAP_SIZE) ||
              (addr >= PROC_BUF_BASE && addr < PROC_BUF_BASE + POSIX_BUF_SIZE) ||
              (slots[s].leader_slot >= 0 && addr >= THREAD_BUF_BASE(s) && addr < THREAD_BUF_BASE(s) + POSIX_BUF_SIZE);
    return ok && page(ms, addr, true);
}

/* Creates the slot's objects the first time it is used */
bool slot_make(int s)
{
    struct slot *sl = &slots[s];
    if (sl->made) {
        if (sl->leader_slot >= 0 || sl->bound_to_leader) {
            sl->leader_slot = -1;
            sl->cached_leader = -1;
            sl->bound_to_leader = false;
            uint32_t ipcbuf = sl->dir[PROC_IPCBUF >> 22][(PROC_IPCBUF >> 12) & 1023];
            if (seL4_TCB_SetSpace(sl->tcb, sl->fault_ep, sl->cnode,
                                  seL4_CNode_CapData_new(0, 64 - PROC_CNODE_BITS).words[0], sl->vspace, 0) ||
                seL4_TCB_SetIPCBuffer(sl->tcb, PROC_IPCBUF, CAP_PTR(ipcbuf)))
                return false;
        }
        return true;
    }
    sl->leader_slot = -1;
    sl->cached_leader = -1;
    sl->tcb = make(seL4_TCBObject, 0);
    sl->vspace = make(ARCH_VSPACE_OBJECT, 0);
    sl->cnode = make(seL4_CapTableObject, PROC_CNODE_BITS);
    sl->ntfn = make(seL4_NotificationObject, 0);
    sl->fault_ep = cslots(1);
    if (!sl->tcb || !sl->vspace || !sl->cnode || !sl->ntfn || !sl->fault_ep) return false;
    seL4_CapRights_t call = seL4_CapRights_new(1, 0, 0, 1);       /* grant_reply + write */
    if (arch_asid_assign(ASID_POOL, sl->vspace) ||
        seL4_CNode_Mint(CN(sl->fault_ep), ROOT_CNODE, SRV_EP_SLOT, ROOT_DEPTH, call, BADGE_FAULT | s) ||
        seL4_CNode_Mint(sl->cnode, PROC_EP_CAP, PROC_CNODE_BITS, ROOT_CNODE, SRV_EP_SLOT, ROOT_DEPTH,
                        call, BADGE_PPC | s) ||
        seL4_CNode_Copy(sl->cnode, PROC_NTFN_CAP, PROC_CNODE_BITS, CN(sl->ntfn), seL4_AllRights))
        return false;
    if (!mem_ensure(s, PROC_BUF_BASE, 0x10000) || !mem_ensure(s, PROC_IPCBUF, 4096) ||
        !mem_ensure(s, PROC_VDSO, 4096)) return false;
    uint32_t ipcbuf = sl->dir[PROC_IPCBUF >> 22][(PROC_IPCBUF >> 12) & 1023];
    /* On an SMP kernel the context comes bound to an anchor TCB that put it on core s % cores
     * (microkit/0003): free it for this slot's thread. Without one this does nothing */
#ifndef __wasm__
    seL4_SchedContext_Unbind(SCHED_POOL(s));
#endif
    if (seL4_TCB_SetSpace(sl->tcb, sl->fault_ep, sl->cnode,
                          seL4_CNode_CapData_new(0, 64 - PROC_CNODE_BITS).words[0], sl->vspace, 0) ||
        seL4_TCB_SetIPCBuffer(sl->tcb, PROC_IPCBUF, CAP_PTR(ipcbuf)) ||
        seL4_TCB_SetSchedParams(sl->tcb, SELF_TCB, 0, PROC_PRIO_NORMAL, SCHED_POOL(s), sl->fault_ep))
        return false;
    sl->made = true;
    return true;
}

bool slot_make_thread(int ts, int leader_slot)
{
    struct slot *sl = &slots[ts];
    if (!slot_make(ts)) return false;
    struct slot *ldr = &slots[leader_slot];
    uintptr_t buf = THREAD_BUF_BASE(ts), ipc = THREAD_IPCBUF(ts);
    if (!mem_ensure(leader_slot, buf, 0x10000) || !mem_ensure(leader_slot, ipc, 4096))
        return false;
    uint32_t ipcbuf = ldr->dir[ipc >> 22][(ipc >> 12) & 1023];
    if (seL4_TCB_SetSpace(sl->tcb, sl->fault_ep, sl->cnode,
                          seL4_CNode_CapData_new(0, 64 - PROC_CNODE_BITS).words[0], ldr->vspace, 0) ||
        seL4_TCB_SetIPCBuffer(sl->tcb, ipc, CAP_PTR(ipcbuf)))
        return false;
    sl->leader_slot = leader_slot;
    sl->cached_leader = leader_slot;
    sl->bound_to_leader = true;
    return true;
}

void mem_thread_free(int ts, int leader_slot)
{
    (void)leader_slot;
    struct slot *sl = &slots[ts];
    sl->leader_slot = -1;
}

void *mem_vdso_ptr(int s)
{
    if (s < 0 || s >= PROC_SLOTS || !slots[s].made || !mem_has_page(s, PROC_VDSO)) return NULL;
    return (void *)proc_win(s, PROC_VDSO);
}

/* Process memory: total and free (unused or returned), in bytes */
uint64_t mem_total(void) { return SRV_POOL_BYTES; }
uint64_t mem_free(void) { return SRV_POOL_BYTES - ut_used + (uint64_t)nfree * 4096; }

void mem_init(void)
{
    if (!new_cnode()) tty_puts("[mem] ERROR: could not create the first CNode\n");
}

uint32_t mem_kframe_alloc(void)
{
    bool rec = false;
    uint32_t x = frame_get(&rec);
    if (!x) return 0;
    if (rec) memset(dptr(x), 0, 4096);
    mem_pages_used++;
    return x;
}

void *mem_kframe_ptr(uint32_t frame) { return dptr(frame); }

void mem_kframe_free(uint32_t frame)
{
    if (!frame) return;
    frame_put(frame);
    mem_pages_used--;
}

/* /proc/<pid>/maps: runs of existing pages, by region */
size_t mem_maps_text(int s, const char *exe, char *out, size_t max)
{
    struct slot *sl = &slots[s];
    size_t n = 0;
    uintptr_t start = 0, prev = 0;
    int kind = -1;                          /* 0 image, 1 buffer, 2 heap, 3 stack, 4 mmap, 5 shared */
    for (uintptr_t v = 0; v <= (1UL << 32); v += 4096) {
        int k = -1;
        if (v < (1UL << 32) && sl->dir[v >> 22]) {
            uint32_t e = sl->dir[v >> 22][(v >> 12) & 1023];
            if (e) k = (e & SHARED) ? 5
                     : v >= PROC_IMG_BASE && v < PROC_IMG_BASE + PROC_IMG_SIZE ? 0
                     : keep(v) ? 1
                     : v >= PROC_HEAP_BASE && v < PROC_HEAP_BASE + PROC_HEAP_SIZE ? 2
                     : v >= PROC_STACK_BASE && v < PROC_STACK_BASE + PROC_STACK_SIZE ? 3 : 4;
        } else if (v < (1UL << 32) && !sl->dir[v >> 22]) {
            v = (v | 0x3fffff) + 1 - 4096;  /* no leaf: skip the whole 4 MiB (next turn adds 4 KiB) */
        }
        if (k == kind && v == prev + 4096) { prev = v; continue; }
        if (kind >= 0 && n < max) {
            static const char *const names[] = { "", "[posix-buffer]", "[heap]", "[stack]", "", "/memfd: (deleted)" };
            static const char *const perms[] = { "rwxp", "rw-s", "rw-p", "rw-p", "rw-p", "rw-s" };
            n += sddf_snprintf(out + n, max - n, "%08lx-%08lx %s 00000000 00:00 0                          %s\n",
                               start, prev + 4096, perms[kind], kind == 0 ? exe : names[kind]);
        }
        kind = k;
        start = prev = v;
    }
    return n < max ? n : max;
}
