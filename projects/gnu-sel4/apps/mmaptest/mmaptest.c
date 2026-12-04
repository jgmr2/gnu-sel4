/*
 * mmaptest: verifies MAP_PRIVATE file mmap (ext2 + tmpfs) and /tmp (tmpfs in RAM).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL: %s (errno=%d)\n", msg, errno); return 1; } } while (0)

int main(void)
{
    /* 1. tmpfs (/ram): create, write, read, pread, truncate */
    int fd = open("/ram/mmap_test.dat", O_CREAT | O_RDWR | O_TRUNC, 0644);
    CHECK(fd >= 0, "open /ram/mmap_test.dat");
    char page1[4096];
    memset(page1, 'A', sizeof page1);
    memcpy(page1, "HELLO_PAGE0", 11);
    CHECK(write(fd, page1, sizeof page1) == sizeof page1, "write page 0");
    CHECK(write(fd, "SECOND_PAGE!", 12) == 12, "write page 1");

    struct stat st;
    CHECK(fstat(fd, &st) == 0 && st.st_size == 4096 + 12, "fstat tmpfs size");

    /* 2. mmap(MAP_PRIVATE, PROT_READ) at offset 0 and offset 4096 */
    char *m0 = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    CHECK(m0 != MAP_FAILED, "mmap tmpfs offset 0");
    CHECK(memcmp(m0, "HELLO_PAGE0", 11) == 0, "mmap content page 0");
    CHECK(memcmp(m0 + 4096, "SECOND_PAGE!", 12) == 0, "mmap content page 1");
    CHECK(m0[4096 + 12] == 0 && m0[8191] == 0, "mmap zero tail");

    /* 3. MAP_PRIVATE write must not modify underlying file */
    memcpy(m0, "MODIFIED_!!", 11);
    char check_buf[16] = {0};
    CHECK(pread(fd, check_buf, 11, 0) == 11 && memcmp(check_buf, "HELLO_PAGE0", 11) == 0,
          "MAP_PRIVATE write isolated from file");
    CHECK(munmap(m0, 8192) == 0, "munmap");

    char *m1 = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 4096);
    CHECK(m1 != MAP_FAILED && memcmp(m1, "SECOND_PAGE!", 12) == 0, "mmap offset 4096");
    CHECK(munmap(m1, 4096) == 0, "munmap offset 4096");

    CHECK(ftruncate(fd, 100) == 0 && fstat(fd, &st) == 0 && st.st_size == 100, "ftruncate");
    close(fd);

    /* 4. tmpfs (/ram): mkdir, rename, readdir, symlink, unlink, rmdir */
    CHECK(mkdir("/ram/sub", 0755) == 0, "mkdir /ram/sub");
    CHECK(rename("/ram/mmap_test.dat", "/ram/sub/moved.dat") == 0, "rename in tmpfs");
    CHECK(symlink("moved.dat", "/ram/sub/link.dat") == 0, "symlink in tmpfs");
    int lfd = open("/ram/sub/link.dat", O_RDONLY);
    CHECK(lfd >= 0, "open through symlink in tmpfs");
    close(lfd);

    DIR *d = opendir("/ram/sub");
    CHECK(d != NULL, "opendir /ram/sub");
    int found = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, "moved.dat") == 0 || strcmp(de->d_name, "link.dat") == 0)
            found++;
    }
    closedir(d);
    CHECK(found == 2, "readdir found moved.dat and link.dat");

    CHECK(unlink("/ram/sub/link.dat") == 0, "unlink symlink");
    CHECK(unlink("/ram/sub/moved.dat") == 0, "unlink file");
    CHECK(rmdir("/ram/sub") == 0, "rmdir /ram/sub");

    /* 5. mmap(MAP_SHARED) on tmpfs (/ram) */
    int sfd = open("/ram/shared_test.dat", O_CREAT | O_RDWR | O_TRUNC, 0644);
    CHECK(sfd >= 0 && ftruncate(sfd, 4096) == 0, "create /ram/shared_test.dat");
    char *sm = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    CHECK(sm != MAP_FAILED, "mmap MAP_SHARED on tmpfs");
    memcpy(sm, "SHARED_TMPFS", 12);
    CHECK(munmap(sm, 4096) == 0, "munmap MAP_SHARED");
    char rbuf[16] = {0};
    CHECK(pread(sfd, rbuf, 12, 0) == 12 && memcmp(rbuf, "SHARED_TMPFS", 12) == 0, "MAP_SHARED visible via pread");
    close(sfd);
    unlink("/ram/shared_test.dat");

    /* 6. mmap(MAP_PRIVATE) on ext2 file (/etc/hosts) */
    int efd = open("/etc/hosts", O_RDONLY);
    CHECK(efd >= 0, "open /etc/hosts");
    CHECK(fstat(efd, &st) == 0 && st.st_size > 0, "stat /etc/hosts");
    char *em = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, efd, 0);
    CHECK(em != MAP_FAILED && em[0] != 0, "mmap ext2 /etc/hosts");
    CHECK(munmap(em, (size_t)st.st_size) == 0, "munmap ext2");
    close(efd);

    printf("mmaptest: all checks passed\n");
    return 0;
}
