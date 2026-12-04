/*
 * Tests molcajete (mol) CLI + docker/podman aliases.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static int failures;
#define CHECK(cond, what) do { if (cond) printf("  ok   %s\n", what); \
    else { printf("  FAIL %s\n", what); failures++; } } while (0)

static int run_sh(const char *cmd)
{
    int st = system(cmd);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(void)
{
    CHECK(run_sh("docker --help >/dev/null") == 0, "docker alias --help");
    CHECK(run_sh("podman --help >/dev/null") == 0, "podman alias --help");
    CHECK(run_sh("man --help >/dev/null && man mol | grep -q molcajete && man docker | grep -q molcajete") == 0, "man + aliases");
    CHECK(run_sh("perfstat --help >/dev/null") == 0, "perfstat --help");
    CHECK(run_sh("mol init testdash /bin/dash >/dev/null") == 0, "mol init scratch image");
    CHECK(run_sh("mol images | grep -q testdash") == 0, "mol images lists testdash");
    CHECK(run_sh("mol run --rm --net=none --hostname c1 testdash /app -c 'exit 0'") == 0, "mol run --rm --net=none");
    CHECK(run_sh("mkdir -p /ram/msrc/bin && cp /bin/coreutils /ram/msrc/bin/coreutils && "
                 "ln -s coreutils /ram/msrc/bin/sleep && ln -s coreutils /ram/msrc/bin/echo && "
                 "mol run -d --name svc1 --hostname svc1 /ram/msrc /bin/sleep 5 >/dev/null") == 0,
          "mol run -d detached");
    CHECK(run_sh("mol ps | grep -q 'svc1.*running'") == 0, "mol ps shows running");
    CHECK(run_sh("mol exec svc1 /bin/echo MOL_EXEC_OK | grep -q MOL_EXEC_OK") == 0, "mol exec inside container");
    CHECK(run_sh("mol stop svc1 >/dev/null && mol rm svc1 >/dev/null") == 0, "mol stop + rm");
    run_sh("rm -rf /ram/msrc /var/lib/mol/images/testdash");
    return failures ? 1 : 0;
}
