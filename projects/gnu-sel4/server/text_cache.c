/*
 * Shared read-only .text / .rodata frame cache for ELF binaries.
 * Avoids re-reading and copying code pages across repeated posix_spawn/exec.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <string.h>
#include "server.h"
#include "vfs.h"

#define TEXT_CACHE_BINS  16
#define TEXT_CACHE_PAGES 512

struct text_bin {
    bool used;
    bool stale;
    uint32_t ino;
    uintptr_t base;
    uint32_t last_use;
    uint32_t frames[TEXT_CACHE_PAGES];
};

static struct text_bin tcache[TEXT_CACHE_BINS];
static uint32_t tcache_tick;

static bool tcache_in_use(uint32_t ino)
{
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state != P_FREE && procs[i].img_ino == ino) return true;
    return false;
}

static struct text_bin *tcache_find(uint32_t ino)
{
    for (int i = 0; i < TEXT_CACHE_BINS; i++)
        if (tcache[i].used && !tcache[i].stale && tcache[i].ino == ino) return &tcache[i];
    return NULL;
}

static struct text_bin *tcache_get(uint32_t ino, uintptr_t base)
{
    struct text_bin *tb = tcache_find(ino);
    if (tb) {
        tb->last_use = ++tcache_tick;
        return tb;
    }
    int victim = -1;
    for (int i = 0; i < TEXT_CACHE_BINS; i++) {
        if (!tcache[i].used) { victim = i; break; }
        if (tcache[i].stale || tcache_in_use(tcache[i].ino)) continue;
        if (victim < 0 || tcache[i].last_use < tcache[victim].last_use) victim = i;
    }
    if (victim < 0) return NULL;
    tb = &tcache[victim];
    if (tb->used) {
        for (int p = 0; p < TEXT_CACHE_PAGES; p++)
            if (tb->frames[p]) mem_kframe_free(tb->frames[p]);
    }
    memset(tb, 0, sizeof(*tb));
    tb->used = true;
    tb->ino = ino;
    tb->base = base;
    tb->last_use = ++tcache_tick;
    return tb;
}

bool text_cache_fault(int slot, uint32_t ino, uintptr_t vaddr, uint64_t file_off, size_t filesz)
{
    if (vaddr < PROC_IMG_BASE) return false;
    struct text_bin *tb = tcache_get(ino, PROC_IMG_BASE);
    if (!tb || vaddr < tb->base) return false;
    uintptr_t pg = (vaddr - tb->base) >> 12;
    if (pg >= TEXT_CACHE_PAGES) return false;
    if (!tb->frames[pg]) {
        uint32_t f = mem_kframe_alloc();
        if (!f) return false;
        uint8_t *dst = (uint8_t *)mem_kframe_ptr(f);
        size_t n = filesz > 4096 ? 4096 : filesz;
        if (n > 0 && vfs_read_file(ino, file_off, dst, n) != (long)n) {
            mem_kframe_free(f);
            return false;
        }
        if (n < 4096) memset(dst + n, 0, 4096 - n);
        tb->frames[pg] = f;
    }
    return mem_map_kframe(slot, vaddr, tb->frames[pg], false);
}

void text_cache_premap(int slot, uint32_t ino, uintptr_t entry_vaddr)
{
    struct text_bin *tb = tcache_find(ino);
    if (!tb) return;
    tb->last_use = ++tcache_tick;
    uintptr_t e0 = (entry_vaddr & ~0xfffUL);
    int mapped = 0;
    for (int d = -2; d < 14 && mapped < 16; d++) {
        uintptr_t v = e0 + (uintptr_t)d * 4096;
        if (v < tb->base) continue;
        uintptr_t pg = (v - tb->base) >> 12;
        if (pg >= TEXT_CACHE_PAGES || !tb->frames[pg]) continue;
        if (!mem_has_page(slot, v) && mem_map_kframe(slot, v, tb->frames[pg], false))
            mapped++;
    }
}

void text_cache_invalidate(uint32_t ino)
{
    struct text_bin *tb = tcache_find(ino);
    if (!tb) return;
    if (tcache_in_use(ino)) {
        tb->stale = true;
        return;
    }
    for (int p = 0; p < TEXT_CACHE_PAGES; p++)
        if (tb->frames[p]) mem_kframe_free(tb->frames[p]);
    tb->used = false;
}
