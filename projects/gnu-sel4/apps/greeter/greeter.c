/*
 * greeter: the graphical login (session manager). /sbin/init runs it at boot when there is a
 * screen; it draws on /dev/fb0 itself (no Wayland yet), asks for the user and the password
 * (/etc/shadow, crypt(3)), then starts the desktop as that user ("compositor --session") and
 * waits. When the session ends it comes back, or powers off / reboots if the session asked
 * (exit 10 / 11). Users: those of /etc/passwd with uid 1000 and up and a real shell; the last
 * one who logged in comes first (/var/lib/greeter/last).
 * Keys: Enter logs in, Up/Down or a click choose the user, Super+Space the keyboard layout,
 * Ctrl+Alt+F1 leaves for the text console (init's login).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE
#include "gfx.h"
#include "keymap.h"
#include "theme.h"
#include <crypt.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_USERS 16
#define LAST_FILE "/var/lib/greeter/last"

struct linux_ev { uint64_t s, us; uint16_t type, code; int32_t value; };
struct fb_var { uint32_t xres, yres, rest[38]; };
struct fb_fix { char id[16]; uint64_t start; uint32_t len, type, aux, visual; uint16_t xp, yp, yw; uint32_t line_length; uint32_t rest[8]; };

static struct canvas scr;
static uint32_t *fb, *wall;
static size_t fb_bytes;
static int fb_fd = -1, kbd_fd = -1, mouse_fd = -1, W, H;
static struct theme th;
static struct { char name[32], gecos[64]; uid_t uid; } users[MAX_USERS];
static int nusers, cur, kb_idx, ptr_x, ptr_y, hover;
static char pass[128], msg[128];
static uint8_t held[32];

enum { HV_NONE, HV_LOGIN, HV_KB, HV_REBOOT, HV_POWEROFF, HV_USER = 100 };

/* ---------------- users and passwords ---------------- */

static void load_users(void)
{
    char last[32] = "";
    FILE *f = fopen(LAST_FILE, "r");
    if (f) { if (fgets(last, sizeof last, f)) last[strcspn(last, "\n")] = 0; fclose(f); }
    struct passwd *pw;
    setpwent();
    while ((pw = getpwent()) && nusers < MAX_USERS) {
        if (pw->pw_uid < 1000 || pw->pw_uid >= 60000 || !pw->pw_shell || strstr(pw->pw_shell, "nologin") || strstr(pw->pw_shell, "false"))
            continue;
        snprintf(users[nusers].name, sizeof users[0].name, "%s", pw->pw_name);
        snprintf(users[nusers].gecos, sizeof users[0].gecos, "%s", pw->pw_gecos && *pw->pw_gecos ? pw->pw_gecos : pw->pw_name);
        char *comma = strchr(users[nusers].gecos, ',');
        if (comma) *comma = 0;
        users[nusers].uid = pw->pw_uid;
        if (!strcmp(pw->pw_name, last)) cur = nusers;
        nusers++;
    }
    endpwent();
}

static const char *hash_of(const struct passwd *pw)
{
    if (strcmp(pw->pw_passwd, "x")) return pw->pw_passwd;
    struct spwd *sp = getspnam(pw->pw_name);
    return sp ? sp->sp_pwdp : "!";
}

/* 0: fine; else why not */
static const char *check(const struct passwd *pw, const char *given)
{
    const char *h = hash_of(pw);
    if (*h == '!' || *h == '*') return "Esta cuenta está bloqueada";
    if (!*h) return "Sin contraseña: define una con passwd en la consola (Ctrl+Alt+F1)";
    const char *c = crypt(given, h);
    return c && !strcmp(c, h) ? NULL : "Contraseña incorrecta";
}

/* ---------------- screen ---------------- */

static int screen_open(void)
{
    fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fb_fd < 0) return -1;
    struct fb_var v = {0};
    struct fb_fix fx = {0};
    if (ioctl(fb_fd, 0x4600, &v) < 0 || ioctl(fb_fd, 0x4602, &fx) < 0) return -1;
    W = (int)v.xres;
    H = (int)v.yres;
    int stride = fx.line_length ? (int)fx.line_length / 4 : W;
    fb_bytes = (size_t)stride * H * 4;
    fb = mmap(NULL, fb_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
    if (fb == MAP_FAILED) return -1;
    wall = malloc(fb_bytes);
    if (!wall) return -1;
    gfx_init(&scr, fb, W, H, stride);
    ptr_x = W / 2;
    ptr_y = H * 3 / 4;
    return 0;
}

static void make_wallpaper(void)
{
    struct canvas w;
    gfx_init(&w, wall, W, H, scr.stride);
    gfx_vgrad(&w, 0, 0, W, H, th.wall_top, th.wall_bottom);
    gfx_shade(&w, 0, 0, W, H, 70);                  /* a little darker than the desktop */
}

static void inputs(int on)
{
    if (on) {
        kbd_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        mouse_fd = open("/dev/input/event1", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        memset(held, 0, sizeof held);
    } else {
        if (kbd_fd >= 0) close(kbd_fd);
        if (mouse_fd >= 0) close(mouse_fd);
        kbd_fd = mouse_fd = -1;
    }
}

/* geometry */
static int card_x(void) { return (W - 380) / 2; }
static int card_y(void) { return H / 2 - 110; }
static int field_y(void) { return card_y() + 196; }

static int hit(int x, int y)
{
    int cx = card_x(), fy = field_y();
    if (x >= cx + 300 && x < cx + 340 && y >= fy && y < fy + 36) return HV_LOGIN;
    if (y >= H - 56 && y < H - 12) {
        if (x >= W - 60 && x < W - 16) return HV_POWEROFF;
        if (x >= W - 112 && x < W - 68) return HV_REBOOT;
        if (x >= W - 180 && x < W - 120) return HV_KB;
    }
    for (int k = 0; k < nusers && nusers > 1; k++) {
        int uy = H - 60 - (nusers - k) * 48;
        if (x >= 16 && x < 256 && y >= uy && y < uy + 44) return HV_USER + k;
    }
    return HV_NONE;
}

static void draw(void)
{
    memcpy(fb, wall, fb_bytes);
    const struct theme *t = &th;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char hm[8], date[64];
    static const char *const days[] = { "domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado" };
    static const char *const months[] = { "enero", "febrero", "marzo", "abril", "mayo", "junio", "julio",
                                          "agosto", "septiembre", "octubre", "noviembre", "diciembre" };
    strftime(hm, sizeof hm, "%H:%M", &tm);
    snprintf(date, sizeof date, "%s, %d de %s", days[tm.tm_wday], tm.tm_mday, months[tm.tm_mon]);
    gfx_text_big(&scr, (W - gfx_text_w(hm) * 5) / 2, 60, hm, 0xffffffffU, 5);
    gfx_text_big(&scr, (W - gfx_text_w(date) * 2) / 2, 150, date, 0xffe5e7ebU, 2);

    int cx = card_x(), cy = card_y();
    const char *name = nusers ? users[cur].gecos : "Sin usuarios";
    gfx_fill(&scr, (W - 96) / 2, cy, 96, 96, t->accent_col);
    char ini[2] = { nusers ? (char)(users[cur].name[0] & ~0x20) : '?', 0 };
    gfx_text_big(&scr, (W - 8 * 5) / 2, cy + 8, ini, 0xffffffffU, 5);
    gfx_text_big(&scr, (W - gfx_text_w(name) * 2) / 2, cy + 116, name, 0xffffffffU, 2);
    if (nusers && strcmp(users[cur].gecos, users[cur].name))
        gfx_text(&scr, (W - gfx_text_w(users[cur].name)) / 2, cy + 156, users[cur].name, 0xffd1d5dbU);

    int fy = field_y();
    gfx_fill(&scr, cx + 40, fy, 260, 36, 0xffffffffU);
    gfx_frame(&scr, cx + 40, fy, 260, 36, t->accent_col);
    size_t n = strlen(pass);
    if (!n) gfx_text(&scr, cx + 52, fy + 10, "Contraseña", 0xff6b7280U);
    for (size_t k = 0; k < n && k < 28; k++) gfx_fill(&scr, cx + 54 + (int)k * 9, fy + 15, 6, 6, 0xff111318U);
    gfx_fill(&scr, cx + 52 + (int)(n < 28 ? n : 28) * 9, fy + 9, 1, 18, 0xff111318U);
    gfx_fill(&scr, cx + 300, fy, 40, 36, hover == HV_LOGIN ? gfx_mix(t->accent_col, 0xffffffffU, 50) : t->accent_col);
    gfx_text(&scr, cx + 312, fy + 10, "->", 0xffffffffU);
    if (msg[0]) gfx_text(&scr, (W - gfx_text_w(msg)) / 2, fy + 52, msg, 0xfffecacaU);
    else gfx_text(&scr, (W - gfx_text_w("Escribe tu contraseña y pulsa Enter")) / 2, fy + 52,
                  "Escribe tu contraseña y pulsa Enter", 0xffd1d5dbU);

    for (int k = 0; k < nusers && nusers > 1; k++) {
        int uy = H - 60 - (nusers - k) * 48;
        if (k == cur || hover == HV_USER + k) gfx_shade(&scr, 16, uy, 240, 44, k == cur ? 90 : 50);
        gfx_fill(&scr, 24, uy + 6, 32, 32, t->accent_col);
        char i2[2] = { (char)(users[k].name[0] & ~0x20), 0 };
        gfx_text(&scr, 36, uy + 14, i2, 0xffffffffU);
        gfx_text_fit(&scr, 66, uy + 14, 184, users[k].gecos, 0xffffffffU);
    }

    const char *kb = keymap_layout_short(th.kb[kb_idx]);
    if (hover == HV_KB) gfx_shade(&scr, W - 180, H - 56, 60, 44, 80);
    gfx_text(&scr, W - 150 - gfx_text_w(kb) / 2, H - 42, kb, 0xffffffffU);
    if (hover == HV_REBOOT) gfx_shade(&scr, W - 112, H - 56, 44, 44, 80);
    gfx_icon(&scr, W - 98, H - 42, ICON_REBOOT, 0xffffffffU, 0xffffffffU);
    if (hover == HV_POWEROFF) gfx_fill(&scr, W - 60, H - 56, 44, 44, t->danger);
    gfx_icon(&scr, W - 46, H - 42, ICON_POWER, 0xffffffffU, 0xffffffffU);
    const char *tip = hover == HV_KB ? keymap_layout_name(th.kb[kb_idx]) : hover == HV_REBOOT ? "Reiniciar"
                    : hover == HV_POWEROFF ? "Apagar" : NULL;
    if (tip) gfx_text(&scr, W - 16 - gfx_text_w(tip), H - 76, tip, 0xffffffffU);
    gfx_text(&scr, 16, H - 32, "GNU/seL4", 0xffd1d5dbU);

    for (int r = 0; r < 12; r++)                    /* the pointer */
        for (int k = 0; k <= r && k < 8; k++)
            if (ptr_x + k < W && ptr_y + r < H)
                fb[(size_t)(ptr_y + r) * scr.stride + ptr_x + k] = (k == 0 || k == r || r == 11) ? 0xff000000U : 0xffffffffU;
    struct fb_var v = {0};
    ioctl(fb_fd, 0x4606, &v);
}

/* ---------------- the session ---------------- */

static void power(int how)
{
    char *argv[] = { how == RB_AUTOBOOT ? "reboot" : "poweroff", NULL };
    execv("/sbin/poweroff", argv);
    sync();
    reboot(how);
}

static void run_session(struct passwd *pw)
{
    mkdir("/var/lib", 0755);
    mkdir("/var/lib/greeter", 0755);
    FILE *f = fopen(LAST_FILE, "w");
    if (f) { fprintf(f, "%s\n", pw->pw_name); fclose(f); }
    char rt[64];
    snprintf(rt, sizeof rt, "/tmp/runtime-%s", pw->pw_name);
    mkdir(rt, 0700);
    chown(rt, pw->pw_uid, pw->pw_gid);
    chmod(rt, 0700);

    inputs(0);                                      /* the session reads them now */
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (initgroups(pw->pw_name, pw->pw_gid) || setgid(pw->pw_gid) || setuid(pw->pw_uid)) _exit(126);
        if (chdir(pw->pw_dir)) chdir("/");
        const char *shell = pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
        clearenv();
        setenv("HOME", pw->pw_dir, 1);
        setenv("USER", pw->pw_name, 1);
        setenv("LOGNAME", pw->pw_name, 1);
        setenv("SHELL", shell, 1);
        setenv("TERM", "xterm-256color", 1);
        setenv("PATH", "/bin:/usr/bin", 1);
        setenv("XDG_RUNTIME_DIR", rt, 1);
        setenv("XDG_SESSION_TYPE", "wayland", 1);
        char log[96];                               /* what the desktop says: for when it fails */
        snprintf(log, sizeof log, "%s/session.log", rt);
        int fd = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        execl("/bin/compositor", "compositor", "--session", (char *)0);
        _exit(127);
    }
    int st = 0;
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) ;
    inputs(1);
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
    if (code == 10) power(RB_POWER_OFF);
    if (code == 11) power(RB_AUTOBOOT);
    if (code == 0) snprintf(msg, sizeof msg, "Sesión cerrada");
    else snprintf(msg, sizeof msg, "La sesión terminó con un error (%d): %s/session.log", code, rt);
    theme_load(&th);
    make_wallpaper();
}

static void try_login(void)
{
    if (!nusers) return;
    struct passwd *pw = getpwnam(users[cur].name);
    const char *why = pw ? check(pw, pass) : "Usuario desconocido";
    memset(pass, 0, sizeof pass);
    if (why) {
        snprintf(msg, sizeof msg, "%s", why);
        sleep(1);                                   /* slow down guessing */
        return;
    }
    msg[0] = 0;
    draw();
    run_session(pw);
}

/* ---------------- input ---------------- */

static void on_text(const char *s, size_t n)
{
    if (!n || (unsigned char)s[0] < 0x20 || s[0] == 0x7f) return;
    size_t len = strlen(pass);
    if (len + n < sizeof pass) { memcpy(pass + len, s, n); pass[len + n] = 0; }
    msg[0] = 0;
}

static bool down(int k) { return held[k / 8] >> (k % 8) & 1; }

static void on_key(int code, int value)
{
    bool repeat = value && down(code);
    if (code < 256) { if (value) held[code / 8] |= (uint8_t)(1 << (code % 8)); else held[code / 8] &= (uint8_t)~(1 << (code % 8)); }
    if (code == 125 || code == 126) return;
    bool super = down(125) || down(126), ctrl = down(29) || down(97), alt = down(56);
    if (value && super && code == 57) {
        if (!repeat) { kb_idx = (kb_idx + 1) % th.nkb; keymap_set_layout(th.kb[kb_idx]); }
        return;
    }
    if (value && ctrl && alt && code == 59) exit(2);                /* Ctrl+Alt+F1: text console */
    keymap_evdev_key((uint16_t)code, value, false);
    if (!value) return;
    if (code == 28 || code == 96) { if (!repeat) try_login(); }
    else if (code == 14) {
        size_t n = strlen(pass);
        while (n > 0 && ((unsigned char)pass[n - 1] & 0xc0) == 0x80) n--;
        if (n) pass[n - 1] = 0;
    } else if (code == 1) pass[0] = 0;
    else if (code == 103 && nusers) { cur = (cur + nusers - 1) % nusers; pass[0] = 0; msg[0] = 0; }
    else if (code == 108 && nusers) { cur = (cur + 1) % nusers; pass[0] = 0; msg[0] = 0; }
}

static void on_click(void)
{
    if (hover == HV_LOGIN) try_login();
    else if (hover == HV_KB) { kb_idx = (kb_idx + 1) % th.nkb; keymap_set_layout(th.kb[kb_idx]); }
    else if (hover == HV_REBOOT) power(RB_AUTOBOOT);
    else if (hover == HV_POWEROFF) power(RB_POWER_OFF);
    else if (hover >= HV_USER) { cur = hover - HV_USER; pass[0] = 0; msg[0] = 0; }
}

static void read_mouse(void)
{
    struct linux_ev ev;
    while (read(mouse_fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (ev.type == 2 && ev.code == 0) ptr_x += ev.value;
        else if (ev.type == 2 && ev.code == 1) ptr_y += ev.value;
        else if (ev.type == 3 && ev.code == 0) ptr_x = (int)((int64_t)ev.value * W / 32768);
        else if (ev.type == 3 && ev.code == 1) ptr_y = (int)((int64_t)ev.value * H / 32768);
        else if (ev.type == 1 && ev.code == 0x110 && ev.value) on_click();
        if (ptr_x < 0) ptr_x = 0;
        if (ptr_y < 0) ptr_y = 0;
        if (ptr_x >= W) ptr_x = W - 1;
        if (ptr_y >= H) ptr_y = H - 1;
        hover = hit(ptr_x, ptr_y);
    }
}

int main(void)
{
    if (getuid() != 0) { fprintf(stderr, "greeter: must run as root (init starts it)\n"); return 1; }
    if (screen_open() < 0) { perror("greeter: /dev/fb0"); return 1; }
    theme_load(&th);
    make_wallpaper();
    load_users();
    keymap_set_callbacks(on_text, NULL);
    keymap_set_layout(th.kb[0]);
    inputs(1);
    for (;;) {
        draw();
        struct pollfd p[2] = { { .fd = kbd_fd, .events = POLLIN }, { .fd = mouse_fd, .events = POLLIN } };
        poll(p, 2, 1000);
        struct linux_ev ev;
        while (kbd_fd >= 0 && read(kbd_fd, &ev, sizeof ev) == (ssize_t)sizeof ev)
            if (ev.type == 1) on_key(ev.code, ev.value);
        if (mouse_fd >= 0) read_mouse();
    }
}
