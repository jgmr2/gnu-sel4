/*
 * man: built-in manual reader for GNU/seL4 (/usr/share/man/<topic>.txt).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <string.h>
#include <dirent.h>

#define MAN_DIR "/usr/share/man"

static const char *resolve_alias(const char *t)
{
    if (!strcmp(t, "docker") || !strcmp(t, "podman") || !strcmp(t, "molcajete")) return "mol";
    if (!strcmp(t, "cc") || !strcmp(t, "gcc") || !strcmp(t, "c++") ||
        !strcmp(t, "g++") || !strcmp(t, "clang") || !strcmp(t, "lld") || !strcmp(t, "sel4-c++"))
        return "sel4-cc";
    if (!strcmp(t, "capsicum") || !strcmp(t, "unveil") || !strcmp(t, "jail")) return "cap";
    if (!strcmp(t, "perf")) return "perfstat";
    if (!strcmp(t, "net") || !strcmp(t, "dhcp")) return "netcfg";
    if (!strcmp(t, "system") || !strcmp(t, "sel4")) return "gnu-sel4";
    return t;
}

static void list_topics(void)
{
    puts("GNU/seL4 manual — uso: man <tema>\n\nTemas disponibles:");
    DIR *d = opendir(MAN_DIR);
    if (!d) { puts("  (sin manuales en " MAN_DIR ")"); return; }
    struct dirent *de;
    while ((de = readdir(d))) {
        size_t n = strlen(de->d_name);
        if (n > 4 && !strcmp(de->d_name + n - 4, ".txt")) {
            char name[64];
            if (n - 4 >= sizeof name) continue;
            memcpy(name, de->d_name, n - 4);
            name[n - 4] = 0;
            printf("  - %s\n", name);
        }
    }
    closedir(d);
    puts("\nAliases: docker/podman -> mol, cc/gcc/c++/clang -> sel4-cc, capsicum/unveil -> cap");
}

int main(int argc, char **argv)
{
    if (argc < 2 || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")) {
        list_topics();
        return 0;
    }
    const char *topic = resolve_alias(argv[1]);
    char path[256];
    snprintf(path, sizeof path, "%s/%s.txt", MAN_DIR, topic);
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "man: no hay manual para '%s' (usa 'man' para listar)\n", argv[1]);
        return 1;
    }
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) fwrite(buf, 1, n, stdout);
    fclose(f);
    return 0;
}
