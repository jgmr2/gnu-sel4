/*
 * files: the file manager's disk side (fsops.c).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef FILES_H
#define FILES_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>

struct entry {
    char name[256];
    int dir;
    off_t size;
    time_t mtime;
    mode_t mode;
};

/* A folder's entries, folders first then by name; the array grows as needed. Count or -errno */
int  dir_read(const char *path, int hidden, struct entry **ents, int *cap);
int  remove_tree(const char *path);                /* a file, or a folder and all inside it */
void fmt_size(char *out, size_t n, off_t size);    /* "1.5 MB" */

#endif
