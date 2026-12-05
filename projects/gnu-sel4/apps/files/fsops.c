/*
 * files: reading folders, removing trees, sizes for people.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include "files.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static int cmp(const void *a, const void *b)
{
    const struct entry *x = a, *y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->name, y->name);
}

int dir_read(const char *path, int hidden, struct entry **ents, int *cap)
{
    DIR *d = opendir(path);
    if (!d) return -errno;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (de->d_name[0] == '.' && !hidden) continue;
        if (n == *cap) {
            int nc = *cap ? *cap * 2 : 128;
            struct entry *g = realloc(*ents, (size_t)nc * sizeof **ents);
            if (!g) break;
            *ents = g;
            *cap = nc;
        }
        struct entry *e = &(*ents)[n++];
        snprintf(e->name, sizeof e->name, "%s", de->d_name);
        struct stat st;
        if (fstatat(dirfd(d), de->d_name, &st, 0) < 0 && fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
            memset(&st, 0, sizeof st);
        e->dir = S_ISDIR(st.st_mode);
        e->size = st.st_size;
        e->mtime = st.st_mtime;
        e->mode = st.st_mode;
    }
    closedir(d);
    qsort(*ents, (size_t)n, sizeof **ents, cmp);
    return n;
}

int remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) return -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) return -1;
        struct dirent *de;
        char sub[PATH_MAX];
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
            if (remove_tree(sub) < 0) { closedir(d); return -1; }
        }
        closedir(d);
        return rmdir(path);
    }
    return unlink(path);
}

void fmt_size(char *out, size_t n, off_t s)
{
    if (s < 1024) snprintf(out, n, "%ld B", (long)s);
    else if (s < 1024 * 1024) snprintf(out, n, "%.1f KB", s / 1024.0);
    else if (s < 1024L * 1024 * 1024) snprintf(out, n, "%.1f MB", s / 1048576.0);
    else snprintf(out, n, "%.1f GB", s / 1073741824.0);
}

