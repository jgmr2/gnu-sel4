/*
 * posix_server's in-RAM tmpfs for /tmp.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "vfs.h"

#ifndef ENOTEMPTY
#define ENOTEMPTY 39
#endif

static const char *find_slash(const char *s)
{
    while (*s && *s != '/') s++;
    return *s == '/' ? s : NULL;
}

#define NTMP_NODES  256
#define NTMP_PAGES  1024            /* up to 4 MiB per file in /ram */
#define DT_DIR_     4
#define DT_REG_     8
#define DT_LNK_     10

struct tmp_node {
    bool used;
    bool unlinked;
    int parent;                     /* parent node index (-1 for /tmp root) */
    char name[64];
    uint32_t mode, uid, gid;
    uint32_t nlink, open_refs;
    uint64_t size;
    uint64_t mtime_s;
    uint32_t pages[NTMP_PAGES];     /* frame IDs from mem_kframe_alloc() */
    char link[256];
};

static struct tmp_node nodes[NTMP_NODES];

void tmpfs_init(void)
{
    memset(nodes, 0, sizeof nodes);
    nodes[0].used = true;
    nodes[0].parent = -1;
    nodes[0].mode = S_IFDIR | 01777;
    nodes[0].nlink = 2;
    nodes[0].mtime_s = clock_now();
}

static void maybe_free_node(int id)
{
    struct tmp_node *n = &nodes[id];
    if (!n->used || !n->unlinked || n->open_refs > 0) return;
    uint32_t np = (n->size + 4095) / 4096;
    for (uint32_t i = 0; i < np && i < NTMP_PAGES; i++) {
        if (n->pages[i]) { mem_kframe_free(n->pages[i]); n->pages[i] = 0; }
    }
    n->used = false;
}

static int find_child(int dir, const char *name, size_t len)
{
    for (int i = 1; i < NTMP_NODES; i++) {
        if (nodes[i].used && !nodes[i].unlinked && nodes[i].parent == dir &&
            strlen(nodes[i].name) == len && !memcmp(nodes[i].name, name, len))
            return i;
    }
    return -1;
}

static int resolve(const char *abs, bool follow, int *parent_out, const char **base_out)
{
    if (!is_tmpfs(abs)) return -ENOENT;
    const char *p = abs + 4;
    if (*p == '/') p++;
    if (!*p) {
        if (parent_out) *parent_out = -1;
        if (base_out) *base_out = "";
        return 0;
    }
    int cur_id = 0, depth = 0;
    char link_buf[FS_PATH_MAX];
    while (*p) {
        const char *slash = find_slash(p);
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (!len) { p++; continue; }
        if (!S_ISDIR(nodes[cur_id].mode)) return -ENOTDIR;
        if (!cred_may(cur, nodes[cur_id].mode, nodes[cur_id].uid, nodes[cur_id].gid, X_OK))
            return -EACCES;
        int child = find_child(cur_id, p, len);
        if (!slash) {
            if (parent_out) *parent_out = cur_id;
            if (base_out) *base_out = p;
            if (child < 0) return -ENOENT;
            if (follow && S_ISLNK(nodes[child].mode)) {
                if (++depth > 8) return -ELOOP;
                if (nodes[child].link[0] == '/') return -EXDEV;
                memcpy(link_buf, nodes[child].link, strlen(nodes[child].link) + 1);
                p = link_buf;
                continue;
            }
            return child;
        }
        if (child < 0) return -ENOENT;
        if (S_ISLNK(nodes[child].mode)) {
            if (++depth > 8) return -ELOOP;
            if (nodes[child].link[0] == '/') return -EXDEV;
            memcpy(link_buf, nodes[child].link, strlen(nodes[child].link) + 1);
            p = link_buf;
            continue;
        }
        cur_id = child;
        p = slash + 1;
    }
    return cur_id;
}

static int alloc_node(int parent, const char *name, uint32_t mode)
{
    size_t nl = strlen(name);
    if (!nl || nl >= sizeof nodes[0].name) return -ENAMETOOLONG;
    for (int i = 1; i < NTMP_NODES; i++) {
        if (!nodes[i].used) {
            memset(&nodes[i], 0, sizeof nodes[i]);
            nodes[i].used = true;
            nodes[i].parent = parent;
            memcpy(nodes[i].name, name, nl + 1);
            nodes[i].mode = mode;
            nodes[i].uid = cur->euid;
            nodes[i].gid = cur->egid;
            nodes[i].nlink = S_ISDIR(mode) ? 2 : 1;
            nodes[i].mtime_s = clock_now();
            return i;
        }
    }
    return -ENOSPC;
}

long tmpfs_open(const char *abs, uint32_t flags, uint32_t mode, uint32_t *ino_out, bool *is_dir)
{
    int parent = -1;
    const char *base = NULL;
    int id = resolve(abs, !(flags & O_NOFOLLOW), &parent, &base);
    if (id >= 0) {
        if ((flags & O_CREAT) && (flags & O_EXCL)) return -EEXIST;
        if ((flags & O_DIRECTORY) && !S_ISDIR(nodes[id].mode)) return -ENOTDIR;
        if (S_ISLNK(nodes[id].mode)) return -ELOOP;
        if (S_ISDIR(nodes[id].mode) && (flags & O_ACCMODE) != O_RDONLY) return -EISDIR;
        int acc = flags & O_ACCMODE;
        int want = acc == O_RDONLY ? 4 : acc == O_WRONLY ? 2 : 6;
        if (!cred_may(cur, nodes[id].mode, nodes[id].uid, nodes[id].gid, want)) return -EACCES;
        if ((flags & O_TRUNC) && acc != O_RDONLY && S_ISREG(nodes[id].mode))
            tmpfs_truncate(id, 0);
    } else {
        if (id != -ENOENT || !(flags & O_CREAT) || parent < 0) return id;
        if (!cred_may(cur, nodes[parent].mode, nodes[parent].uid, nodes[parent].gid, 2)) return -EACCES;
        id = alloc_node(parent, base, S_IFREG | (mode & 07777 & ~cur->umask));
        if (id < 0) return id;
    }
    nodes[id].open_refs++;
    *ino_out = (uint32_t)id;
    *is_dir = S_ISDIR(nodes[id].mode);
    return 0;
}

void tmpfs_close(uint32_t ino)
{
    if (ino < NTMP_NODES && nodes[ino].used && nodes[ino].open_refs > 0) {
        nodes[ino].open_refs--;
        maybe_free_node((int)ino);
    }
}

uint64_t tmpfs_size(uint32_t ino) { return ino < NTMP_NODES ? nodes[ino].size : 0; }

long tmpfs_truncate(uint32_t ino, uint64_t size)
{
    if (ino >= NTMP_NODES || !nodes[ino].used) return -ENOENT;
    if (size > (uint64_t)NTMP_PAGES * 4096) return -EFBIG;
    struct tmp_node *n = &nodes[ino];
    uint32_t old_np = (n->size + 4095) / 4096;
    uint32_t new_np = (size + 4095) / 4096;
    for (uint32_t i = new_np; i < old_np; i++) {
        if (n->pages[i]) { mem_kframe_free(n->pages[i]); n->pages[i] = 0; }
    }
    if (size < n->size && (size & 0xfff) && n->pages[size >> 12]) {
        uint8_t *pg = (uint8_t *)mem_kframe_ptr(n->pages[size >> 12]);
        memset(pg + (size & 0xfff), 0, 4096 - (size & 0xfff));
    }
    n->size = size;
    n->mtime_s = clock_now();
    return 0;
}

long tmpfs_truncate_path(const char *abs, uint64_t size)
{
    int id = resolve(abs, true, NULL, NULL);
    if (id < 0) return id;
    if (S_ISDIR(nodes[id].mode)) return -EISDIR;
    if (!cred_may(cur, nodes[id].mode, nodes[id].uid, nodes[id].gid, 2)) return -EACCES;
    return tmpfs_truncate((uint32_t)id, size);
}

long tmpfs_read(uint32_t ino, uint64_t off, void *dst, size_t len)
{
    if (ino >= NTMP_NODES || !nodes[ino].used) return -EBADF;
    struct tmp_node *n = &nodes[ino];
    if (off >= n->size) return 0;
    if (len > n->size - off) len = n->size - off;
    size_t done = 0;
    while (done < len) {
        uint32_t pg = (uint32_t)((off + done) >> 12);
        size_t po = (size_t)((off + done) & 0xfff);
        size_t k = 4096 - po < len - done ? 4096 - po : len - done;
        if (n->pages[pg]) memcpy((uint8_t *)dst + done, (uint8_t *)mem_kframe_ptr(n->pages[pg]) + po, k);
        else memset((uint8_t *)dst + done, 0, k);
        done += k;
    }
    return (long)done;
}

long tmpfs_write(uint32_t ino, uint64_t off, const void *src, size_t len)
{
    if (ino >= NTMP_NODES || !nodes[ino].used) return -EBADF;
    if (off + len > (uint64_t)NTMP_PAGES * 4096) return -EFBIG;
    struct tmp_node *n = &nodes[ino];
    size_t done = 0;
    while (done < len) {
        uint32_t pg = (uint32_t)((off + done) >> 12);
        size_t po = (size_t)((off + done) & 0xfff);
        size_t k = 4096 - po < len - done ? 4096 - po : len - done;
        if (!n->pages[pg]) {
            n->pages[pg] = mem_kframe_alloc();
            if (!n->pages[pg]) return done ? (long)done : -ENOMEM;
            memset(mem_kframe_ptr(n->pages[pg]), 0, 4096);
        }
        memcpy((uint8_t *)mem_kframe_ptr(n->pages[pg]) + po, (const uint8_t *)src + done, k);
        done += k;
    }
    if (off + done > n->size) n->size = off + done;
    n->mtime_s = clock_now();
    return (long)done;
}

void tmpfs_stat_ino(uint32_t ino, void *kstat)
{
    struct tmp_node *n = &nodes[ino];
    uint64_t *st = (uint64_t *)kstat;
    memset(st, 0, K_STAT_SIZE);
    st[0] = 0x0102;                             /* st_dev: tmpfs */
    st[1] = 0x100000ULL + ino;                  /* st_ino */
    st[2] = n->nlink;
    ((uint32_t *)kstat)[6] = n->mode;
    ((uint32_t *)kstat)[7] = n->uid;
    ((uint32_t *)kstat)[8] = n->gid;
    st[6] = (int64_t)n->size;
    st[7] = 4096;
    st[8] = (n->size + 511) / 512;
    st[11] = st[13] = n->mtime_s;
}

long tmpfs_stat(const char *abs, bool follow, void *kstat)
{
    int id = resolve(abs, follow, NULL, NULL);
    if (id < 0) return id;
    tmpfs_stat_ino((uint32_t)id, kstat);
    return 0;
}

long tmpfs_lookup(const char *abs, bool follow, uint32_t *mode, uint64_t *size)
{
    int id = resolve(abs, follow, NULL, NULL);
    if (id < 0) return id;
    if (mode) *mode = nodes[id].mode;
    if (size) *size = nodes[id].size;
    return id;
}

long tmpfs_mmap(uint32_t ino, int slot, uintptr_t vaddr, size_t len, uint64_t off, bool write)
{
    if (ino >= NTMP_NODES || !nodes[ino].used || (nodes[ino].mode & S_IFMT) != S_IFREG) return -ENODEV;
    if ((vaddr | off) & 0xfff) return -EINVAL;
    if (vaddr < PROC_MMAP_BASE || vaddr + len > PROC_MMAP_BASE + PROC_MMAP_SIZE) return -ENOMEM;
    struct tmp_node *n = &nodes[ino];
    uint32_t first = (uint32_t)(off / 4096), npages = (uint32_t)((len + 4095) / 4096);
    uint32_t max_pg = (uint32_t)((n->size + 4095) / 4096);
    if (first + npages > max_pg || first + npages > NTMP_PAGES) return -ENXIO;
    mem_free_range(slot, vaddr, (size_t)npages * 4096);
    for (uint32_t i = 0; i < npages; i++) {
        uint32_t pg = first + i;
        if (!n->pages[pg]) {
            n->pages[pg] = mem_kframe_alloc();
            if (!n->pages[pg]) { mem_free_range(slot, vaddr, (size_t)i * 4096); return -ENOMEM; }
        }
        if (!mem_map_kframe(slot, vaddr + (uintptr_t)i * 4096, n->pages[pg], write)) {
            mem_free_range(slot, vaddr, (size_t)i * 4096);
            return -ENOMEM;
        }
    }
    return 0;
}

static size_t put_tmp_dirent(char *dst, size_t room, uint64_t ino, uint64_t next, int type, const char *name)
{
    size_t nl = strlen(name), reclen = (19 + nl + 1 + 7) & ~7UL;
    if (reclen > room) return 0;
    memset(dst, 0, reclen);
    *(uint64_t *)dst = ino;
    *(int64_t *)(dst + 8) = next;
    *(uint16_t *)(dst + 16) = reclen;
    dst[18] = type;
    memcpy(dst + 19, name, nl);
    return reclen;
}

long tmpfs_getdents(uint32_t ino, uint64_t *pos, char *dst, size_t len)
{
    if (ino >= NTMP_NODES || !nodes[ino].used || !S_ISDIR(nodes[ino].mode)) return -ENOTDIR;
    size_t out = 0;
    uint64_t idx = *pos;
    if (idx == 0) {
        size_t r = put_tmp_dirent(dst + out, len - out, 0x100000ULL + ino, 1, DT_DIR_, ".");
        if (!r) return 0;
        out += r; idx = 1;
    }
    if (idx == 1) {
        uint64_t pino = nodes[ino].parent >= 0 ? 0x100000ULL + nodes[ino].parent : 0x100000ULL;
        size_t r = put_tmp_dirent(dst + out, len - out, pino, 2, DT_DIR_, "..");
        if (!r) { *pos = idx; return (long)out; }
        out += r; idx = 2;
    }
    for (int i = (int)(idx - 2) + 1; i < NTMP_NODES; i++) {
        if (!nodes[i].used || nodes[i].unlinked || nodes[i].parent != (int)ino) continue;
        int dt = S_ISDIR(nodes[i].mode) ? DT_DIR_ : S_ISLNK(nodes[i].mode) ? DT_LNK_ : DT_REG_;
        size_t r = put_tmp_dirent(dst + out, len - out, 0x100000ULL + i, (uint64_t)(i + 2), dt, nodes[i].name);
        if (!r) break;
        out += r;
        idx = (uint64_t)(i + 2);
    }
    *pos = idx;
    return (long)out;
}

long tmpfs_mkdir(const char *abs, uint32_t mode)
{
    int parent = -1;
    const char *base = NULL;
    int id = resolve(abs, false, &parent, &base);
    if (id >= 0) return -EEXIST;
    if (id != -ENOENT || parent < 0) return id;
    if (!cred_may(cur, nodes[parent].mode, nodes[parent].uid, nodes[parent].gid, 2)) return -EACCES;
    int nid = alloc_node(parent, base, S_IFDIR | (mode & 07777 & ~cur->umask));
    if (nid < 0) return nid;
    nodes[parent].nlink++;
    return 0;
}

long tmpfs_unlink(const char *abs, bool rmdir)
{
    int parent = -1;
    int id = resolve(abs, false, &parent, NULL);
    if (id < 0) return id;
    if (id == 0) return -EBUSY;
    if (!cred_may(cur, nodes[parent].mode, nodes[parent].uid, nodes[parent].gid, 2)) return -EACCES;
    if (rmdir) {
        if (!S_ISDIR(nodes[id].mode)) return -ENOTDIR;
        for (int i = 1; i < NTMP_NODES; i++)
            if (nodes[i].used && !nodes[i].unlinked && nodes[i].parent == id) return -ENOTEMPTY;
        nodes[parent].nlink--;
    } else if (S_ISDIR(nodes[id].mode)) {
        return -EISDIR;
    }
    nodes[id].unlinked = true;
    nodes[id].nlink = 0;
    maybe_free_node(id);
    return 0;
}

long tmpfs_symlink(const char *target, const char *abs)
{
    int parent = -1;
    const char *base = NULL;
    int id = resolve(abs, false, &parent, &base);
    if (id >= 0) return -EEXIST;
    if (id != -ENOENT || parent < 0) return id;
    if (!cred_may(cur, nodes[parent].mode, nodes[parent].uid, nodes[parent].gid, 2)) return -EACCES;
    size_t tl = strlen(target);
    if (tl >= sizeof nodes[0].link) return -ENAMETOOLONG;
    int nid = alloc_node(parent, base, S_IFLNK | 0777);
    if (nid < 0) return nid;
    memcpy(nodes[nid].link, target, tl + 1);
    nodes[nid].size = tl;
    return 0;
}

long tmpfs_readlink(const char *abs, char *dst, size_t max)
{
    int id = resolve(abs, false, NULL, NULL);
    if (id < 0) return id;
    if (!S_ISLNK(nodes[id].mode)) return -EINVAL;
    size_t n = strlen(nodes[id].link);
    if (n > max) n = max;
    memcpy(dst, nodes[id].link, n);
    return (long)n;
}

long tmpfs_access(const char *abs, int want)
{
    int id = resolve(abs, true, NULL, NULL);
    if (id < 0) return id;
    return cred_may_real(cur, nodes[id].mode, nodes[id].uid, nodes[id].gid, want & 7) ? 0 : -EACCES;
}

long tmpfs_rename(const char *from, const char *to)
{
    int fp = -1, tp = -1;
    const char *tbase = NULL;
    int fid = resolve(from, false, &fp, NULL);
    if (fid < 0) return fid;
    if (fid == 0) return -EBUSY;
    int tid = resolve(to, false, &tp, &tbase);
    if (tid < 0 && (tid != -ENOENT || tp < 0)) return tid;
    if (!cred_may(cur, nodes[fp].mode, nodes[fp].uid, nodes[fp].gid, 2)) return -EACCES;
    if (!cred_may(cur, nodes[tp].mode, nodes[tp].uid, nodes[tp].gid, 2)) return -EACCES;
    size_t nl = strlen(tbase);
    if (!nl || nl >= sizeof nodes[0].name) return -ENAMETOOLONG;
    if (tid >= 0) {
        if (tid == fid) return 0;
        if (S_ISDIR(nodes[tid].mode)) {
            if (!S_ISDIR(nodes[fid].mode)) return -EISDIR;
            for (int i = 1; i < NTMP_NODES; i++)
                if (nodes[i].used && !nodes[i].unlinked && nodes[i].parent == tid) return -ENOTEMPTY;
            nodes[tp].nlink--;
        } else if (S_ISDIR(nodes[fid].mode)) return -ENOTDIR;
        nodes[tid].unlinked = true;
        nodes[tid].nlink = 0;
        maybe_free_node(tid);
    }
    if (S_ISDIR(nodes[fid].mode) && fp != tp) { nodes[fp].nlink--; nodes[tp].nlink++; }
    nodes[fid].parent = tp;
    memcpy(nodes[fid].name, tbase, nl + 1);
    return 0;
}

long tmpfs_chmod_ino(uint32_t ino, uint32_t mode)
{
    if (ino >= NTMP_NODES || !nodes[ino].used) return -ENOENT;
    if (cur->euid != 0 && cur->euid != nodes[ino].uid) return -EPERM;
    nodes[ino].mode = (nodes[ino].mode & S_IFMT) | (mode & 07777);
    return 0;
}

long tmpfs_chmod(const char *abs, uint32_t mode)
{
    int id = resolve(abs, true, NULL, NULL);
    return id < 0 ? id : tmpfs_chmod_ino((uint32_t)id, mode);
}

long tmpfs_chown_ino(uint32_t ino, uint32_t uid, uint32_t gid)
{
    if (ino >= NTMP_NODES || !nodes[ino].used) return -ENOENT;
    if (cur->euid != 0 && cur->euid != nodes[ino].uid) return -EPERM;
    if (uid != (uint32_t)-1) nodes[ino].uid = uid;
    if (gid != (uint32_t)-1) nodes[ino].gid = gid;
    return 0;
}

long tmpfs_chown(const char *abs, bool follow, uint32_t uid, uint32_t gid)
{
    int id = resolve(abs, follow, NULL, NULL);
    return id < 0 ? id : tmpfs_chown_ino((uint32_t)id, uid, gid);
}
