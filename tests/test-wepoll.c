/*
 * qev — wepoll backend test (Windows only).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 *
 * The bundled wepoll is the fork's headline feature -- a real epoll on Windows
 * where upstream libev only ever offered select -- and until this file it had
 * no dedicated test: the watcher suite runs its io cases behind #ifndef _WIN32.
 * Seven cases over native winsock SOCKETs, driven under watchdogs:
 *
 *   1. EV_READ delivery through wepoll on a loopback TCP pair.
 *   2. THE REGRESSION THAT MOTIVATED THE FORK: widening a live watcher's
 *      interest set must reach the backend -- both through ev_io_modify() (the
 *      in-place EPOLL_CTL_MOD qb's ev::io::set(events) uses) and through the
 *      stop / set / start cycle. Upstream's ev_io_modify() was a macro writing
 *      w->events in memory and never re-registering with wepoll, so a keep-alive
 *      that widened its interest set never learned the socket was writable
 *      (fixed in 87bb2e03).
 *   3. EPOLLRDHUP half-close: the peer's shutdown(SD_SEND) surfaces as
 *      EV_READ with recv() == 0.
 *   4. 64 concurrent pairs: every watcher fires (the SOCKET<->fd registry
 *      scales past a handful).
 *   5. An EV_READ watcher on a listening socket fires on connect.
 *   6. EVRUN_NOPOLL over a readable SOCKET (QB-191): a NOWAIT|NOPOLL pass does
 *      not call wepoll and delivers nothing, the next plain pass delivers and
 *      the fed count says the poll found one fd, a blocking pass ignores the
 *      flag. The IOCP wait is what the flag saves on Windows (~245 of an io
 *      pass's 275 ns), so this is the platform whose skip matters most; the
 *      POSIX twin of the case lives in test-loops.c over a pipe.
 *   7. Several watchers on one SOCKET (QB-317): stopping one leaves the other
 *      registered with wepoll, and the last one stopped and restarted before
 *      the next pass is registered again.
 *   9. A watcher stopped on a SOCKET (QB-1283): the next blocking pass makes
 *      ONE wait and ends at its timer, fired -- a byte told before the stop
 *      and left unread, a byte that arrives after it, a quiet socket, and a
 *      pass that watched no socket. The last watcher's stop takes the socket
 *      out of wepoll at once (QB-317): a socket kept in the set would reach
 *      the backend and make it wait again. wepoll's wait ends at its deadline
 *      on the performance counter: GetQueuedCompletionStatusEx can return
 *      before its time-out, and the wait goes on -- and not far past it:
 *      each leg's median pass under 160 ms (the timer's 100 ms, a system
 *      tick for the call's granularity and one for a wait made again, and
 *      slack for a loaded host), where a wait to twice its deadline reads
 *      about 200.
 *
 * HOW A SOCKET REACHES THE LOOP, AND WHY EVERY VERDICT CHECKS EV_ERROR. A win32
 * ev_io names its socket through ev_io_init_sock / ev_io_set_sock (the handle
 * member); ev_io_start acquires a small fd for it in the SOCKET<->fd registry
 * and ev_io_stop releases it, so a callback reads its socket from w->handle,
 * never from w->fd. Until QB-194 this file wrote ev_io_init(&w, cb, (int)sock,
 * EV_READ) -- a raw SOCKET as fd, registered nowhere -- and every one of its
 * five cases was GREEN: the registry answered INVALID_SOCKET, wepoll's
 * EPOLL_CTL_ADD failed, fd_kill() stopped the watcher and fed it
 * EV_ERROR | EV_READ | EV_WRITE, and a callback that did not look at revents
 * took the kill for a delivery (recv() on the raw value still worked, since the
 * kill left the socket itself intact). Measured on MSVC 19.51: revents
 * 0x80000003 in every case, the loop's io count 0 afterwards, the backend never
 * consulted. The first case built for QB-191 -- which asks whether a pass
 * LOOKED, so it counts what wepoll fed -- is what exposed it. So every callback
 * here records the revents it was given, and no verdict passes with EV_ERROR
 * in it: a kill is a failure, never a delivery.
 *
 * Registered by CMake only on WIN32 -- a green "wepoll" tick on a platform
 * that never runs wepoll would be a lie, not a skip.
 */
#ifdef _WIN32

#include <qev/ev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winsock2.h>
#include <ws2tcpip.h>

static int g_fail = 0, g_run = 0, g_skip = 0;
#define OK(cond, name)   do { ++g_run; if (cond) printf("  PASS  %s\n", (name)); else { printf("  FAIL  %s\n", (name)); ++g_fail; } } while (0)
#define SKIP(name, why)  do { ++g_skip; printf("  SKIP  %s (%s)\n", (name), (why)); } while (0)

/* A delivery is a callback with EV_ERROR absent: fd_kill's EV_ERROR | EV_READ | EV_WRITE is
   what a mis-registered socket produces, and it must never read as one. */
#define DELIVERED(revents, mask) (((revents) & EV_ERROR) == 0 && ((revents) & (mask)) != 0)

static void wd_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; ev_break(l, EVBREAK_ALL); }

/* Build a connected loopback TCP pair out of native SOCKETs. Returns 0 on success. */
static int
tcp_pair(SOCKET *a, SOCKET *b) {
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls == INVALID_SOCKET) return -1;
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    int len = sizeof sa;
    if (bind(ls, (struct sockaddr *)&sa, sizeof sa) || listen(ls, 1) ||
        getsockname(ls, (struct sockaddr *)&sa, &len)) { closesocket(ls); return -1; }
    *a = socket(AF_INET, SOCK_STREAM, 0);
    if (*a == INVALID_SOCKET) { closesocket(ls); return -1; }
    if (connect(*a, (struct sockaddr *)&sa, sizeof sa)) { closesocket(*a); closesocket(ls); return -1; }
    *b = accept(ls, NULL, NULL);
    closesocket(ls);
    if (*b == INVALID_SOCKET) { closesocket(*a); return -1; }
    return 0;
}

/* AFD does not make a loopback byte readable synchronously with the send: wait until the
   kernel reports the socket readable BEFORE a pass whose verdict depends on it, so what the
   check asserts is whether that pass LOOKED, never whether the byte had arrived yet. */
static int
wait_readable(SOCKET s) {
    fd_set rs; struct timeval tv; tv.tv_sec = 1; tv.tv_usec = 0;
    FD_ZERO(&rs); FD_SET(s, &rs);
    return select(0, &rs, NULL, NULL, &tv) == 1;
}

/* ---- 1. plain EV_READ through wepoll ---- */
static int rd_hit, rd_revents;
static void rd_cb(struct ev_loop *l, ev_io *w, int r) { (void)w; rd_revents = r; rd_hit = 1; ev_break(l, EVBREAK_ALL); }
static void test_read(void) {
    rd_hit = 0; rd_revents = 0;
    SOCKET a, b;
    if (tcp_pair(&a, &b)) { SKIP("wepoll EV_READ", "loopback pair failed"); return; }
    struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
    ev_io w; ev_io_init_sock(&w, rd_cb, b, EV_READ); ev_io_start(l, &w);
    OK(ev_io_count(l) == 1 && w.fd >= 0 && (SOCKET)w.handle == b,
       "ev_io_start on a native SOCKET acquires a registry fd and keeps the handle");
    send(a, "x", 1, 0);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 3.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(rd_hit == 1 && DELIVERED(rd_revents, EV_READ), "wepoll delivers EV_READ on a native SOCKET (no EV_ERROR)");
    OK(ev_io_count(l) == 1, "and the watcher is still active afterwards: it was delivered to, not killed");
    ev_io_stop(l, &w); ev_loop_destroy(l);
    closesocket(a); closesocket(b);
}

/* ---- 2. the interest-set modification reaches the backend ---- */
static int mod_phase, mod_write_seen, mod_error, mod_use_cycle;
static void mod_cb(struct ev_loop *l, ev_io *w, int r) {
    if (r & EV_ERROR) { mod_error = 1; ev_break(l, EVBREAK_ALL); return; }
    if (mod_phase == 0 && (r & EV_READ)) {
        char buf[8]; recv((SOCKET)w->handle, buf, sizeof buf, 0);
        mod_phase = 1;
        /* Widen the interest set on a LIVE watcher -- the historical bug: this
           re-registration never reached wepoll, so EV_WRITE never arrived. */
        if (mod_use_cycle) {
            ev_io_stop(l, w);
            ev_io_set_sock(w, w->handle, EV_READ | EV_WRITE);
            ev_io_start(l, w);
        } else
            ev_io_modify(l, w, EV_READ | EV_WRITE);
        return;
    }
    if (mod_phase == 1 && (r & EV_WRITE)) { mod_write_seen = 1; ev_break(l, EVBREAK_ALL); }
}
static void modify_once(int use_cycle, const char *name) {
    mod_phase = 0; mod_write_seen = 0; mod_error = 0; mod_use_cycle = use_cycle;
    SOCKET a, b;
    if (tcp_pair(&a, &b)) { SKIP(name, "loopback pair failed"); return; }
    struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
    ev_io w; ev_io_init_sock(&w, mod_cb, b, EV_READ); ev_io_start(l, &w);
    send(a, "x", 1, 0);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 3.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(mod_write_seen == 1 && !mod_error, name);
    ev_io_stop(l, &w); ev_loop_destroy(l);
    closesocket(a); closesocket(b);
}
static void test_modify_regression(void) {
    modify_once(0, "widening a live watcher's interest set with ev_io_modify reaches wepoll (the 87bb2e03 regression)");
    modify_once(1, "widening it through stop / ev_io_set_sock / start reaches wepoll too");
}

/* ---- 3. half-close surfaces as EV_READ + recv()==0 ---- */
static int hup_eof, hup_error;
static void hup_cb(struct ev_loop *l, ev_io *w, int r) {
    if (r & EV_ERROR) { hup_error = 1; ev_break(l, EVBREAK_ALL); return; }
    char buf[8];
    int  n = recv((SOCKET)w->handle, buf, sizeof buf, 0);
    if (n == 0) { hup_eof = 1; ev_break(l, EVBREAK_ALL); }
}
static void test_halfclose(void) {
    hup_eof = 0; hup_error = 0;
    SOCKET a, b;
    if (tcp_pair(&a, &b)) { SKIP("half-close", "loopback pair failed"); return; }
    struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
    ev_io w; ev_io_init_sock(&w, hup_cb, b, EV_READ); ev_io_start(l, &w);
    shutdown(a, SD_SEND);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 3.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(hup_eof == 1 && !hup_error, "peer half-close arrives as EV_READ with recv() == 0 (RDHUP path)");
    ev_io_stop(l, &w); ev_loop_destroy(l);
    closesocket(a); closesocket(b);
}

/* ---- 4. sixty-four concurrent watchers ---- */
#define NPAIR 64
static int  many_seen, many_error;
static void many_cb(struct ev_loop *l, ev_io *w, int r) {
    if (r & EV_ERROR) { ++many_error; ev_break(l, EVBREAK_ALL); return; }
    char buf[8]; recv((SOCKET)w->handle, buf, sizeof buf, 0);
    ev_io_stop(l, w);
    if (++many_seen == NPAIR) ev_break(l, EVBREAK_ALL);
}
static void test_many_sockets(void) {
    many_seen = 0; many_error = 0;
    SOCKET as[NPAIR], bs[NPAIR];
    static ev_io ws[NPAIR];
    int made = 0;
    for (; made < NPAIR; ++made)
        if (tcp_pair(&as[made], &bs[made])) break;
    if (made < NPAIR) {
        for (int i = 0; i < made; ++i) { closesocket(as[i]); closesocket(bs[i]); }
        SKIP("64 concurrent watchers", "could not build all loopback pairs");
        return;
    }
    struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
    for (int i = 0; i < NPAIR; ++i) {
        ev_io_init_sock(&ws[i], many_cb, bs[i], EV_READ);
        ev_io_start(l, &ws[i]);
        send(as[i], "y", 1, 0);
    }
    ev_timer wd; ev_timer_init(&wd, wd_cb, 5.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(many_seen == NPAIR && many_error == 0, "64 concurrent SOCKET watchers all fire (registry scales)");
    ev_loop_destroy(l);
    for (int i = 0; i < NPAIR; ++i) { closesocket(as[i]); closesocket(bs[i]); }
}

/* ---- 5. a listener watcher fires on connect ---- */
static int acc_hit, acc_error;
static void acc_cb(struct ev_loop *l, ev_io *w, int r) {
    if (r & EV_ERROR) { acc_error = 1; ev_break(l, EVBREAK_ALL); return; }
    SOCKET c = accept((SOCKET)w->handle, NULL, NULL);
    if (c != INVALID_SOCKET) { acc_hit = 1; closesocket(c); }
    ev_break(l, EVBREAK_ALL);
}
static void test_accept(void) {
    acc_hit = 0; acc_error = 0;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK); sa.sin_port = 0;
    int len = sizeof sa;
    if (ls == INVALID_SOCKET || bind(ls, (struct sockaddr *)&sa, sizeof sa) ||
        listen(ls, 1) || getsockname(ls, (struct sockaddr *)&sa, &len)) {
        if (ls != INVALID_SOCKET) closesocket(ls);
        SKIP("listener watcher", "listen setup failed");
        return;
    }
    struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
    ev_io w; ev_io_init_sock(&w, acc_cb, ls, EV_READ); ev_io_start(l, &w);
    SOCKET c = socket(AF_INET, SOCK_STREAM, 0);
    connect(c, (struct sockaddr *)&sa, sizeof sa);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 3.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(acc_hit == 1 && !acc_error, "EV_READ on a listening SOCKET fires on connect");
    ev_io_stop(l, &w); ev_loop_destroy(l);
    closesocket(c); closesocket(ls);
}

/* ---- 6. EVRUN_NOPOLL: the embedder owns the io cadence (QB-191) ---- */
static int nopoll_hits, nopoll_error;
static void nopoll_cb(struct ev_loop *l, ev_io *w, int r) {
    (void)l;
    if (r & EV_ERROR) { ++nopoll_error; return; }
    char buf[8];
    recv((SOCKET)w->handle, buf, sizeof buf, 0); /* drain, so the byte is counted once */
    ++nopoll_hits;
}
static void test_nopoll_socket(void) {
    SOCKET a, b;
    if (tcp_pair(&a, &b)) { SKIP("EVRUN_NOPOLL over a readable SOCKET", "loopback pair failed"); return; }
    struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
    ev_io w; ev_io_init_sock(&w, nopoll_cb, b, EV_READ); ev_io_start(l, &w);
    OK(*ev_io_count_addr(l) == 1, "the inline io count follows ev_io_start on a SOCKET");
    nopoll_hits = 0; nopoll_error = 0;
    send(a, "x", 1, 0);
    if (!wait_readable(b)) { SKIP("EVRUN_NOPOLL over a readable SOCKET", "loopback byte not readable within 1 s"); }
    else {
        const unsigned int fed0 = *ev_io_fed_addr(l);
        ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
        OK(nopoll_hits == 0 && nopoll_error == 0 && *ev_io_fed_addr(l) == fed0,
           "a readable SOCKET is NOT delivered by a NOWAIT|NOPOLL pass: wepoll was not asked, the fed count did not move");
        ev_run(l, EVRUN_NOWAIT);
        OK(nopoll_hits == 1 && nopoll_error == 0 && *ev_io_fed_addr(l) == fed0 + 1,
           "the next NOWAIT pass without the flag delivers it, and the fed count says the poll found one fd");
        ev_run(l, EVRUN_NOWAIT);
        OK(*ev_io_fed_addr(l) == fed0 + 1, "a poll that finds nothing leaves the fed count alone");
        send(a, "y", 1, 0);
        {
            ev_timer wd; ev_timer_init(&wd, wd_cb, 3.0, 0.0); ev_timer_start(l, &wd);
            ev_run(l, EVRUN_ONCE | EVRUN_NOPOLL);
            ev_timer_stop(l, &wd);
        }
        OK(nopoll_hits == 2 && nopoll_error == 0, "a blocking pass ignores the flag: with a SOCKET to wait on, the IOCP wait is the wake");
    }
    ev_io_stop(l, &w); ev_loop_destroy(l);
    closesocket(a); closesocket(b);
}

/* ---- 7. several watchers on one SOCKET: a stop keeps the others registered (QB-317) ----
   A SOCKET may carry several ev_io watchers; they share its registry fd and ANFD, and fd_reify
   tells wepoll only the AGGREGATE mask, and only when it changes. ev_io_stop deleted the socket's
   wepoll registration unconditionally: stopping one of two READ watchers left the aggregate READ,
   fd_reify saw nothing to change, and the survivor stayed active in the loop and unknown to wepoll
   -- no event, ever. The same desynchronisation took the last watcher stopped and started again
   (no ev_io_set) before the next pass: the registration was gone, the mask unchanged, nothing
   re-added it. Every verdict is a NEW byte sent after the stop, readable before the run, delivered
   under a 2 s watchdog; the callbacks only count (two of them reading one byte could block) and the
   round drains afterwards. A narrowed aggregate (READ|WRITE -> READ) is fd_reify's to MOD, and is
   kept as the control that worked before. The final stop's eager DEL stays: case 2's
   stop / set / start covers it. */
static int dw_hits[2], dw_error, dw_want;
static void dw_cb(struct ev_loop *l, ev_io *w, int r) {
    int i = (int) (intptr_t) w->data;
    if (r & EV_ERROR) { dw_error = 1; ev_break(l, EVBREAK_ALL); return; }
    if (r & EV_READ) ++dw_hits[i];
    if ((!(dw_want & 1) || dw_hits[0]) && (!(dw_want & 2) || dw_hits[1])) ev_break(l, EVBREAK_ALL);
}
/* One byte from a to b, then a blocking run until every watcher in `want` (bit i = dw watcher i)
   has seen EV_READ or the watchdog fires; returns 0 when b was readable before the run. */
static int dw_round(struct ev_loop *l, SOCKET a, SOCKET b, int want) {
    char     buf[8];
    ev_timer wd;
    dw_hits[0] = dw_hits[1] = 0; dw_error = 0; dw_want = want;
    send(a, "x", 1, 0);
    if (!wait_readable(b)) return -1;
    ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    ev_timer_stop(l, &wd);
    recv(b, buf, 1, 0); /* drain: b was readable, so this cannot block */
    return 0;
}
static void test_shared_socket(void) {
    SOCKET a, b;
    if (tcp_pair(&a, &b)) { SKIP("several watchers on one SOCKET", "loopback pair failed"); return; }
    {
        struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
        ev_io wa, wb;
        ev_io_init_sock(&wa, dw_cb, b, EV_READ); wa.data = (void *) (intptr_t) 0; ev_io_start(l, &wa);
        ev_io_init_sock(&wb, dw_cb, b, EV_READ); wb.data = (void *) (intptr_t) 1; ev_io_start(l, &wb);
        OK(dw_round(l, a, b, 3) == 0 && dw_hits[0] && dw_hits[1] && !dw_error && wa.fd == wb.fd,
           "two READ watchers on one SOCKET share its registry fd and both see a byte through wepoll");
        ev_io_stop(l, &wa);
        OK(dw_round(l, a, b, 2) == 0 && dw_hits[1] && !dw_error && ev_is_active(&wb),
           "after one of them stops, the other still sees the next byte: the shared registration was not deleted under it (QB-317)");
        ev_io_stop(l, &wb);
        ev_loop_destroy(l);
    }
    {
        struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
        ev_io wa, wb;
        ev_io_init_sock(&wa, dw_cb, b, EV_WRITE); wa.data = (void *) (intptr_t) 0; ev_io_start(l, &wa);
        ev_io_init_sock(&wb, dw_cb, b, EV_READ);  wb.data = (void *) (intptr_t) 1; ev_io_start(l, &wb);
        ev_run(l, EVRUN_NOWAIT);                 /* registered as READ|WRITE */
        ev_io_stop(l, &wa);
        OK(dw_round(l, a, b, 2) == 0 && dw_hits[1] && !dw_error,
           "control: when the stop narrows the aggregate (READ|WRITE -> READ), the survivor still sees the next byte");
        ev_io_stop(l, &wb);
        ev_loop_destroy(l);
    }
    {
        struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
        ev_io wc;
        ev_io_init_sock(&wc, dw_cb, b, EV_READ); wc.data = (void *) (intptr_t) 0; ev_io_start(l, &wc);
        dw_round(l, a, b, 1);                    /* registered and delivered once */
        ev_io_stop(l, &wc);                      /* the last watcher: the eager DEL ... */
        ev_io_start(l, &wc);                     /* ... and back before any pass, without ev_io_set_sock */
        OK(dw_round(l, a, b, 1) == 0 && dw_hits[0] && !dw_error,
           "the last watcher stopped and started again before the next pass still sees the next byte: the eager DEL is re-added (QB-317)");
        ev_io_stop(l, &wc);
        ev_loop_destroy(l);
    }
    closesocket(a); closesocket(b);
}

/* ---- 8. a destroyed loop keeps none of its socket watchers (Huly QB-1246) ----
 * ev_loop_destroy detaches the ev_io watchers still started on it: each reads inactive, and gives back the
 * reference it held on the process-wide fd registry, as ev_io_stop does last -- its fd reads -1. A stop that comes
 * after the loop then returns before it reads freed memory or releases the registry slot a second time, and the
 * same socket is watched again on another loop. Through qev 5.2 the watchers stayed "active" with their registry fd, and
 * the late stop wrote into the freed loop (test-loops.c holds the other watcher families). */
static int dds_hits;
static void dds_cb(struct ev_loop *l, ev_io *w, int r) { (void)w; if (DELIVERED(r, EV_READ)) ++dds_hits; ev_break(l, EVBREAK_ALL); }
static void test_destroy_detaches_sockets(void) {
    SOCKET a, b;
    if (tcp_pair(&a, &b)) { SKIP("a destroyed loop keeps none of its socket watchers", "loopback pair failed"); return; }
    struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
    ev_io r1, r2, wa;
    ev_io_init_sock(&r1, dds_cb, b, EV_READ); ev_io_start(l, &r1);
    ev_io_init_sock(&r2, dds_cb, b, EV_READ); ev_io_start(l, &r2); /* two watchers on one socket: one registry fd, two references */
    ev_io_init_sock(&wa, dds_cb, a, EV_READ); ev_io_start(l, &wa);
    ev_run(l, EVRUN_NOWAIT); /* wepoll learns the sockets */
    OK(r1.fd >= 0 && r1.fd == r2.fd && wa.fd >= 0 && ev_io_count(l) == 3, "three socket watchers hold their registry fds before the loop is destroyed");
    ev_loop_destroy(l); /* `l` dangles from here */
    OK(!ev_is_active(&r1) && !ev_is_active(&r2) && !ev_is_active(&wa), "the socket watchers left on a destroyed loop read inactive");
    OK(r1.fd == -1 && r2.fd == -1 && wa.fd == -1, "and gave their registry fds back, as ev_io_stop does");
    if (ev_is_active(&r1) || ev_is_active(&r2) || ev_is_active(&wa)) { closesocket(a); closesocket(b); return; } /* a stop now would write into the freed loop */
    ev_io_stop(l, &r1); ev_io_stop(l, &r2); ev_io_stop(l, &wa); /* late: each returns at once */
    l = ev_loop_new(EVBACKEND_EPOLL);
    dds_hits = 0;
    ev_io_start(l, &r1); /* the same watcher, the same socket, another loop: the registry hands it a fd again */
    send(a, "x", 1, 0);
    (void) wait_readable(b);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 3.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(dds_hits == 1 && r1.fd >= 0, "a detached socket watcher starts again on a new loop and is delivered to");
    ev_io_stop(l, &r1); ev_timer_stop(l, &wd); ev_loop_destroy(l);
    closesocket(a); closesocket(b);
}

/* ---- 9. a watcher stopped on a SOCKET: the next blocking pass makes one wait and ends at its timer (qb Huly
   QB-1283) ----
   On Linux epoll_modify() ignores a removal: a stopped descriptor that stays ready stays in the kernel's set, the next
   wait returned at once with its event, fed to nobody, and the loop ended the pass there (test-loops' legs).
   Over wepoll ev_io_stop() takes the LAST watcher's socket out of the set at once (QB-317, ev.c's ev_io_stop()), so no
   stale event reaches the backend: one wait per pass, where a socket kept in the set has its event answered by
   ev_epoll.c's wait made again -- two (QB-317's removal deleted, this case reads two). Asserted here, ten passes each,
   one EVRUN_ONCE with a 100 ms timer after the watcher on a loopback TCP pair was stopped -- its byte told before the
   stop and left unread (SR_TOLD); a byte that arrives after the stop, the backend's poll submitted before it (SR_LATE);
   a QUIET socket (SR_QUIET); and, as the baseline, a pass that watched no socket (SR_NONE): one wait per pass (the
   loop's release callback counts them), none returned at once, and the timer FIRED in its pass. Formerly a
   pass could end before its timer was due -- after a byte arrived on the stopped socket, the baseline too:
   GetQueuedCompletionStatusEx returned before its time-out (seen up to 9.3 ms early on a 100 ms one, the mechanism not
   established), and wepoll took that for its deadline. wepoll's port_wait() now waits again, after any return that
   brought no event, until the performance counter reaches its deadline -- inside the loop's one wait. What its waits
   made again add is printed, each leg's median against the baseline's; and each leg's median is BOUNDED, under
   SR_MEDIAN_BOUND_MS: the baseline waits through the same port_wait(), so only an absolute bound sees a
   wait that goes past its deadline. 160 ms is the timer's 100, a system tick (15.6 ms) for the call's own granularity
   and one for a wait made again -- which asks at most a millisecond more than is left --, and 28 ms for a loaded host:
   the runs that set it read every pass between 101.7 and 128.6 ms (1600 a compiler, MSVC and clang-cl), and a wait
   to twice its deadline reads about 200. qev's Windows builds have no select backend (CMakeLists.txt). */
#define SR_MEDIAN_BOUND_MS 160.0
enum { SR_NONE, SR_QUIET, SR_TOLD, SR_LATE };
static int  sr_told, sr_error, sr_waits, sr_fired;
static void sr_cb(struct ev_loop *l, ev_io *w, int r) { (void)l; (void)w; if (r & EV_ERROR) ++sr_error; else ++sr_told; }
static void sr_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void)l; (void)w; (void)r; ++sr_fired; }
static void sr_on_release(struct ev_loop *l) { (void)l; ++sr_waits; }
static double sr_seconds(void) {
    LARGE_INTEGER frequency, count;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&count);
    return (double)count.QuadPart / (double)frequency.QuadPart;
}
/* one pass with a 100 ms timer after a watcher on a socket was stopped -- a byte sent after the stop (SR_LATE), told
   once and its byte left unread (SR_TOLD), nothing to read (SR_QUIET) -- or with no watcher ever started (SR_NONE, the
   baseline): 1 and *took, *waits, *fired (the timer's calls in the pass); under 0 when the case could not be set up.
   The timer counts from the loop's time, so *took does from a reading made just before it: a host that stops the
   thread between the two takes nothing off the pass */
static int sr_pass(int mode, double *took, int *waits, int *fired) {
    SOCKET a, b;
    if (tcp_pair(&a, &b)) return -1;
    struct ev_loop *l = ev_loop_new(EVBACKEND_EPOLL);
    if (!l || ev_backend(l) != EVBACKEND_EPOLL) { if (l) ev_loop_destroy(l); closesocket(a); closesocket(b); return -2; }
    int r = 1;
    sr_told = sr_error = 0;
    ev_io w; ev_io_init_sock(&w, sr_cb, b, EV_READ);
    if (mode != SR_NONE) ev_io_start(l, &w);
    if (mode == SR_TOLD) {
        send(a, "x", 1, 0);
        if (!wait_readable(b)) r = -3;
        for (int i = 0; r == 1 && i < 2000 && sr_told == 0 && sr_error == 0; ++i) { /* told once: through the port */
            ev_run(l, EVRUN_NOWAIT);
            if (sr_told == 0) Sleep(1);
        }
        if (r == 1 && (sr_told != 1 || sr_error)) r = -4;
    } else
        ev_run(l, EVRUN_NOWAIT); /* the backend learns it, its poll submitted: nothing to read yet */
    if (r == 1) {
        if (mode != SR_NONE) ev_io_stop(l, &w); /* the last watcher: out of wepoll's set at once (QB-317) */
        if (mode == SR_LATE) { /* after the stop: a set that kept the socket would tell it; the stop cancelled it */
            send(a, "x", 1, 0);
            if (!wait_readable(b)) r = -3;
        }
    }
    if (r == 1) {
        ev_timer t;
        ev_timer_init(&t, sr_timer_cb, 0.1, 0.0);
        sr_waits = sr_fired = 0;
        ev_set_loop_release_cb(l, sr_on_release, 0);
        double const began = sr_seconds();
        ev_now_update(l);
        ev_timer_start(l, &t);
        ev_run(l, EVRUN_ONCE);
        *took = sr_seconds() - began;
        ev_set_loop_release_cb(l, 0, 0);
        *waits = sr_waits;
        *fired = sr_fired;
        ev_timer_stop(l, &t);
        if (sr_told != (mode == SR_TOLD ? 1 : 0) || sr_error) r = -4; /* a stopped watcher told, or killed */
    }
    if (ev_is_active(&w)) ev_io_stop(l, &w);
    ev_loop_destroy(l);
    closesocket(a); closesocket(b);
    return r;
}
static int sr_compare(const void *x, const void *y) {
    double const a = *(const double *)x, b = *(const double *)y;
    return a < b ? -1 : a > b;
}
#define SR_RUNS 10
static void test_stopped_readable_socket(void) {
    static char const *const leg[] = {"no socket watched (the baseline)", "a watcher stopped on a QUIET socket",
                                      "a watcher stopped on a SOCKET whose byte it was told, left unread",
                                      "a watcher stopped on a SOCKET, a byte arriving after the stop"};
    double took[4][SR_RUNS];
    int    at_once[4] = {0}, unfired[4] = {0}, waits_min[4], waits_max[4] = {0}, setup = 1, again = 0;
    char   text[640];
    for (int m = 0; m < 4; ++m) waits_min[m] = 1 << 30;
    for (int i = 0; i < SR_RUNS && setup == 1; ++i)
        for (int m = SR_LATE; m >= SR_NONE && setup == 1; --m) { /* interleaved: a drift of the host meets every leg */
            int waits = 0, fired = 0;
            for (;;) { /* made again, ten times in all: the host stopped the thread for the timer's whole 100 ms, and left no wait */
                setup = sr_pass(m, &took[m][i], &waits, &fired);
                if (setup != 1 || waits || !fired || took[m][i] < 0.1 || again == 10) break;
                printf("  NOTE  wepoll: %s: no wait, the 100 ms timer due before it (%.1f ms): made again, %d of 10\n", leg[m], took[m][i] * 1e3, ++again);
            }
            if (setup != 1) break;
            if (took[m][i] < 0.05) ++at_once[m];
            if (fired == 0) ++unfired[m];
            if (waits < waits_min[m]) waits_min[m] = waits;
            if (waits > waits_max[m]) waits_max[m] = waits;
        }
    if (setup != 1) {
        snprintf(text, sizeof text, "wepoll: a watcher stopped on a SOCKET: the case could not be set up (%d: -1 pair, -2 loop, -3 byte, -4 told)", setup);
        OK(0, text);
        return;
    }
    for (int m = 0; m < 4; ++m) qsort(took[m], SR_RUNS, sizeof took[m][0], sr_compare);
    for (int m = SR_LATE; m >= SR_NONE; --m) {
        snprintf(text, sizeof text, "wepoll: %s: the next blocking pass makes one wait and ends at its 100 ms timer, fired (%d of %d passes ended with the timer unfired, %d at once; the pass %.1f / %.1f / %.1f ms min / median / max, %d to %d waits; %+.1f ms at the median against the baseline; the median under %.0f ms)",
                 leg[m], unfired[m], SR_RUNS, at_once[m], took[m][0] * 1e3, took[m][SR_RUNS / 2] * 1e3, took[m][SR_RUNS - 1] * 1e3, waits_min[m], waits_max[m],
                 (took[m][SR_RUNS / 2] - took[SR_NONE][SR_RUNS / 2]) * 1e3, SR_MEDIAN_BOUND_MS);
        OK(unfired[m] == 0 && at_once[m] == 0 && waits_min[m] == 1 && waits_max[m] == 1 && took[m][SR_RUNS / 2] * 1e3 < SR_MEDIAN_BOUND_MS, text);
    }
}

int main(void) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        printf("FAIL WSAStartup\n");
        return 1;
    }
    printf("qev wepoll coverage (ev %d.%d, backends=0x%x)\n",
           ev_version_major(), ev_version_minor(), ev_supported_backends());
    if (!(ev_supported_backends() & EVBACKEND_EPOLL)) {
        printf("FAIL wepoll/epoll backend unavailable\n");
        WSACleanup();
        return 1;
    }
    struct ev_loop *probe = ev_loop_new(EVBACKEND_EPOLL);
    if (!probe || ev_backend(probe) != EVBACKEND_EPOLL) {
        printf("FAIL explicit wepoll/epoll loop selected another backend\n");
        if (probe) ev_loop_destroy(probe);
        WSACleanup();
        return 1;
    }
    ev_loop_destroy(probe);

    test_read();
    test_modify_regression();
    test_halfclose();
    test_many_sockets();
    test_accept();
    test_nopoll_socket();
    test_shared_socket();
    test_destroy_detaches_sockets();
    test_stopped_readable_socket();

    printf("\n== wepoll: %d run, %d failed, %d skipped ==\n", g_run, g_fail, g_skip);
    WSACleanup();

    /* Twenty-five checks are unconditional on Windows (read 3, modify 2, half-close 1,
       64 pairs 1, accept 1, NOPOLL 5, shared socket 4, the destroyed loop 4, a watcher stopped on a socket 4 -- the
       first five cases' checks measured nothing until QB-194, see the header); a run that skipped its way to zero
       measured nothing and must not read as a pass. */
    if (g_run < 25) {
        printf("== FAIL: only %d checks ran; all 25 are unconditional on Windows ==\n", g_run);
        return 1;
    }
    return g_fail ? 1 : 0;
}

#else  /* !_WIN32 */
/* Never registered by CMake off Windows; this stub only keeps a stray compile honest. */
#include <stdio.h>
int main(void) {
    printf("wepoll is Windows-only; this binary should not have been built here\n");
    return 1;
}
#endif
