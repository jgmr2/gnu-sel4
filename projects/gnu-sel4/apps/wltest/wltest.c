/*
 * wltest: Phase 2 smoke test for libwayland-server, libwayland-client,
 * libffi, xdg-shell, wl_shm (memfd + mmap), and /usr/share/wayland/latam.xkb.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server.h>
#include <xdg-shell-client-protocol.h>
#include <xdg-shell-server-protocol.h>

static struct wl_shm *c_shm;
static struct xdg_wm_base *c_wm;
static int got_pong;

static void wm_pong(void *d, struct xdg_wm_base *wm, uint32_t serial)
{
    (void)d; (void)wm; (void)serial;
    got_pong = 1;
}
static const struct xdg_wm_base_listener wm_lst = { .ping = wm_pong };

static void reg_global(void *d, struct wl_registry *r, uint32_t id, const char *iface, uint32_t ver)
{
    (void)d; (void)ver;
    if (!strcmp(iface, wl_shm_interface.name))
        c_shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        c_wm = wl_registry_bind(r, id, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(c_wm, &wm_lst, NULL);
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t id) { (void)d; (void)r; (void)id; }
static const struct wl_registry_listener reg_lst = { .global = reg_global, .global_remove = reg_remove };

static void srv_pong(struct wl_client *c, struct wl_resource *r, uint32_t s) { (void)c; (void)r; (void)s; }
static void srv_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void srv_get_xdg_surface(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surf)
{
    (void)c; (void)r; (void)id; (void)surf;
}
static void srv_create_pos(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    (void)c; (void)r; (void)id;
}
static const struct xdg_wm_base_interface srv_wm_impl = {
    .destroy = srv_destroy,
    .create_positioner = srv_create_pos,
    .get_xdg_surface = srv_get_xdg_surface,
    .pong = srv_pong,
};
static void bind_wm(struct wl_client *c, void *d, uint32_t ver, uint32_t id)
{
    (void)d;
    struct wl_resource *res = wl_resource_create(c, &xdg_wm_base_interface, (int)ver, id);
    wl_resource_set_implementation(res, &srv_wm_impl, NULL, NULL);
    xdg_wm_base_send_ping(res, 42);
}

static int run_client(int fd)
{
    struct wl_display *d = wl_display_connect_to_fd(fd);
    if (!d) { fprintf(stderr, "wl_display_connect_to_fd failed\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &reg_lst, NULL);
    wl_display_roundtrip(d);
    wl_display_roundtrip(d);
    if (!c_shm || !c_wm || !got_pong) {
        fprintf(stderr, "missing globals or pong: shm=%p wm=%p pong=%d\n", (void *)c_shm, (void *)c_wm, got_pong);
        return 1;
    }
    int mfd = memfd_create("wltest-shm", MFD_CLOEXEC);
    if (mfd < 0 || ftruncate(mfd, 4096) < 0) { perror("memfd"); return 1; }
    uint32_t *px = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    if (px == MAP_FAILED) { perror("mmap"); return 1; }
    px[0] = 0xff112233U;
    struct wl_shm_pool *pool = wl_shm_create_pool(c_shm, mfd, 4096);
    struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, 16, 16, 64, WL_SHM_FORMAT_ARGB8888);
    wl_display_roundtrip(d);
    wl_buffer_destroy(buf);
    wl_shm_pool_destroy(pool);
    munmap(px, 4096);
    close(mfd);
    xdg_wm_base_destroy(c_wm);
    wl_shm_destroy(c_shm);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    return 0;
}

int main(void)
{
    struct stat st;
    if (stat("/usr/share/wayland/latam.xkb", &st) != 0 || st.st_size < 1000) {
        fprintf(stderr, "missing /usr/share/wayland/latam.xkb\n");
        return 1;
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) { perror("socketpair"); return 1; }
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 1; }
    if (pid == 0) {
        close(sv[0]);
        _exit(run_client(sv[1]));
    }
    close(sv[1]);
    struct wl_display *d = wl_display_create();
    wl_display_init_shm(d);
    wl_global_create(d, &xdg_wm_base_interface, 1, NULL, bind_wm);
    if (!wl_client_create(d, sv[0])) { fprintf(stderr, "wl_client_create failed\n"); return 1; }
    struct wl_event_loop *loop = wl_display_get_event_loop(d);
    int wst = 0;
    while (waitpid(pid, &wst, WNOHANG) == 0) {
        wl_event_loop_dispatch(loop, 10);
        wl_display_flush_clients(d);
    }
    wl_display_destroy(d);
    if (!WIFEXITED(wst) || WEXITSTATUS(wst) != 0) {
        fprintf(stderr, "client failed: status=0x%x\n", wst);
        return 1;
    }
    printf("wltest: PASS (libffi + libwayland + xdg-shell + wl_shm + latam.xkb=%lldB)\n", (long long)st.st_size);
    return 0;
}
