/*
 * The compositor's main() on the browser port (included by main.c with WEBDESK): the same
 * devices and handlers, a poll loop instead of epoll and a timer.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <poll.h>

void embed_text(const char *s);

int main(int argc, char **argv)
{
    static struct comp c = { .fb_fd = -1, .kbd_fd = -1, .mouse_fd = -1, .timer_fd = -1, .xkb_fd = -1,
                             .focus = -1, .ptr_win = -1, .grab_win = -1, .hover_win = -1, .drag_win = -1,
                             .click_win = -1, .clock_min = -1, .running = true };
    G = &c;
    (void)argc; (void)argv;
    const char *user = getenv("USER");
    snprintf(c.user, sizeof c.user, "%s", user ? user : "x");
    if (getenv("HOME")) {                              /* the usual folders, the first time */
        static const char *const dirs[] = { "Documentos", "Descargas", "Imagenes", "Musica", "Escritorio" };
        char p[512];
        for (unsigned k = 0; k < sizeof dirs / sizeof *dirs; k++) {
            snprintf(p, sizeof p, "%s/%s", getenv("HOME"), dirs[k]);
            mkdir(p, 0755);
        }
    }
    theme_load(&c.th);
    c.th_stamp = theme_stamp();
    keymap_set_layout(c.th.kb[0]);
    keymap_set_callbacks(on_text, NULL);
    if (render_init(&c) < 0) return 1;
    proto_init(&c);
    c.kbd_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    c.mouse_fd = open("/dev/input/event1", O_RDONLY | O_NONBLOCK);

    static const char *const files[] = { "/bin/files", NULL };
    comp_spawn(&c, files);
    render_frame(&c);
    while (c.running) {
        struct pollfd p[2] = { { c.kbd_fd, POLLIN, 0 }, { c.mouse_fd, POLLIN, 0 } };
        poll(p, 2, 16);
        handle_kbd(&c);
        handle_mouse(&c);
        tick(&c);
        proto_send_frames(&c, (uint32_t)now_ms());
        render_frame(&c);
    }
    for (int i = 0; i < MAX_WINDOWS; i++) wm_close(&c, i);
    render_cleanup(&c);
    return c.exit_code;
}
