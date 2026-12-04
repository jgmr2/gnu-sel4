/*
 * Fast-path TCP loopback inside posix_server: bypasses netstack/lwIP for
 * AF_INET SOCK_STREAM connections to 127.x.x.x on a local listener.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <string.h>
#include <os/sddf.h>
#include "server.h"
#include "vfs.h"

#define NLOOP         16
#define LOOP_PEND_MAX 16
#define LOOP_RING_SZ  131072u
#define AF_INET_      2
#define MSG_PEEK_     0x02
#define EISCONN_      106
#define ENOTCONN_     107
#define ECONNREFUSED_ 111

enum { LS_FREE = 0, LS_LISTEN, LS_CONN };

struct loop_sock {
    int state;
    uint32_t ip;                /* network byte order */
    uint16_t port;              /* host byte order */
    uint16_t peer_port;
    int peer;
    bool peer_closed, rd_shut, wr_shut;
    waitmask_t rwait, wwait;
    int pend[LOOP_PEND_MAX];
    int npend;
    uint32_t head, tail, count;
    uint8_t buf[LOOP_RING_SZ];
};

static struct loop_sock loops[NLOOP];
static uint16_t loop_ephem = 49152;

static inline uint16_t rd16be(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline void wr16be(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

static bool parse_in(const void *buf, long alen, uint32_t *ip_out, uint16_t *port_out)
{
    if (alen < 8) return false;
    const uint8_t *p = (const uint8_t *)buf;
    uint16_t fam = (uint16_t)(p[0] | (p[1] << 8));
    if (fam != AF_INET_) return false;
    *port_out = rd16be(p + 2);
    uint32_t ip;
    memcpy(&ip, p + 4, 4);
    *ip_out = ip;
    return true;
}

static bool is_loop_ip(uint32_t ip_be) { return ((const uint8_t *)&ip_be)[0] == 127; }
static bool is_any_or_loop(uint32_t ip_be) { return ip_be == 0 || is_loop_ip(ip_be); }

static int loop_alloc(int state)
{
    for (int i = 0; i < NLOOP; i++) {
        if (loops[i].state == LS_FREE) {
            memset(&loops[i], 0, offsetof(struct loop_sock, buf));
            loops[i].state = state;
            loops[i].peer = -1;
            return i;
        }
    }
    return -1;
}

static void loop_wake(struct loop_sock *s)
{
    proc_wake_mask(s->rwait | s->wwait);
    s->rwait = s->wwait = 0;
}

bool loop_is_conn(int id)   { return id >= 0 && id < NLOOP && loops[id].state == LS_CONN; }
bool loop_is_listen(int id) { return id >= 0 && id < NLOOP && loops[id].state == LS_LISTEN; }

void loop_on_bind(struct ofile *f, long alen)
{
    if (f->loop == -2) return;
    uint32_t ip; uint16_t port;
    if (!parse_in((const void *)(client_buf + NET_ADDR_OFF), alen, &ip, &port)) return;
    if (!is_any_or_loop(ip)) return;
    if (f->loop >= 0 && loops[f->loop].state == LS_LISTEN) {
        loops[f->loop].ip = ip;
        loops[f->loop].port = port;
        return;
    }
    int id = loop_alloc(LS_LISTEN);
    if (id < 0) return;
    loops[id].ip = ip;
    loops[id].port = port;
    f->loop = (int16_t)id;
}

void loop_on_listen(struct ofile *f)
{
    if (f->loop == -2) return;
    if (f->loop < 0) {
        int id = loop_alloc(LS_LISTEN);
        if (id < 0) return;
        f->loop = (int16_t)id;
    }
    struct loop_sock *s = &loops[f->loop];
    if (s->port == 0) {
        long r = net_call(NET_OP_GETSOCKNAME, f->ino, 0, 0, 0);
        if (r >= 0) {
            uint32_t ip; uint16_t port;
            if (parse_in((const void *)(net_buf + NET_ADDR_OFF), microkit_mr_get(1), &ip, &port)) {
                s->ip = ip;
                s->port = port;
            }
        }
    }
}

static int loop_find_listener(uint16_t port)
{
    if (port == 0) return -1;
    for (int i = 0; i < NLOOP; i++)
        if (loops[i].state == LS_LISTEN && loops[i].port == port) return i;
    return -1;
}

long loop_connect(struct ofile *f, long alen)
{
    if (f->loop == -2) return 1;
    if (f->loop >= 0 && loops[f->loop].state == LS_CONN) return -EISCONN_;
    uint32_t ip; uint16_t port;
    if (!parse_in((const void *)(client_buf + NET_ADDR_OFF), alen, &ip, &port)) return 1;
    if (!is_loop_ip(ip)) return 1;                      /* fallback to netstack */
    int li = loop_find_listener(port);
    if (li < 0) return -ECONNREFUSED_;
    struct loop_sock *l = &loops[li];
    if (l->npend >= LOOP_PEND_MAX) return -ECONNREFUSED_;
    int c = loop_alloc(LS_CONN), s = loop_alloc(LS_CONN);
    if (c < 0 || s < 0) {
        if (c >= 0) loops[c].state = LS_FREE;
        if (s >= 0) loops[s].state = LS_FREE;
        return 1;                                       /* fallback to netstack if full */
    }
    uint16_t cport = loop_ephem++;
    if (loop_ephem < 49152) loop_ephem = 49152;
    loops[c].peer = s; loops[c].ip = ip; loops[c].port = cport; loops[c].peer_port = port;
    loops[s].peer = c; loops[s].ip = ip; loops[s].port = port;  loops[s].peer_port = cport;
    l->pend[l->npend++] = s;
    loop_wake(l);
    if (f->ino != (uint32_t)-1) { net_call(NET_OP_CLOSE, f->ino, 0, 0, 0); f->ino = (uint32_t)-1; }
    f->loop = (int16_t)c;
    f->off = 0;
    return 0;
}

static void write_in_addr(void *dst, uint32_t ip, uint16_t port)
{
    uint8_t *p = (uint8_t *)dst;
    memset(p, 0, 16);
    p[0] = AF_INET_; p[1] = 0;
    wr16be(p + 2, port);
    memcpy(p + 4, &ip, 4);
}

long loop_accept(struct ofile *f, long flags)
{
    if (!loop_is_listen(f->loop)) return -EAGAIN;
    struct loop_sock *l = &loops[f->loop];
    if (l->npend == 0) return -EAGAIN;
    int s = l->pend[0];
    memmove(&l->pend[0], &l->pend[1], (size_t)(--l->npend) * sizeof(l->pend[0]));
    int of = ofile_alloc(OF_SOCKET);
    if (of < 0) { loops[s].state = LS_FREE; return -ENFILE; }
    ofiles[of].ino = (uint32_t)-1;
    ofiles[of].loop = (int16_t)s;
    ofiles[of].flags = 2 | (flags & SOCK_NONBLOCK ? O_NONBLOCK : 0);
    int fd = fd_alloc(of, 0, flags & SOCK_CLOEXEC);
    if (fd < 0) { ofile_release(of); return fd; }
    write_in_addr((void *)(client_buf + NET_ADDR_OFF), loops[s].ip, loops[s].peer_port);
    microkit_mr_set(1, 16);
    return fd;
}

long loop_send_ptr(struct ofile *f, const void *src, size_t len, long flags)
{
    struct loop_sock *u = &loops[f->loop];
    if (u->peer < 0 || u->peer_closed || u->wr_shut) {
        if (!(flags & MSG_NOSIGNAL)) proc_signal(cur, SIGPIPE);
        return -EPIPE;
    }
    struct loop_sock *p = &loops[u->peer];
    if (p->rd_shut) {
        if (!(flags & MSG_NOSIGNAL)) proc_signal(cur, SIGPIPE);
        return -EPIPE;
    }
    if (len == 0) return 0;
    size_t space = LOOP_RING_SZ - p->count;
    if (space == 0) {
        if ((f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT)) return -EAGAIN;
        u->wwait |= WAIT_BIT(cur);
        return POSIX_RETRY;
    }
    size_t n = len < space ? len : space;
    size_t first = LOOP_RING_SZ - p->tail;
    if (first > n) first = n;
    memcpy(p->buf + p->tail, src, first);
    if (n > first) memcpy(p->buf, (const uint8_t *)src + first, n - first);
    p->tail = (p->tail + (uint32_t)n) % LOOP_RING_SZ;
    p->count += (uint32_t)n;
    loop_wake(p);
    return (long)n;
}

long loop_send_zero(struct ofile *f, size_t len)
{
    struct loop_sock *u = &loops[f->loop];
    if (u->peer < 0 || u->peer_closed || u->wr_shut) { proc_signal(cur, SIGPIPE); return -EPIPE; }
    struct loop_sock *p = &loops[u->peer];
    if (p->rd_shut) { proc_signal(cur, SIGPIPE); return -EPIPE; }
    if (len == 0) return 0;
    size_t space = LOOP_RING_SZ - p->count;
    if (space == 0) {
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        u->wwait |= WAIT_BIT(cur);
        return POSIX_RETRY;
    }
    size_t n = len < space ? len : space;
    size_t first = LOOP_RING_SZ - p->tail;
    if (first > n) first = n;
    memset(p->buf + p->tail, 0, first);
    if (n > first) memset(p->buf, 0, n - first);
    p->tail = (p->tail + (uint32_t)n) % LOOP_RING_SZ;
    p->count += (uint32_t)n;
    loop_wake(p);
    return (long)n;
}

long loop_recv(struct ofile *f, size_t len, long flags)
{
    struct loop_sock *u = &loops[f->loop];
    if (u->rd_shut) return 0;
    if (u->count == 0) {
        if (u->peer_closed || (u->peer >= 0 && loops[u->peer].wr_shut)) return 0;
        if ((f->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT)) return -EAGAIN;
        u->rwait |= WAIT_BIT(cur);
        return POSIX_RETRY;
    }
    size_t n = len < u->count ? len : u->count;
    if (n > POSIX_BUF_SIZE) n = POSIX_BUF_SIZE;
    size_t first = LOOP_RING_SZ - u->head;
    if (first > n) first = n;
    memcpy((void *)client_buf, u->buf + u->head, first);
    if (n > first) memcpy((void *)(client_buf + first), u->buf, n - first);
    if (!(flags & MSG_PEEK_)) {
        u->head = (u->head + (uint32_t)n) % LOOP_RING_SZ;
        u->count -= (uint32_t)n;
        if (u->peer >= 0) loop_wake(&loops[u->peer]);
    }
    microkit_mr_set(1, 0);
    microkit_mr_set(2, 0);
    return (long)n;
}

short loop_poll(struct ofile *f, short events, bool wait)
{
    struct loop_sock *u = &loops[f->loop];
    short r = 0;
    if (u->state == LS_LISTEN) {
        if (u->npend > 0) r |= POLLIN;
        if ((events & POLLIN) && !(r & POLLIN) && wait) u->rwait |= WAIT_BIT(cur);
        return r & (events | POLLERR | POLLHUP);
    }
    if (u->count > 0 || u->peer_closed || u->rd_shut ||
        (u->peer >= 0 && loops[u->peer].wr_shut)) r |= POLLIN;
    if (u->peer_closed) r |= POLLHUP;
    if (u->peer >= 0 && !u->peer_closed && !u->wr_shut &&
        loops[u->peer].count < LOOP_RING_SZ && !loops[u->peer].rd_shut) r |= POLLOUT;
    if (!(r & (events | POLLERR | POLLHUP)) && wait) {
        if (events & POLLIN) u->rwait |= WAIT_BIT(cur);
        if (events & POLLOUT) u->wwait |= WAIT_BIT(cur);
    }
    return r & (events | POLLERR | POLLHUP);
}

long loop_shutdown(struct ofile *f, long how)
{
    struct loop_sock *u = &loops[f->loop];
    if (how == 0 || how == 2) u->rd_shut = true;
    if (how == 1 || how == 2) u->wr_shut = true;
    if (u->peer >= 0) {
        if (how == 2) loops[u->peer].peer_closed = true;
        loop_wake(&loops[u->peer]);
    }
    loop_wake(u);
    return 0;
}

long loop_addr(struct ofile *f, bool peer)
{
    struct loop_sock *u = &loops[f->loop];
    if (peer && u->state != LS_CONN) return -ENOTCONN_;
    write_in_addr((void *)(client_buf + NET_ADDR_OFF), u->ip ? u->ip : 0x0100007fu,
                  peer ? u->peer_port : u->port);
    microkit_mr_set(1, 16);
    return 0;
}

long loop_getsockopt(struct ofile *f, long level, long opt, long len)
{
    (void)f; (void)level; (void)opt;
    if (len < 4) return -EINVAL;
    int zero = 0;
    memcpy((void *)client_buf, &zero, 4);
    microkit_mr_set(1, 4);
    return 0;
}

void loop_close(struct ofile *f)
{
    int id = f->loop;
    if (id < 0 || id >= NLOOP || loops[id].state == LS_FREE) return;
    struct loop_sock *u = &loops[id];
    for (int k = 0; k < u->npend; k++) {
        int s = u->pend[k];
        if (loops[s].peer >= 0) {
            loops[loops[s].peer].peer_closed = true;
            loops[loops[s].peer].peer = -1;
            loop_wake(&loops[loops[s].peer]);
        }
        loops[s].state = LS_FREE;
    }
    if (u->state == LS_CONN && u->peer >= 0) {
        loops[u->peer].peer_closed = true;
        loops[u->peer].peer = -1;
        loop_wake(&loops[u->peer]);
    }
    loop_wake(u);
    u->state = LS_FREE;
    f->loop = -1;
}
