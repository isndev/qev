/*
 * qev — event-loop mechanics test.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 *
 * The watcher test proves each watcher FAMILY fires; this file proves the LOOP
 * around them behaves: multi-loop isolation, timer ordering and repeat drift,
 * priorities, the README's "NULL if unavailable" backend promise, ev_now
 * bookkeeping, manual event feeding, a real fork(), an ev_async_send from a
 * second thread, a thousand concurrent timers, and on Linux the io_uring and aio
 * backends' own contracts (descriptor 0, a loop handed between threads, every
 * allocation returned at teardown). Same harness discipline as
 * test-watchers.c: every loop is driven under a watchdog so a hang is a
 * failure, families the build profile removed SKIP instead of failing to
 * compile, and the suite refuses to report success when fewer than its
 * unconditional checks ran.
 */
#include <qev/ev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <signal.h>

#ifndef _WIN32
# include <errno.h>
# include <fcntl.h>
# include <netinet/in.h>
# include <pthread.h>
# include <sys/socket.h>
# include <sys/time.h>
# include <sys/types.h>
# include <sys/wait.h>
# include <unistd.h>
# include <time.h>
static void msleep(int ms) { struct timespec ts = { ms / 1000, (ms % 1000) * 1000L * 1000L }; nanosleep(&ts, NULL); }
#else
# include <windows.h>
static void msleep(int ms) { Sleep((DWORD) ms); }
#endif
#if defined(__linux__) && EV_USE_EPOLL_PWAIT2
# include <errno.h>
# include <sys/epoll.h>
#endif
#if defined(__linux__) && EV_USE_LINUXAIO
# include <linux/aio_abi.h>
# include <sys/syscall.h>
#endif
#ifdef __linux__
# include <sys/resource.h>
#endif
/* the refused-call cases put a seccomp filter on a process of their own: where the kernel's headers describe one */
#if defined(__linux__) && defined(__has_include)
# if __has_include(<linux/seccomp.h>) && __has_include(<linux/filter.h>)
#  include <linux/filter.h>
#  include <linux/seccomp.h>
#  include <stddef.h>
#  include <sys/epoll.h>
#  include <sys/prctl.h>
#  include <sys/syscall.h>
#  include <sys/timerfd.h>
#  define QEV_TEST_SECCOMP 1
# endif
#endif

static int g_fail = 0, g_run = 0, g_skip = 0;
#define OK(cond, name)   do { ++g_run; if (cond) printf("  PASS  %s\n", (name)); else { printf("  FAIL  %s\n", (name)); ++g_fail; } } while (0)
#define SKIP(name, why)  do { ++g_skip; printf("  SKIP  %s (%s)\n", (name), (why)); } while (0)
/* A timed case is made again only when its own pass ran past its bound, read on the loop's clock by the thread that made
   it: a host that stops the thread does that, and no reading tells it from a pass that is late. So many tries at most,
   and a line for each: a defect is one at every try. A pass that kept its bound is judged at once, whatever it did. */
static int made_again(const char *what, int *tries, int most, ev_tstamp took, ev_tstamp bound) {
    if (took < bound || ++*tries >= most) return 0;
    printf("  NOTE  %s: try %d of %d: %.4f s, not under %.3f s: made again\n", what, *tries, most, (double) took, (double) bound);
    return 1;
}

static void wd_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; ev_break(l, EVBREAK_ALL); }
static void stop_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; ev_break(l, EVBREAK_ALL); }

/* io_uring's ring teardown queues task work on every thread that used the ring, and it interrupts the wait that thread
   is in when it arrives, 10 to 50 ms later, if the kernel does not restart it -- epoll_wait and io_getevents return
   EINTR, and the pass ends there, as libev's does. By construction the MAIN thread never uses a ring: every io_uring
   leg and case runs on a thread of its own, joined before the next check, and the loops it embeds elsewhere are never
   io_uring's. A helper's own waits are its io_uring loop's, made before the ring is torn down -- and
   io_uring's wait is poll(2), which the kernel restarts. SIGALRM is blocked here while a helper runs, so that a signal
   meant for it reaches it; a leg that wants one unblocks it for its own window (qb Huly QB-1283).
   Should the thread not be made, the check runs here, said. */
#ifdef __linux__
struct own_thread_call { void (*fn)(void *); void *arg; };
static void *own_thread_main(void *p) {
    struct own_thread_call *c = (struct own_thread_call *) p;
    c->fn(c->arg);
    return NULL;
}
static void on_own_thread(void (*fn)(void *), void *arg, const char *what) {
    struct own_thread_call c = { fn, arg };
    pthread_t              t;
    sigset_t               alarm, old;
    sigemptyset(&alarm); sigaddset(&alarm, SIGALRM);
    pthread_sigmask(SIG_BLOCK, &alarm, &old);
    if (pthread_create(&t, NULL, own_thread_main, &c) != 0) {
        pthread_sigmask(SIG_SETMASK, &old, NULL);
        printf("  NOTE  %s: no thread of its own could be made, run on this one\n", what);
        fn(arg);
        return;
    }
    pthread_join(t, NULL);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
}
/* a case of its own, on a thread of its own */
struct own_case { void (*test)(void); };
static void run_own_case(void *p) { ((struct own_case *) p)->test(); }
static void on_own_thread_case(void (*test)(void), const char *what) {
    struct own_case c = { test };
    on_own_thread(run_own_case, &c, what);
}
#endif

/* ---- two loops do not share watchers ---- */
static int iso_a, iso_b;
static void iso_a_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; iso_a = 1; ev_break(l, EVBREAK_ALL); }
static void iso_b_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; iso_b = 1; ev_break(l, EVBREAK_ALL); }
static void test_multi_loop_isolation(void) {
    iso_a = iso_b = 0;
    struct ev_loop *a = ev_loop_new(EVFLAG_AUTO);
    struct ev_loop *b = ev_loop_new(EVFLAG_AUTO);
    ev_timer ta; ev_timer_init(&ta, iso_a_cb, 0.01, 0.0); ev_timer_start(a, &ta);
    ev_timer tb; ev_timer_init(&tb, iso_b_cb, 0.001, 0.0); ev_timer_start(b, &tb);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(a, &wd);
    ev_run(a, 0);
    OK(iso_a == 1 && iso_b == 0, "multi-loop isolation (running A never fires B's watchers)");
    ev_run(b, EVRUN_ONCE); /* waits for what is left of its millisecond: A's 10 ms, counted from before B was made, may leave some */
    OK(iso_b == 1, "B's due watcher fires only when B is run");
    ev_timer_stop(b, &tb);
    ev_loop_destroy(a);
    ev_loop_destroy(b);
}

/* ---- expiry order follows deadlines ---- */
static int order_seq[4], order_n;
static void order_cb1(struct ev_loop *l, ev_timer *w, int r) { (void)l; (void)w; (void)r; if (order_n < 4) order_seq[order_n++] = 1; }
static void order_cb2(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; if (order_n < 4) order_seq[order_n++] = 2; ev_break(l, EVBREAK_ALL); }
static void test_timer_ordering(void) {
    order_n = 0; memset(order_seq, 0, sizeof(order_seq));
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer t2; ev_timer_init(&t2, order_cb2, 0.06, 0.0); ev_timer_start(l, &t2);
    ev_timer t1; ev_timer_init(&t1, order_cb1, 0.01, 0.0); ev_timer_start(l, &t1);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(order_n == 2 && order_seq[0] == 1 && order_seq[1] == 2,
       "timer expiry order follows deadlines, not start order");
    ev_loop_destroy(l);
}

/* ---- a repeating timer neither stalls nor runs away ---- */
static int    rep_count;
static double rep_t0;
static void rep_cb(struct ev_loop *l, ev_timer *w, int r) {
    (void)w; (void)r;
    if (++rep_count >= 5) ev_break(l, EVBREAK_ALL);
}
static void test_timer_repeat(void) {
    rep_count = 0;
    rep_t0 = ev_time(); /* before the loop is made: the timer counts from the time the loop read then */
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer t; ev_timer_init(&t, rep_cb, 0.01, 0.01); ev_timer_start(l, &t);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 5.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    double elapsed = ev_time() - rep_t0;
    /* 5 ticks of 10ms: >= 40ms proves it did not fire in a burst, and the watchdog
       already bounds the other side. The lower bound is the assertion that matters --
       a timer that fires immediately five times is broken in a way wall-clock load
       cannot excuse. */
    OK(rep_count == 5 && elapsed >= 0.04, "repeating timer paces its ticks (5 x 10ms took >= 40ms)");
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
}

/* ---- ev_timer_again re-arms from the repeat value ---- */
static int again_hits;
static void again_cb(struct ev_loop *l, ev_timer *w, int r) {
    (void)r;
    if (++again_hits == 1) { w->repeat = 0.01; ev_timer_again(l, w); }
    else ev_break(l, EVBREAK_ALL);
}
static void test_timer_again(void) {
    again_hits = 0;
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    /* One-shot: the second callback is impossible unless again actually arms it. */
    ev_timer t; ev_timer_init(&t, again_cb, 0.01, 0.0); ev_timer_start(l, &t);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(again_hits == 2, "ev_timer_again re-arms from the repeat interval");
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
}

/* ---- pending callbacks are invoked in priority order ---- */
static int prio_seq[2], prio_n;
static void prio_hi_cb(struct ev_loop *l, ev_timer *w, int r) { (void)l; (void)w; (void)r; if (prio_n < 2) prio_seq[prio_n++] = 1; }
static void prio_lo_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; if (prio_n < 2) prio_seq[prio_n++] = 2; ev_break(l, EVBREAK_ALL); }
static void test_priorities(void) {
    prio_n = 0;
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    /* Same deadline; started low-priority FIRST so start order argues against us. */
    ev_timer lo; ev_timer_init(&lo, prio_lo_cb, 0.02, 0.0); ev_set_priority(&lo, EV_MINPRI); ev_timer_start(l, &lo);
    ev_timer hi; ev_timer_init(&hi, prio_hi_cb, 0.02, 0.0); ev_set_priority(&hi, EV_MAXPRI); ev_timer_start(l, &hi);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(prio_n == 2 && prio_seq[0] == 1 && prio_seq[1] == 2,
       "same-tick callbacks run highest priority first");
    ev_loop_destroy(l);
}

/* ---- the README's promise: ev_loop_new(unavailable backend) == NULL ---- */
static void test_backend_unavailable(void) {
    unsigned int have = ev_supported_backends();
    unsigned int all[] = {EVBACKEND_SELECT, EVBACKEND_POLL, EVBACKEND_EPOLL,
                          EVBACKEND_KQUEUE, EVBACKEND_DEVPOLL, EVBACKEND_PORT};
    unsigned int absent = 0;
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i)
        if (!(have & all[i])) { absent = all[i]; break; }
    if (!absent) { SKIP("unavailable backend returns NULL", "every probed backend is supported here"); return; }
    struct ev_loop *l = ev_loop_new(absent);
    OK(l == NULL, "ev_loop_new(unsupported backend) returns NULL, not a fallback");
    if (l) ev_loop_destroy(l);
}

/* ---- ev_now moves only when the loop updates it ---- */
static void test_now_update(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_tstamp before = ev_now(l);
    ev_timer wd; ev_timer_init(&wd, stop_cb, 0.03, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    ev_tstamp after = ev_now(l);
    OK(after > before, "ev_now advances across a blocking run");
    ev_loop_destroy(l);
}

/* ---- ev_iteration counts loop turns ---- */
static void test_iteration_count(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    unsigned int before = ev_iteration(l);
    ev_timer wd; ev_timer_init(&wd, stop_cb, 0.02, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(ev_iteration(l) > before, "ev_iteration increments per loop turn");
    ev_loop_destroy(l);
}

/* ---- ev_break_state: the break the loop holds, and when an ev_run takes it ---- */
static int bs_in_cb, bs_after_pass, bs_after_inner;
static void bs_one_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; ev_break(l, EVBREAK_ONE); bs_in_cb = ev_break_state(l); }
static void bs_all_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; ev_break(l, EVBREAK_ALL); }
/* a handler of an outer run: asks a break of that run, then makes one nested pass, which forgets it */
static void bs_pass_cb(struct ev_loop *l, ev_timer *w, int r) {
    (void)w; (void)r;
    ev_break(l, EVBREAK_ONE);
    ev_run(l, EVRUN_NOWAIT);
    bs_after_pass = ev_break_state(l);
    ev_break(l, EVBREAK_ONE); /* said again: this is what ends the outer run */
}
/* a handler of an outer run: opens an inner run that a break of EVERY run ends */
static void bs_inner_cb(struct ev_loop *l, ev_timer *w, int r) {
    ev_timer all;
    (void)w; (void)r;
    ev_timer_init(&all, bs_all_cb, 0.001, 0.0); ev_timer_start(l, &all);
    ev_run(l, 0);
    bs_after_inner = ev_break_state(l);
}
static void test_break_state(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer t, keep;
    OK(ev_break_state(l) == EVBREAK_CANCEL, "ev_break_state: a fresh loop holds no break");
    ev_break(l, EVBREAK_ONE);
    OK(ev_break_state(l) == EVBREAK_ONE, "ev_break_state: a break asked outside any run is held");
    ev_run(l, EVRUN_NOWAIT);
    OK(ev_break_state(l) == EVBREAK_CANCEL, "ev_break_state: the next ev_run clears it as it begins");
    /* a far timer from here on: every run below ends by a break, never for want of a watcher */
    ev_timer_init(&keep, stop_cb, 3600.0, 0.0); ev_timer_start(l, &keep);

    bs_in_cb = -1;
    ev_timer_init(&t, bs_one_cb, 0.001, 0.0); ev_timer_start(l, &t);
    ev_run(l, 0);
    OK(bs_in_cb == EVBREAK_ONE, "ev_break_state: EVBREAK_ONE is held from the ev_break to the end of the run");
    OK(ev_break_state(l) == EVBREAK_CANCEL, "ev_break_state: the run that ends on EVBREAK_ONE resets it");

    bs_after_pass = -1;
    ev_timer_init(&t, bs_pass_cb, 0.001, 0.0); ev_timer_start(l, &t);
    ev_run(l, 0);
    OK(bs_after_pass == EVBREAK_CANCEL, "ev_break_state: a nested pass makes the loop forget a break asked of the outer run");

    bs_after_inner = -1;
    ev_timer_init(&t, bs_inner_cb, 0.001, 0.0); ev_timer_start(l, &t);
    ev_run(l, 0);
    OK(bs_after_inner == EVBREAK_ALL, "ev_break_state: EVBREAK_ALL outlives the nested run it ended, for the outer one");
    OK(ev_break_state(l) == EVBREAK_ALL, "ev_break_state: and the outer one, until the next ev_run begins");
    ev_run(l, EVRUN_NOWAIT);
    OK(ev_break_state(l) == EVBREAK_CANCEL, "ev_break_state: which clears it");
    ev_timer_stop(l, &keep);
    ev_loop_destroy(l);
}

/* ---- ev_active_count follows start / unref / stop / one-shot expiry ---- */
static void test_active_count(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    OK(ev_active_count(l) == 0 && ev_pending_count(l) == 0, "fresh loop: no active, no pending watcher");
    ev_timer a, b;
    ev_timer_init(&a, stop_cb, 3600.0, 0.0); ev_timer_start(l, &a);
    ev_timer_init(&b, stop_cb, 0.001, 0.0);  ev_timer_start(l, &b);
    OK(ev_active_count(l) == 2, "two started timers: ev_active_count == 2");
    ev_unref(l);
    OK(ev_active_count(l) == 1, "ev_unref lowers it: an unreferenced watcher does not keep the loop alive");
    ev_ref(l);
    ev_run(l, 0);                         /* b (1 ms, one-shot) fires, auto-stops and breaks the loop */
    OK(ev_active_count(l) == 1, "a one-shot timer that fired is no longer active");
    ev_timer_stop(l, &a);
    OK(ev_active_count(l) == 0, "stopping the last watcher brings it back to 0");
    ev_feed_event(l, &a, EV_CUSTOM);      /* pending on an INACTIVE watcher is still pending */
    OK(ev_pending_count(l) == 1 && ev_active_count(l) == 0, "a fed event on a stopped watcher is pending, not active");
    ev_clear_pending(l, &a);
    ev_loop_destroy(l);
}

/* ---- ev_active_count_addr / ev_pending_count_addr alias the counters for the loop's life ---- */
static void test_count_addr(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    const int *active  = ev_active_count_addr(l);
    const int *pending = ev_pending_count_addr(l);
    int pri, sum;
    OK(active && pending && *active == 0, "fresh loop: both addresses are valid and active reads 0");
    ev_timer a, b;
    ev_timer_init(&a, stop_cb, 3600.0, 0.0); ev_timer_start(l, &a);
    ev_timer_init(&b, stop_cb, 3600.0, 0.0); ev_timer_start(l, &b);
    OK(*active == 2 && (unsigned) *active == ev_active_count(l), "two started timers: *active == 2 == ev_active_count");
    ev_feed_event(l, &a, EV_CUSTOM);
    for (sum = 0, pri = 0; pri < EV_NUMPRI; ++pri) sum += pending[pri];
    OK(sum == 1 && (unsigned) sum == ev_pending_count(l), "a fed event: the EV_NUMPRI entries sum to ev_pending_count == 1");
    ev_run(l, EVRUN_NOWAIT);              /* delivers it (stop_cb breaks); the addresses survive the run */
    for (sum = 0, pri = 0; pri < EV_NUMPRI; ++pri) sum += pending[pri];
    OK(sum == 0 && *active == 2, "after the run: nothing pending, both timers still active, same addresses");
    ev_timer_stop(l, &a); ev_timer_stop(l, &b);
    ev_unref(l);
    OK(*active == -1 && ev_active_count(l) == 0, "an unpaired ev_unref reads -1 raw where ev_active_count clamps to 0");
    ev_ref(l);
    OK(*active == 0, "ev_ref restores 0");
    ev_loop_destroy(l);
}

/* ---- ev_io_count: the fd watchers a backend poll is for; none -> a poll that would not block is skipped ---- */
static int tick_fired;
static void tick_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; ++tick_fired; ev_break(l, EVBREAK_ALL); }
#ifndef _WIN32
static void io_noop_cb(struct ev_loop *l, ev_io *w, int r) { (void)l; (void)w; (void)r; }
#endif
static void test_io_count(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer t;
    OK(ev_io_count(l) == 0, "fresh loop: no ev_io watcher");
    ev_timer_init(&t, tick_cb, 0.0, 0.0); ev_timer_start(l, &t);   /* already expired when the run begins */
    OK(ev_io_count(l) == 0 && ev_active_count(l) == 1, "a timer is not an ev_io: io_count stays 0 while it is active");
    tick_fired = 0;
    ev_run(l, EVRUN_NOWAIT);              /* no fd and no wait: the backend poll is skipped -- the timer must fire anyway */
    OK(tick_fired == 1, "a timers-only EVRUN_NOWAIT pass fires the expired timer without a backend poll");
    {                                     /* a blocking wait with no fd IS the sleep: kept, not skipped */
        /* A timer counts from the loop's time, which is the pass's above: the line that pass's row writes took up to
           400 ms on a busy disk, and the 5 ms were over before the timer was started. The loop's time is read again
           here, after `began`: from there the 5 ms are whole, on the loop's own clock, whatever the host does. */
        ev_tstamp began = ev_clock_now(), took;
        int       passes = 0;
        ev_now_update(l);
        ev_timer_init(&t, tick_cb, 0.005, 0.0); ev_timer_start(l, &t);
        tick_fired = 0;
        /* ONE blocking pass normally fires it, but a wait of whole milliseconds against a finer clock can
           return a hair before the deadline and leave the timer for the next pass (seen once on a hosted
           Windows VM): what is asserted is the sleep, not the wait's rounding -- so pass until it fired. A wait
           that is skipped makes thousands of passes of the 5 ms. */
        do { ev_run(l, EVRUN_ONCE); ++passes; took = ev_clock_now() - began; } while (tick_fired == 0 && took < 1.0);
        OK(tick_fired == 1 && took >= 0.005 && passes <= 10, "a timers-only blocking run still sleeps until the timer fires");
    }
#ifndef _WIN32
    {
        int   fds[2];
        ev_io w;
        if (pipe(fds) == 0) {
            ev_io_init(&w, io_noop_cb, fds[0], EV_READ); ev_io_start(l, &w);
            OK(ev_io_count(l) == 1, "a started ev_io counts");
            ev_io_start(l, &w);
            OK(ev_io_count(l) == 1, "starting it a second time counts it once");
            ev_io_stop(l, &w);
            OK(ev_io_count(l) == 0, "stopping it brings the count back to 0");
            ev_io_stop(l, &w);
            OK(ev_io_count(l) == 0, "stopping it a second time does not go below 0");
            close(fds[0]); close(fds[1]);
        } else {
            SKIP("ev_io_count follows ev_io_start / ev_io_stop", "pipe() failed");
        }
    }
#endif
    ev_loop_destroy(l);
}

/* ---- ev_feed_event delivers without any real readiness ---- */
static int fed;
static void fed_cb(struct ev_loop *l, ev_timer *w, int r) {
    (void)w;
    if (r & EV_CUSTOM) { fed = 1; ev_break(l, EVBREAK_ALL); }
    else ev_break(l, EVBREAK_ALL); /* the 3600s deadline would be a hang without the feed */
}
static void test_feed_event(void) {
    fed = 0;
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer t; ev_timer_init(&t, fed_cb, 3600.0, 0.0); ev_timer_start(l, &t);
    ev_feed_event(l, &t, EV_CUSTOM);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(fed == 1, "ev_feed_event delivers EV_CUSTOM with no real readiness");
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
}

/* ---- stopping a never-started watcher is a safe no-op ---- */
static void test_stop_inactive(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer t; ev_timer_init(&t, wd_cb, 1.0, 0.0);
    ev_timer_stop(l, &t); /* never started */
    OK(!ev_is_active(&t), "ev_timer_stop on a never-started watcher is a no-op");
    ev_loop_destroy(l);
}

/* ---- a destroyed loop keeps none of its watchers (Huly QB-1246) ----
 * ev_loop_destroy detaches every watcher still started on the loop or pending in it: each reads inactive and not
 * pending, a stop that comes after the loop returns before it reads freed memory, a signal the loop watched is back
 * to its default action, and the watcher starts again on another loop -- a timer with the delay it had left. Until
 * and including qev 5.2 the loop left them "active" and a late stop wrote into the freed loop -- under AddressSanitizer the stops below
 * are a heap-use-after-free there, which is why a failed state check returns before them. The loop's OWN watchers are
 * not detached: its wake pipe is still closed with it (the descriptors are counted). Run on the backend the build
 * picks, then on every other backend this build and this kernel have; each run asserts the backend it came up on.
 * No cleanup watcher here: ev_loop_destroy invokes what is pending when it runs them, and the two fed timers must
 * reach the detach still pending (the default-loop case below holds the cleanup watcher). */
static int dd_timer_fired, dd_io_fired, dd_cleanup_ran;
static int dd_left; /* watchers a destroyed loop left started: the other backends are not run on top of them */
static void dd_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; ++dd_timer_fired; ev_break(l, EVBREAK_ALL); }
#ifndef _WIN32
static void dd_io_cb(struct ev_loop *l, ev_io *w, int r) { (void)w; (void)r; ++dd_io_fired; ev_break(l, EVBREAK_ALL); }
/* the descriptors the process has open: the count moves when one leaks (the lowest free one does not always: a
   backend that closes its own fd leaves that number free while a leak sits above it) */
static int dd_open_fds(void) { int n = 0; for (int fd = 0; fd < 1024; ++fd) n += fcntl(fd, F_GETFD) != -1; return n; }
#endif
#if EV_PERIODIC_ENABLE
static void dd_periodic_cb(struct ev_loop *l, ev_periodic *w, int r) { (void)l; (void)w; (void)r; }
#endif
#if EV_ASYNC_ENABLE
static void dd_async_cb(struct ev_loop *l, ev_async *w, int r) { (void)l; (void)w; (void)r; }
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
static void dd_signal_cb(struct ev_loop *l, ev_signal *w, int r) { (void)l; (void)w; (void)r; }
#endif
#if EV_STAT_ENABLE
static void dd_stat_cb(struct ev_loop *l, ev_stat *w, int r) { (void)l; (void)w; (void)r; }
#endif
#if EV_IDLE_ENABLE
static void dd_idle_cb(struct ev_loop *l, ev_idle *w, int r) { (void)l; (void)w; (void)r; }
#endif
#if EV_PREPARE_ENABLE
static void dd_prepare_cb(struct ev_loop *l, ev_prepare *w, int r) { (void)l; (void)w; (void)r; }
#endif
#if EV_CHECK_ENABLE
static void dd_check_cb(struct ev_loop *l, ev_check *w, int r) { (void)l; (void)w; (void)r; }
#endif
#if EV_FORK_ENABLE
static void dd_fork_cb(struct ev_loop *l, ev_fork *w, int r) { (void)l; (void)w; (void)r; }
#endif
#if EV_CLEANUP_ENABLE
static void dd_cleanup_cb(struct ev_loop *l, ev_cleanup *w, int r) { (void)l; (void)w; (void)r; ++dd_cleanup_ran; }
#endif
#if EV_CHILD_ENABLE && !defined(_WIN32)
static void dd_child_cb(struct ev_loop *l, ev_child *w, int r) { (void)l; (void)w; (void)r; }
#endif
#define DD_LEFT(w) (ev_is_active(w) || ev_is_pending(w))
static void destroy_detaches_on(unsigned int flag, const char *backend) {
    char            name[200];
    int             left = 0, watchers = 4;
    ev_timer        t_active, t_repeat, t_pending, t_both;
#ifndef _WIN32
    const int       fd_before = dd_open_fds();
#endif
    struct ev_loop *l = ev_loop_new(flag);
    if (!l) { snprintf(name, sizeof name, "%s: a destroyed loop keeps none of its watchers", backend); SKIP(name, "the backend is not available on this host"); return; }
    snprintf(name, sizeof name, "%s: the loop came up on the backend asked for (0x%x)", backend, ev_backend(l));
    OK((flag & EVBACKEND_MASK) ? ev_backend(l) == (flag & EVBACKEND_MASK) : (ev_backend(l) & ev_supported_backends()) != 0, name);
    ev_timer_init(&t_active, dd_timer_cb, 5., 0.);  ev_timer_start(l, &t_active);
    ev_timer_init(&t_repeat, dd_timer_cb, 5., 7.);  ev_timer_start(l, &t_repeat);
    ev_timer_init(&t_pending, dd_timer_cb, 5., 0.); /* never started: pending only, the state of an expired one-shot */
    ev_timer_init(&t_both, dd_timer_cb, 6., 0.);    ev_timer_start(l, &t_both); /* started AND pending */
#ifndef _WIN32
    int   fds[2] = {-1, -1};
    ev_io io_read, io_read2, io_write;
    if (pipe(fds) != 0) { OK(0, "pipe() for the io watchers"); ev_loop_destroy(l); return; }
    ev_io_init(&io_read, dd_io_cb, fds[0], EV_READ);   ev_io_start(l, &io_read);
    ev_io_init(&io_read2, dd_io_cb, fds[0], EV_READ);  ev_io_start(l, &io_read2); /* two watchers on one fd: a list of two */
    ev_io_init(&io_write, dd_io_cb, fds[1], EV_WRITE); ev_io_start(l, &io_write);
    watchers += 3;
#endif
#if EV_ASYNC_ENABLE
    ev_async as; ev_async_init(&as, dd_async_cb); ev_async_start(l, &as); ++watchers; /* creates the loop's wake pipe */
    ev_async_send(l, &as);
#endif
#ifndef _WIN32
    dd_io_fired = 0;
    ev_run(l, EVRUN_NOWAIT); /* the backend learns the fds; the write watcher fires and breaks */
    snprintf(name, sizeof name, "%s: the write watcher fired on the loop before it is destroyed", backend);
    OK(dd_io_fired >= 1, name);
#endif
    ev_feed_event(l, &t_pending, EV_TIMER); /* fed after the pass: still pending when the loop goes */
    ev_feed_event(l, &t_both, EV_TIMER);
#if EV_PERIODIC_ENABLE
    ev_periodic per; ev_periodic_init(&per, dd_periodic_cb, 0., 3600., 0); ev_periodic_start(l, &per); ++watchers;
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
    sigset_t  mask_before; sigprocmask(SIG_SETMASK, NULL, &mask_before); /* a signalfd loop blocks the signal it watches */
    ev_signal sg; ev_signal_init(&sg, dd_signal_cb, SIGUSR2); ev_signal_start(l, &sg); ++watchers;
    if (flag & EVFLAG_SIGNALFD) { /* without this, "not left blocked" below holds of a loop that never blocked it */
        sigset_t mask_during; sigprocmask(SIG_SETMASK, NULL, &mask_during);
        snprintf(name, sizeof name, "%s: the loop watches the signal through a signalfd: it blocked it", backend);
        OK(!sigismember(&mask_before, SIGUSR2) && sigismember(&mask_during, SIGUSR2), name);
    }
#endif
#if EV_STAT_ENABLE
    ev_stat st; ev_stat_init(&st, dd_stat_cb, ".", 0.); ev_stat_start(l, &st); ++watchers;
#endif
#if EV_IDLE_ENABLE
    ev_idle idl; ev_idle_init(&idl, dd_idle_cb); ev_idle_start(l, &idl); ++watchers;
#endif
#if EV_PREPARE_ENABLE
    ev_prepare prep; ev_prepare_init(&prep, dd_prepare_cb); ev_prepare_start(l, &prep); ++watchers;
#endif
#if EV_CHECK_ENABLE
    ev_check chk; ev_check_init(&chk, dd_check_cb); ev_check_start(l, &chk); ++watchers;
#endif
#if EV_FORK_ENABLE
    ev_fork frk; ev_fork_init(&frk, dd_fork_cb); ev_fork_start(l, &frk); ++watchers;
#endif
#if EV_EMBED_ENABLE && !defined(_WIN32)
    /* a loop embedded in this one, where the host has an embeddable backend: its watcher holds an io, a prepare and a
       fork watcher of its own on the outer loop, and the detach reaches it through its prepare watcher */
    ev_embed        emb;
    unsigned int    embeddable = ev_embeddable_backends() & ev_supported_backends();
    struct ev_loop *inner;
    if (flag != EVBACKEND_IOURING) /* an io_uring loop only on io_uring's own leg, on a thread of its own */
        embeddable &= ~(unsigned int) EVBACKEND_IOURING;
    inner = embeddable ? ev_loop_new(embeddable) : 0;
    if (inner && !(ev_backend(inner) & ev_embeddable_backends())) { ev_loop_destroy(inner); inner = 0; }
    if (inner) { ev_embed_init(&emb, 0, inner); ev_embed_start(l, &emb); ++watchers; }
#endif
    snprintf(name, sizeof name, "%s: two fed timers are pending before the loop is destroyed", backend);
    OK(ev_is_pending(&t_pending) && ev_is_pending(&t_both), name);

    ev_loop_destroy(l); /* `l` dangles from here: it is handed to the stops below, as a late destructor hands it */

    left += DD_LEFT(&t_active) + DD_LEFT(&t_repeat) + DD_LEFT(&t_pending) + DD_LEFT(&t_both);
#ifndef _WIN32
    left += DD_LEFT(&io_read) + DD_LEFT(&io_read2) + DD_LEFT(&io_write);
#endif
#if EV_PERIODIC_ENABLE
    left += DD_LEFT(&per);
#endif
#if EV_ASYNC_ENABLE
    left += DD_LEFT(&as);
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
    left += DD_LEFT(&sg);
#endif
#if EV_STAT_ENABLE
    left += DD_LEFT(&st);
#endif
#if EV_IDLE_ENABLE
    left += DD_LEFT(&idl);
#endif
#if EV_PREPARE_ENABLE
    left += DD_LEFT(&prep);
#endif
#if EV_CHECK_ENABLE
    left += DD_LEFT(&chk);
#endif
#if EV_FORK_ENABLE
    left += DD_LEFT(&frk);
#endif
#if EV_EMBED_ENABLE && !defined(_WIN32)
    if (inner) left += DD_LEFT(&emb);
#endif
    snprintf(name, sizeof name, "%s: none of the %d watchers left on a destroyed loop reads active or pending (%d do)", backend, watchers, left);
    OK(left == 0, name);
    if (left) { /* a stop now would read and write the freed loop, and the signal is still that loop's */
        dd_left = left;
#ifndef _WIN32
        close(fds[0]); close(fds[1]);
#endif
#if EV_EMBED_ENABLE && !defined(_WIN32)
        if (inner) ev_loop_destroy(inner);
#endif
        return;
    }

    /* the late stops: each read the freed loop until ev_loop_destroy detached its watchers */
    ev_timer_stop(l, &t_active); ev_timer_stop(l, &t_repeat); ev_timer_stop(l, &t_pending); ev_timer_stop(l, &t_both);
#ifndef _WIN32
    ev_io_stop(l, &io_read); ev_io_stop(l, &io_read2); ev_io_stop(l, &io_write);
#endif
#if EV_PERIODIC_ENABLE
    ev_periodic_stop(l, &per);
#endif
#if EV_ASYNC_ENABLE
    ev_async_stop(l, &as);
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
    ev_signal_stop(l, &sg);
    {
        /* a loop watches a signal through a handler or, with a signalfd, by blocking it: both must be given back */
        sigset_t mask_after; sigprocmask(SIG_SETMASK, NULL, &mask_after);
        snprintf(name, sizeof name, "%s: the signal the destroyed loop watched is back to its default action, and not left blocked", backend);
        OK(signal(SIGUSR2, SIG_DFL) == SIG_DFL && (sigismember(&mask_before, SIGUSR2) || !sigismember(&mask_after, SIGUSR2)), name);
    }
#endif
#if EV_STAT_ENABLE
    ev_stat_stop(l, &st);
#endif
#if EV_IDLE_ENABLE
    ev_idle_stop(l, &idl);
#endif
#if EV_PREPARE_ENABLE
    ev_prepare_stop(l, &prep);
#endif
#if EV_CHECK_ENABLE
    ev_check_stop(l, &chk);
#endif
#if EV_FORK_ENABLE
    ev_fork_stop(l, &frk);
#endif
#if EV_EMBED_ENABLE && !defined(_WIN32)
    if (inner) { ev_embed_stop(l, &emb); ev_loop_destroy(inner); } /* the embedded loop is its own: it outlived the outer one */
#endif

    /* a detached watcher is a stopped one: it starts again on another loop. The repeating timer is started as it
       is -- no ev_timer_set -- and has the delay it had left: the detach made its deadline relative again, as
       ev_timer_stop does. */
    l = ev_loop_new(flag);
    dd_timer_fired = dd_io_fired = 0;
    if (l) {
        ev_tstamp left_s;
        ev_timer  wd; ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
        ev_timer_start(l, &t_repeat);
        left_s = ev_timer_remaining(l, &t_repeat);
        ev_timer_stop(l, &t_repeat);
        snprintf(name, sizeof name, "%s: a detached timer started again as it is has the delay it had left (%.3f s of 5)", backend, left_s);
        OK(left_s > 3. && left_s < 5.5, name);
        ev_timer_set(&t_active, 0.001, 0.); ev_timer_start(l, &t_active);
        ev_run(l, 0); /* the timer fires and breaks, or the write watcher does */
        if (!dd_timer_fired) ev_run(l, 0);
#ifndef _WIN32
        ev_io_start(l, &io_write); /* fires and breaks */
        if (!dd_io_fired) ev_run(l, 0);
        ev_io_stop(l, &io_write);
#endif
        ev_timer_stop(l, &t_active); ev_timer_stop(l, &wd);
        ev_loop_destroy(l);
    }
    snprintf(name, sizeof name, "%s: a detached timer, stopped late, starts again on a new loop and fires", backend);
    OK(dd_timer_fired >= 1, name);
#ifndef _WIN32
    snprintf(name, sizeof name, "%s: a detached io watcher, stopped late, starts again on a new loop and fires", backend);
    OK(dd_io_fired >= 1, name);
    close(fds[0]); close(fds[1]);
# if EV_ASYNC_ENABLE
    /* the loop's own wake pipe was not detached with the user's watchers: ev_loop_destroy still closed it */
    snprintf(name, sizeof name, "%s: two loops created and destroyed with watchers on them leak no descriptor", backend);
    OK(dd_open_fds() == fd_before, name);
# endif
#endif
}
#ifdef __linux__
struct dd_leg { unsigned int flag; const char *name; };
static void dd_leg_run(void *p) { struct dd_leg *g = (struct dd_leg *) p; destroy_detaches_on(g->flag, g->name); }
#endif
static void test_destroy_detaches(void) {
    static const struct { unsigned int flag; const char *name; } all[] = {
        {EVBACKEND_SELECT, "select"}, {EVBACKEND_POLL, "poll"}, {EVBACKEND_EPOLL, "epoll"}, {EVBACKEND_KQUEUE, "kqueue"},
        {EVBACKEND_PORT, "port"}, {EVBACKEND_LINUXAIO, "linuxaio"}, {EVBACKEND_IOURING, "iouring"},
    };
    unsigned int have = ev_supported_backends();
    destroy_detaches_on(EVFLAG_AUTO, "auto"); /* unconditional: every build has a backend */
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]) && !dd_left; ++i)
        if (have & all[i].flag) {
#ifdef __linux__
            if (all[i].flag == EVBACKEND_IOURING) { /* a ring: on a thread of its own */
                struct dd_leg g = { all[i].flag, all[i].name };
                on_own_thread(dd_leg_run, &g, "iouring: a destroyed loop's watchers");
                continue;
            }
#endif
            destroy_detaches_on(all[i].flag, all[i].name);
        }
#if defined(EV_USE_SIGNALFD) && EV_USE_SIGNALFD && EV_SIGNAL_ENABLE
    /* every run above watched its signal through a handler; this one asks for a signalfd, where the loop BLOCKS the
       signal instead, and the detach must give the mask back */
    if (!dd_left)
        destroy_detaches_on(EVFLAG_AUTO | EVFLAG_SIGNALFD, "auto+signalfd");
#endif
}

/* ---- a pass after a watched descriptor was closed reports what is ready, and waits (qb Huly QB-1283) ----
   A watcher stopped before its descriptor is closed leaves the loop a change for its next pass -- the removal of the
   descriptor's filter --, and that change finds the descriptor gone: no filter on XNU (ENOENT: the close dropped them,
   and a removal looks for no descriptor), no descriptor on FreeBSD and OpenBSD (EBADF), and no filter anywhere once a
   new descriptor took the number (ENOENT). On kqueue a kevent() whose changes met an error returns that error alone,
   neither scanning nor waiting: the pass reported nothing, the writable socket beside it included, and a blocking pass
   returned at once, its timer unfired. Every backend this build has; an unbound datagram socket is never readable here
   and always writable, so a pass reports it exactly once. Where kqueue is built in, its legs must run (a kqueue host
   whose leg skipped would read green). */
#ifndef _WIN32
static int cd_writable, cd_readable, cd_fired, cd_events, cd_restart;
static void cd_write_cb(struct ev_loop *l, ev_io *w, int r) { (void)l; (void)w; (void)r; ++cd_writable; }
static void cd_read_cb(struct ev_loop *l, ev_io *w, int r) {
    ++cd_readable;
    cd_events |= r;
    if ((r & EV_ERROR) && cd_restart) { cd_restart = 0; ev_io_start(l, w); } /* started again as it is: no ev_io_set */
}
static void cd_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void)l; (void)w; (void)r; ++cd_fired; }
/* 1 when every leg ran, 0 when one could not (skipped, reported) */
static int closed_descriptor_pass_on(unsigned int flag, const char *backend) {
    char            name[240];
    ev_io           on_closed, on_ready, again;
    ev_timer        timer;
    int             closed, ready, first, second;
    ev_tstamp       began, took;
    struct ev_loop *l = ev_loop_new(flag);
    if (!l) { snprintf(name, sizeof name, "%s: a pass after a watched descriptor was closed", backend); SKIP(name, "the backend is not available on this host"); return 0; }
    closed = socket(AF_INET, SOCK_DGRAM, 0);
    ready  = socket(AF_INET, SOCK_DGRAM, 0);
    if (closed < 0 || ready < 0) {
        snprintf(name, sizeof name, "%s: a pass after a watched descriptor was closed", backend); SKIP(name, "socket()");
        if (closed >= 0) close(closed);
        if (ready >= 0) close(ready);
        ev_loop_destroy(l);
        return 0;
    }
    cd_writable = cd_readable = cd_fired = cd_events = 0;
    ev_io_init(&on_closed, cd_read_cb, closed, EV_READ); ev_io_start(l, &on_closed);
    ev_io_init(&on_ready, cd_write_cb, ready, EV_WRITE); ev_io_start(l, &on_ready);
    ev_run(l, EVRUN_NOWAIT); /* the backend learns both */
    snprintf(name, sizeof name, "%s: one pass reports the writable socket once", backend);
    OK(cd_writable == 1 && cd_readable == 0, name);
    ev_io_stop(l, &on_closed); /* the filter's removal is left for the next pass ... */
    close(closed);             /* ... which finds the descriptor gone */
    ev_run(l, EVRUN_NOWAIT);
    snprintf(name, sizeof name, "%s: the pass after a watched descriptor was closed still reports the one beside it (%d)", backend, cd_writable);
    OK(cd_writable == 2 && cd_readable == 0, name);
    ev_io_stop(l, &on_ready);
    close(ready);

    /* the number taken again by a socket watched for writing, where the closed one was watched for reading */
    first = socket(AF_INET, SOCK_DGRAM, 0);
    if (first < 0) { snprintf(name, sizeof name, "%s: a closed descriptor's number taken again", backend); SKIP(name, "socket()"); ev_loop_destroy(l); return 0; }
    cd_writable = cd_readable = 0;
    ev_io_init(&on_closed, cd_read_cb, first, EV_READ); ev_io_start(l, &on_closed);
    ev_run(l, EVRUN_NOWAIT); /* the backend learns it for reading */
    ev_io_stop(l, &on_closed);
    close(first);
    second = socket(AF_INET, SOCK_DGRAM, 0); /* POSIX: the lowest free number -- the first one's */
    if (second != first) {
        snprintf(name, sizeof name, "%s: a closed descriptor's number taken again", backend); SKIP(name, "socket() gave another number");
        if (second >= 0) close(second);
        ev_loop_destroy(l);
        return 0;
    }
    ev_io_init(&again, cd_write_cb, second, EV_WRITE); ev_io_start(l, &again);
    ev_run(l, EVRUN_NOWAIT);
    snprintf(name, sizeof name, "%s: a closed descriptor's number taken again for writing is reported writable by the next pass (%d)", backend, cd_writable);
    OK(cd_writable == 1 && cd_readable == 0, name);
    ev_io_stop(l, &again);

    /* a blocking pass after it: nothing ready, a 100 ms timer -- the pass waits for it (the wait is asserted, not the
       firing: a wait may end a hair before its deadline and leave the timer to the next pass) */
    ev_io_init(&on_closed, cd_read_cb, second, EV_READ); ev_io_start(l, &on_closed);
    ev_run(l, EVRUN_NOWAIT); /* the backend learns it */
    ev_io_stop(l, &on_closed);
    close(second);
    /* the stop made, not polled, then 20 ms -- on linux aio the cancel's event, posted by a kernel worker after
       io_cancel returns, is most often in the ring when the blocking pass begins, though nothing here holds that: a
       loaded host may post it mid-sleep, and the pass must wait either way; test-linux-internals makes each order and
       sees it in the ring. kqueue's stale removal still rides the blocking pass's own kevent(),
       io_uring's remove is submitted there too */
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    msleep(20);
    began = ev_time();
    ev_now_update(l); /* the timer counts from now, not from the loop time of the pass above */
    ev_timer_init(&timer, cd_timer_cb, 0.1, 0.); ev_timer_start(l, &timer);
    ev_run(l, EVRUN_ONCE);
    took = ev_time() - began;
    snprintf(name, sizeof name, "%s: a blocking pass after a watched descriptor was closed waits for its timer (%.3f s)", backend, (double) took);
    OK(took >= 0.05, name);
    while (cd_fired == 0 && ev_time() - began < 2.)
        ev_run(l, EVRUN_ONCE);
    ev_timer_stop(l, &timer);

    /* a ready descriptor ends a blocking pass at once: a byte in a pipe before the pass, a 0.5 s timer -- a completion
       that tells something ends io_uring's re-wait */
    {
        int fds[2];
        if (pipe(fds) != 0) { snprintf(name, sizeof name, "%s: a ready descriptor ends a blocking pass", backend); SKIP(name, "pipe()"); ev_loop_destroy(l); return 0; }
        if (write(fds[1], "x", 1) != 1) { snprintf(name, sizeof name, "%s: a ready descriptor ends a blocking pass", backend); SKIP(name, "write()"); close(fds[0]); close(fds[1]); ev_loop_destroy(l); return 0; }
        int tries = 0;
        snprintf(name, sizeof name, "%s: a ready descriptor ends a blocking pass", backend);
        do {
            if (tries) { ev_io_stop(l, &on_closed); ev_timer_stop(l, &timer); }
            cd_readable = cd_fired = cd_events = 0;
            ev_io_init(&on_closed, cd_read_cb, fds[0], EV_READ); ev_io_start(l, &on_closed);
            began = ev_clock_now();
            ev_now_update(l);
            ev_timer_init(&timer, cd_timer_cb, 0.5, 0.); ev_timer_start(l, &timer);
            ev_run(l, EVRUN_ONCE);
            took = ev_clock_now() - began;
        } while (made_again(name, &tries, 3, took, 0.25));
        snprintf(name, sizeof name, "%s: a ready descriptor ends a blocking pass at once (%.3f s)", backend, (double) took);
        OK(cd_readable == 1 && took < 0.25 && cd_fired == 0, name);
        ev_io_stop(l, &on_closed);
        ev_timer_stop(l, &timer);
        close(fds[0]);
        close(fds[1]);
    }

    /* a watcher stopped on a descriptor that stays open and READY: the next blocking pass waits for its timer (qb Huly
       QB-1283). epoll_modify() ignores a removal, so the descriptor stayed in the kernel's set and the
       next wait returned at once with its event, which the backend answered with the removal and fed to nobody: the
       pass ended there, its timer unfired -- once per such stop (upstream libev's). And the same on the list of the
       descriptors epoll refuses (EPERM): a regular file, always ready, made every pass non-blocking while it was on
       it, and the pass after its watcher's stop took it off and ended. A pipe holding a byte, told once and left
       unread; a file holding one octet, at its start (kqueue reports the octets past the offset); a datagram socket
       holding one datagram it sent itself -- the shape of test-wepoll's case on Windows, where epoll is
       wepoll */
    {
        int                fds[2] = { -1, -1 };
        FILE              *file   = tmpfile();
        int const          stored = file ? fileno(file) : -1;
        int const          dgram  = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in at;
        socklen_t          at_len = sizeof at;
        int                i;
        const char        *what[3] = { "a pipe left readable", "a regular file", "a datagram socket left readable" };
        memset(&at, 0, sizeof at);
        at.sin_family      = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (!file || pipe(fds) != 0 || write(fds[1], "x", 1) != 1 || write(stored, "x", 1) != 1 || lseek(stored, 0, SEEK_SET) != 0
            || dgram < 0 || bind(dgram, (struct sockaddr *) &at, sizeof at) != 0 || getsockname(dgram, (struct sockaddr *) &at, &at_len) != 0
            || sendto(dgram, "x", 1, 0, (struct sockaddr *) &at, sizeof at) != 1) {
            snprintf(name, sizeof name, "%s: a watcher stopped on a ready descriptor", backend); SKIP(name, "tmpfile(), pipe(), write(), lseek() or a datagram socket");
            if (fds[0] >= 0) { close(fds[0]); close(fds[1]); }
            if (file) fclose(file);
            if (dgram >= 0) close(dgram);
            ev_loop_destroy(l);
            return 0;
        }
        for (i = 0; i < 3; ++i) {
            cd_readable = cd_fired = cd_events = 0;
            ev_io_init(&on_closed, cd_read_cb, i == 0 ? fds[0] : i == 1 ? stored : dgram, EV_READ); ev_io_start(l, &on_closed);
            ev_run(l, EVRUN_NOWAIT); /* the backend learns it, and tells it: the descriptor stays ready */
            ev_io_stop(l, &on_closed);
            began = ev_time();
            ev_now_update(l);
            ev_timer_init(&timer, cd_timer_cb, 0.1, 0.); ev_timer_start(l, &timer);
            ev_run(l, EVRUN_ONCE);
            took = ev_time() - began;
            snprintf(name, sizeof name, "%s: a blocking pass after a watcher was stopped on %s waits for its timer (%.3f s, told %d before the stop)", backend, what[i], (double) took, cd_readable);
            OK(cd_readable == 1 && took >= 0.05, name);
            while (cd_fired == 0 && ev_time() - began < 2.)
                ev_run(l, EVRUN_ONCE);
            ev_timer_stop(l, &timer);
        }
        close(fds[0]);
        close(fds[1]);
        fclose(file);
        close(dgram);
    }

# ifdef NDEBUG
    /* a pass whose changes killed a descriptor -- a watcher started on a number that is not open, the loop's contract
       broken (a build with assertions stops at it): refused, its watcher stopped and told EV_ERROR -- does not then
       wait the pass's whole timeout before it tells the kill, on every backend (kqueue's retry,
       epoll's wait after its reify, linux aio's wait after a kill at submission all waited). Its callback starts it
       again, as it is, once: the next pass must ask the backend for it again and tell it again without waiting -- the
       reify saw nothing that changed and it stayed active and silent for good on epoll, kqueue, event ports, io_uring
       and linux aio until fd_kill asked for it (poll and select kept it in their sets, and told it
       again) */
    {
        int gone = socket(AF_INET, SOCK_DGRAM, 0);
        if (gone < 0) { snprintf(name, sizeof name, "%s: a killed descriptor told without waiting", backend); SKIP(name, "socket()"); ev_loop_destroy(l); return 0; }
        close(gone);
        ev_tstamp again_took;
        int       tries = 0, told, again_told;
        snprintf(name, sizeof name, "%s: a killed descriptor told without waiting", backend);
        do { /* the pair made again when the slower of the two ran past its bound, and the other did what it must */
            cd_readable = cd_fired = cd_events = 0;
            cd_restart = 1;
            began = ev_clock_now();
            ev_now_update(l);
            ev_timer_init(&timer, cd_timer_cb, 0.5, 0.); ev_timer_start(l, &timer);
            ev_io_init(&on_closed, cd_read_cb, gone, EV_READ); ev_io_start(l, &on_closed);
            ev_run(l, EVRUN_ONCE);
            took = ev_clock_now() - began;
            told = cd_readable == 1 && (cd_events & EV_ERROR) && cd_fired == 0;
            cd_restart = cd_events = 0;
            ev_timer_stop(l, &timer);
            began = ev_clock_now();
            ev_now_update(l);
            ev_timer_set(&timer, 0.5, 0.); ev_timer_start(l, &timer);
            ev_run(l, EVRUN_ONCE);
            again_took = ev_clock_now() - began;
            again_told = cd_readable == 2 && (cd_events & EV_ERROR) && cd_fired == 0;
            ev_io_stop(l, &on_closed);
            ev_timer_stop(l, &timer);
        } while ((told || took >= 0.25) && (again_told || again_took >= 0.25) &&
                 made_again(name, &tries, 3, took > again_took ? took : again_took, 0.25));
        snprintf(name, sizeof name, "%s: a killed descriptor is told EV_ERROR without the pass waiting its timeout (%.3f s)", backend, (double) took);
        OK(told && took < 0.25, name);
        snprintf(name, sizeof name, "%s: started again by its callback, the killed watcher is asked for again and told again at the next pass (%.3f s)", backend, (double) again_took);
        OK(again_told && again_took < 0.25, name);
    }
# endif
    ev_loop_destroy(l);
    return 1;
}
#ifdef __linux__
struct cd_leg { unsigned int flag; const char *name; int ran; };
static void cd_leg_run(void *p) { struct cd_leg *g = (struct cd_leg *) p; g->ran = closed_descriptor_pass_on(g->flag, g->name); }

/* ---- epoll: a removal the kernel refuses ends the pass, its wait not made again (qb Huly QB-1283) ----
   A watcher stopped on a pipe's read end the kernel's set holds, then the descriptor closed while a dup keeps its file
   open -- and, in the second leg, another file put at its number: the set still holds the old file's entry, ready once
   a byte is in the pipe, and its removal is refused (EBADF: the number is closed; ENOENT: the number names a file the
   set never held). The backend answers the event with that removal, and a refused one asks for the kernel's state to
   be made again (postfork): the pass ends there, and the next one rebuilds the set. Were the wait made again -- the
   event fed nothing --, it would return that same event at once, level-triggered and still in the set: a spin to the
   deadline. Counted, not timed: on epoll the loop's release callback runs once per wait -- one as written, thousands
   made again. A pass that made none and ran past its timer's 0.1 s, due before it began (the host stopped the thread),
   shows nothing: the case is made again, three tries at most, and says so. Returns 0 for that, 1 once judged or
   skipped. */
static int  rr_waits;
static void rr_on_release(struct ev_loop *l) { (void) l; ++rr_waits; }
static int refused_removal_on_epoll(int reopened, int tries) {
    char            name[320];
    ev_io           w;
    ev_timer        timer;
    int             fds[2], keep = -1, other = -1, judged;
    ev_tstamp       began, took;
    const char     *what = reopened ? "a file put at its number" : "a dup keeping its file open";
    struct ev_loop *l    = ev_loop_new(EVBACKEND_EPOLL | EVFLAG_NOENV);
    snprintf(name, sizeof name, "epoll: a removal the kernel refuses after %s", what);
    if (!l || ev_backend(l) != EVBACKEND_EPOLL) { SKIP(name, "epoll unavailable at runtime"); if (l) ev_loop_destroy(l); return 1; }
    if (pipe(fds) != 0) { SKIP(name, "pipe()"); ev_loop_destroy(l); return 1; }
    cd_readable = cd_fired = cd_events = 0;
    ev_io_init(&w, cd_read_cb, fds[0], EV_READ); ev_io_start(l, &w);
    ev_run(l, EVRUN_NOWAIT); /* the kernel's set holds it, nothing to read yet */
    ev_io_stop(l, &w);       /* the removal is left to the next pass, which ignores it */
    keep = dup(fds[0]);
    if (reopened)
        other = open("/dev/null", O_RDONLY);
    if (keep < 0 || (reopened && other < 0)) {
        SKIP(name, "dup() or open()");
        if (keep >= 0) close(keep);
        if (other >= 0) close(other);
        close(fds[0]); close(fds[1]); ev_loop_destroy(l); return 1;
    }
    close(fds[0]);
    if ((reopened && dup2(other, fds[0]) != fds[0]) || write(fds[1], "x", 1) != 1) {
        SKIP(name, "dup2() or write()");
        if (reopened) close(fds[0]);
        close(keep); close(fds[1]); if (other >= 0) close(other); ev_loop_destroy(l); return 1;
    }
    rr_waits = 0;
    ev_set_loop_release_cb(l, rr_on_release, 0);
    began = ev_clock_now();
    ev_now_update(l);
    ev_timer_init(&timer, cd_timer_cb, 0.1, 0.); ev_timer_start(l, &timer);
    ev_run(l, EVRUN_ONCE);
    took = ev_clock_now() - began;
    ev_set_loop_release_cb(l, 0, 0);
    snprintf(name, sizeof name, "epoll: a removal the kernel refuses after %s ends the pass, its set to be made again: one wait, never the wait made again on the same event (%d waits, %.3f s)", what, rr_waits, (double) took);
    judged = tries == 3 || rr_waits || took < 0.1;
    if (judged)
        OK(rr_waits == 1 && cd_readable == 0, name);
    else
        printf("  NOTE  epoll: a removal the kernel refuses after %s: try %d of 3: no wait, the 0.1 s timer due before it (%.3f s): made again\n", what, tries, (double) took);
    ev_timer_stop(l, &timer);
    ev_run(l, EVRUN_NOWAIT); /* the next pass makes the set again */
    ev_loop_destroy(l);
    if (reopened) { close(fds[0]); close(other); }
    close(keep);
    close(fds[1]);
    return judged;
}
#endif
static void test_closed_descriptor_pass(void) {
    static const struct { unsigned int flag; const char *name; } all[] = {
        {EVBACKEND_SELECT, "select"}, {EVBACKEND_POLL, "poll"}, {EVBACKEND_EPOLL, "epoll"}, {EVBACKEND_KQUEUE, "kqueue"},
        {EVBACKEND_PORT, "port"}, {EVBACKEND_LINUXAIO, "linuxaio"}, {EVBACKEND_IOURING, "iouring"},
    };
    unsigned int have = ev_supported_backends();
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i)
        if (have & all[i].flag) {
#ifdef __linux__
            if (all[i].flag == EVBACKEND_IOURING) { /* a ring: on a thread of its own */
                struct cd_leg g = { all[i].flag, all[i].name, 0 };
                on_own_thread(cd_leg_run, &g, "iouring: a pass after a watched descriptor was closed");
                continue;
            }
#endif
            int const ran = closed_descriptor_pass_on(all[i].flag, all[i].name);
            if (all[i].flag == EVBACKEND_KQUEUE)
                OK(ran, "kqueue is built in: its closed-descriptor legs ran");
        }
#ifdef __linux__
    if (have & EVBACKEND_EPOLL) {
        int reopened, tries;
        for (reopened = 0; reopened < 2; ++reopened)
            for (tries = 1; !refused_removal_on_epoll(reopened, tries); ++tries) {}
    }
#endif
}

/* ---- a signal while a pass waits (qb Huly QB-1283) ----
   What a signal does to a blocking pass, backend by backend, and under an io collect interval.
   An interrupted wait ends the pass on epoll, poll, io_uring and linux aio, as libev's does: the pass returns, its
   timer unfired, and the embedder's next pass waits again. select and kqueue retry an interrupted wait instead,
   bounded, for the time LEFT to the deadline the wait was sized against: the pass ends at its timer -- each
   interruption re-armed the whole timeout, and a signal of a shorter period kept the wait from completing, the pass
   ending ~255 periods late (7.7 s for these 30 ms). A handler without SA_RESTART, a 0.4 s timer, SIGALRM every 30 ms:
   where the pass ends, the first signal comes at 30 ms and the pass must end well before the timer; where it retries,
   the first comes at 0.26 s, and the pass ends at its timer, never later. On a punctual host the signals then land at
   0.26, 0.29, 0.32, 0.35 and 0.38 s and the next is due at 0.41 s, after the pass: none at the deadline itself --
   armed for 0.25 s, the sixth was due with the timer, and an interruption seen past the deadline is the next leg's
   subject. A host that delivers the first one late moves them all -- the CI's macOS runner had it at
   0.326 s, the fourth then due at 0.416 s --, and the pass still ends at its timer. The last one leaves
   0.02 s, under a period; a whole timeout re-armed at the first interruption, or a deadline taken there, would end the
   pass at 0.66 s or later. And "none left": one signal at 0.10 s whose handler returns only at 0.45 s, the
   interruption seen past the deadline -- one call that does not wait, the pass ending at once with its timer (a time
   left under none is EINVAL there, the loop's ev_syserr).
   And the io collect interval (ev_set_io_collect_interval(), 0.15 s here): ev_run sleeps it before the wait, the
   loop's time left where it was, and the wait that follows is what the clock leaves of the planned one; its deadline
   is the clock read as that wait begins, plus the wait. Four legs.
   (1) One signal 50 ms into the wait that follows the sleep, armed from the loop's release callback as that wait
   begins: it lands inside the wait while the sleep left 50 ms of wait and more -- armed for 0.20 s from the try's
   start it landed before the wait wherever the sleep overran by 50 ms, and the CI's macOS runner's overran by up to
   74 ms; a sleep that left less (one that overran past 0.35 s) has the pass end at its timer before
   the signal, and that try, its signal landing "never", is made again. The retry waits the time left
   and the pass ends at its timer; the loop's time plus the shortened wait was 0.25 s: the retry waited 0.05 s and the
   pass ended there, 0.15 s early, its timer unfired.
   (2) One signal at 0.01 s, in the sleep, which it cuts short: the wait that follows is the 0.39 s left and the pass
   ends at its timer -- the sleep ASKED for was subtracted from the wait, whatever it took: 0.25 s from 0.01 s, the
   pass ended at 0.26 s, its timer unfired.
   (3) That signal with a handler that returns only at 0.35 s: the sleep overran by 0.20 s, the wait that follows is
   the 0.05 s left and the pass ends at its timer -- 0.25 s from 0.35 s, it ended at 0.60 s.
   The signal of (2) and (3) is armed for 10 ms: any landing in the 0.15 s sleep witnesses, and the CI's macOS runner
   delivers a timer signal 50 to 78 ms late -- armed for 50 ms it landed at 0.107 to 0.126 s there, 14 ms under the
   bound of (2), the wait beginning before 0.14 s; at 10 ms that bound has 130 ms, less what the host is late by
   in delivering it.
   (4) io_uring, no signal at all: the timerfd its wait arms is absolute, and armed for the loop's time plus the wait
   it expired at 0.25 s, the sleep's length early, the pass ending there with its timer unfired.
   And io_uring's standing timerfd, no interval and no signal: the backend arms it again only for an
   EARLIER deadline, so a pass an event ended before its timer leaves it armed for that timer's deadline. A first pass
   holds a 0.10 s timer and a readable pipe, and ends at once on the pipe; both are stopped, and the next pass, a 0.4 s
   timer, must end at 0.4 s. The standing timerfd expires at 0.10 s of the first pass, a deadline the second does not
   have: the poll's timeout, the timerfd's completion and the test for waiting again were all read against it, and the
   pass ended there, nothing told and its timer unfired (upstream libev's). Two legs: that deadline still ahead as the
   second pass begins, and already behind it -- 0.15 s spent between the two, the expiry in the ring before the wait.
   linux aio's "interrupted" ends its re-wait on events that tell nothing (it used to wait the time left). The
   loop is made with EVFLAG_NOENV, its backend asserted; SIGALRM is unblocked for the leg's own window,
   its handler installed first, and the thread's mask put back; the pass is timed on the loop's own monotonic
   clock (ev_clock_now()), and the handler notes there where the first signal landed. A try witnesses
   its leg only when that signal landed inside the wait: at or after the try's first release -- the loop's release
   callback (ev_set_loop_release_cb()) runs before a backend's system calls: right before each call that may block on
   select, poll, epoll and linux aio; once per round on kqueue, before its kevent() call and the retries of an
   interrupted one; before every io_uring_enter on io_uring, a submit that does not block included, and before its
   poll() --, the first of a try being where its wait begins, or right before: a signal that landed
   between the arming and the wait interrupted no wait -- and before the leg's bound, since a host may
   deliver a timer signal late: the CI's macOS runner delivered one armed for 30 ms at ~0.095 s, and one armed for
   0.35 s past the 0.4 s timer. Legs (2) and (3) witness the other way round: their signal landed BEFORE the
   first release -- in the sleep --, and, where it is to cut the sleep short, the wait began before 0.14 s. A try that
   did not witness is made again, three tries at most; none witnessing is a failure naming where the last one landed.
   Where the pass retries, that first interruption is enough: it comes at 0.26 s or later, and a whole timeout
   re-armed there, or a deadline taken there, ends the pass at 0.66 s or later. */
/* the leg: the backend's own -- its pass ended, or its wait retried --; a handler outlasting the deadline; and, under
   an io collect interval, a signal in the wait that follows its sleep, one that cuts the sleep short, one whose
   handler makes the sleep overrun */
enum { IW_PLAIN, IW_NONE_LEFT, IW_COLLECT, IW_SLEEP_CUT, IW_SLEEP_OVERRUN };
static volatile sig_atomic_t iw_signals;
static int                   iw_fired;
static volatile ev_tstamp    iw_at;             /* where the first signal landed, on the loop's clock */
static volatile ev_tstamp    iw_burn_until;     /* when the late handler returns: past the deadline, or the sleep */
static ev_tstamp             iw_released;       /* the try's first release, there too: its wait begins (under 0: no) */
static int                   iw_arm_at_release; /* the signal is armed there: 50 ms into the wait, whatever preceded */
static void iw_on_release(struct ev_loop *l) {
    (void) l;
    if (iw_released < 0.) {
        iw_released = ev_clock_now();
        if (iw_arm_at_release) {
            struct itimerval it;
            memset(&it, 0, sizeof it);
            it.it_value.tv_usec = 50000;
            setitimer(ITIMER_REAL, &it, NULL);
        }
    }
}
/* a landing noted on the loop's clock: ev_clock_now() reads clock_gettime, async-signal-safe */
static void iw_note(void) {
    if (iw_signals == 0)
        iw_at = ev_clock_now();
    ++iw_signals;
}
static void iw_on_alarm(int s) { (void) s; iw_note(); }
/* the handler that outlasts the deadline, or the sleep: it returns only at iw_burn_until */
static void iw_on_alarm_late(int s) {
    (void) s;
    iw_note();
    while (ev_clock_now() < iw_burn_until)
        ;
}
static void iw_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; ++iw_fired; }
/* A timer counts from the loop's time, and a host may stop the thread between that reading and the leg's own. So what a
   pass must not be short of is timed from a reading made before the loop's (read_at), what it must not outlast from one
   made after it (began). A stop inside the pass, once its wait is sized, makes that wait end as much later, and no
   reading tells: a pass that ran past its bound is made again, three tries at most -- a defect is one at every try, and
   one whose pass took seconds is judged at once. */
static void interrupted_wait_on(unsigned int flag, const char *backend, int ends_pass, int leg) {
    /* The first signal witnesses only when it landed inside the wait -- at or after the try's first release -- and
       before `need`: where the pass ends, early enough for a pass that ends at once to end under 0.2 s; elsewhere
       before the 0.4 s timer was due. The two legs whose signal is for the collect interval's sleep witness when it
       landed before that release -- and, where the sleep is to be cut short, when the wait began before 0.14 s. */
    int const        none_left = leg == IW_NONE_LEFT, collect = leg == IW_COLLECT;
    int const        cut = leg == IW_SLEEP_CUT, overrun = leg == IW_SLEEP_OVERRUN, in_sleep = cut || overrun;
    ev_tstamp const  need      = ends_pass ? 0.15 : 0.39;
    ev_tstamp const  most      = ends_pass ? 0.2 : overrun ? 0.55 : 0.6; /* the rows' own bounds */
    const char      *what      = none_left ? ", no time left" : collect ? ", under an io collect interval" : cut ? ", cutting an io collect interval's sleep short" : overrun ? ", making an io collect interval's sleep overrun" : "";
    char             name[520], last[128] = "";
    struct sigaction sa, old;
    struct itimerval it, off;
    sigset_t         alarm, mask;
    ev_timer         t;
    ev_tstamp        read_at = 0., began = 0., took = 0., landed = -1., waited = -1.;
    int              tries;
    struct ev_loop  *l = ev_loop_new(flag | EVFLAG_NOENV);
    if (!l) { snprintf(name, sizeof name, "%s: a signal while the pass waits%s", backend, what); SKIP(name, "the backend is not available on this host"); return; }
    if (ev_backend(l) != flag) {
        snprintf(name, sizeof name, "%s: a signal while the pass waits%s: the loop asked for this backend runs on it (%#x)", backend, what, ev_backend(l));
        OK(0, name);
        ev_loop_destroy(l);
        return;
    }
    ev_set_loop_release_cb(l, iw_on_release, 0);
    if (collect || in_sleep)
        ev_set_io_collect_interval(l, 0.15);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = none_left || overrun ? iw_on_alarm_late : iw_on_alarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: the wait is interrupted, not restarted */
    sigaction(SIGALRM, &sa, &old);
    sigemptyset(&alarm); sigaddset(&alarm, SIGALRM);
    pthread_sigmask(SIG_UNBLOCK, &alarm, &mask);
    memset(&it, 0, sizeof it);
    memset(&off, 0, sizeof off);
    /* armed as the try starts -- but the collect leg's, armed by the release callback as its wait begins */
    it.it_value.tv_usec    = none_left ? 100000 : in_sleep ? 10000 : ends_pass ? 30000 : 260000;
    it.it_interval.tv_usec = none_left || in_sleep ? 0 : 30000;
    ev_run(l, EVRUN_NOWAIT); /* the loop's own start-up done before the pass measured */
    for (tries = 1; tries <= 3; ++tries) {
        iw_signals  = 0;
        iw_fired    = 0;
        iw_at       = -1.;
        iw_released = -1.;
        read_at     = ev_clock_now();
        ev_now_update(l);
        ev_timer_init(&t, iw_timer_cb, 0.4, 0.); ev_timer_start(l, &t);
        began             = ev_clock_now();
        iw_burn_until     = began + (overrun ? 0.35 : 0.45);
        iw_arm_at_release = collect;
        if (!collect)
            setitimer(ITIMER_REAL, &it, NULL);
        ev_run(l, EVRUN_ONCE);
        took = ev_clock_now() - began;
        iw_arm_at_release = 0;
        setitimer(ITIMER_REAL, &off, NULL);
        ev_timer_stop(l, &t);
        landed = iw_at < 0. ? -1. : iw_at - began;
        waited = iw_released < 0. ? -1. : iw_released - began;
        if (landed < 0.)
            snprintf(last, sizeof last, "never, the pass %.3f s", (double) took);
        else if (waited < 0.)
            snprintf(last, sizeof last, "at %.3f s, the pass making no wait", (double) landed);
        else if (in_sleep && iw_at >= iw_released)
            snprintf(last, sizeof last, "at %.3f s, not before the wait began at %.3f s", (double) landed, (double) waited);
        else if (cut && waited >= 0.14)
            snprintf(last, sizeof last, "at %.3f s, the wait beginning at %.3f s, not before 0.14 s: no sleep cut short", (double) landed, (double) waited);
        else if (took >= most && took < 2.)
            snprintf(last, sizeof last, "at %.3f s, the pass %.3f s, not under %.2f s", (double) landed, (double) took, (double) most);
        else if (in_sleep)
            break; /* in the sleep: a witness */
        else if (iw_at < iw_released)
            snprintf(last, sizeof last, "at %.3f s, before the wait began at %.3f s", (double) landed, (double) waited);
        else if (landed + began - read_at >= need)
            snprintf(last, sizeof last, "at %.3f s, not before %.2f s", (double) (landed + began - read_at), (double) need);
        else
            break; /* inside the wait: a witness */
        printf("  NOTE  %s: try %d of 3: the signal landed %s: no witness\n", backend, tries, last);
    }
    pthread_sigmask(SIG_SETMASK, &mask, NULL);
    if (tries > 3) {
        snprintf(name, sizeof name, "%s: a signal while the pass waits%s: the signal landed inside the %s, and the pass ended in time, in one of 3 tries (the last %s)", backend, what, in_sleep ? "sleep" : "wait", last);
        OK(0, name);
    } else if (none_left) {
        snprintf(name, sizeof name, "%s: a signal whose handler outlasts the deadline: no time left, one call that does not wait -- the pass ends at once, its 0.4 s timer fired (%.3f s, the signal at %.3f s)", backend, (double) took, (double) landed);
        OK(iw_signals == 1 && took >= 0.45 && took < 0.6 && iw_fired == 1, name); /* the handler's 0.45 s, from began */
    } else if (collect) {
        snprintf(name, sizeof name, "%s: under an io collect interval of 0.15 s, a signal in the wait that follows its sleep is retried for the time left to the deadline taken as that wait began: the pass ends at its 0.4 s timer (%.3f s, the wait from %.3f s, the signal at %.3f s)", backend, (double) took, (double) waited, (double) landed);
        OK(iw_signals == 1 && took + began - read_at >= 0.39 && took < 0.6 && iw_fired == 1, name);
    } else if (cut) {
        snprintf(name, sizeof name, "%s: under an io collect interval of 0.15 s, a signal that cuts its sleep short does not end the pass early -- the wait that follows is what the clock leaves of the planned one: the pass ends at its 0.4 s timer (%.3f s, the signal at %.3f s, the wait from %.3f s)", backend, (double) took, (double) landed, (double) waited);
        OK(iw_signals == 1 && took + began - read_at >= 0.39 && took < 0.6 && iw_fired == 1, name);
    } else if (overrun) {
        snprintf(name, sizeof name, "%s: under an io collect interval of 0.15 s, a sleep that overran -- a signal in it whose handler returns at 0.35 s -- does not end the pass late: the pass ends at its 0.4 s timer (%.3f s, the signal at %.3f s, the wait from %.3f s)", backend, (double) took, (double) landed, (double) waited);
        OK(iw_signals == 1 && took + began - read_at >= 0.39 && took < 0.55 && iw_fired == 1, name);
    } else if (ends_pass) {
        snprintf(name, sizeof name, "%s: a signal while the pass waits ends the pass, its 0.4 s timer unfired (%.3f s, the signal at %.3f s)", backend, (double) took, (double) landed);
        OK(iw_signals >= 1 && took < 0.2 && iw_fired == 0, name);
    } else {
        snprintf(name, sizeof name, "%s: signals while the pass waits, the first at 0.26 s, are retried for the time left to the deadline the wait was sized against: the pass ends at its 0.4 s timer, never later (%.3f s, %d signals, the first at %.3f s)", backend, (double) took, (int) iw_signals, (double) landed);
        OK(iw_signals >= 1 && took + began - read_at >= 0.39 && took < 0.6 && iw_fired == 1, name);
    }
    ev_loop_destroy(l);
    sigaction(SIGALRM, &old, NULL);
}
#ifdef __linux__
/* Under an io collect interval and with no signal at all, a pass ends at its timer: the wait that follows the sleep
   must be armed against the clock read as it begins. The sleep is seen taken -- the first release at 0.14 s or later
   --, or the leg proved nothing (io_uring's absolute timerfd, the one backend whose wait is armed
   absolute; Linux only, as io_uring is). The interval counts from the loop's time, read between read_at and began, so the
   release comes 0.15 s after read_at or later: before 0.14 s of began, 10 ms or more went between those two or the
   sleep was not taken. Made again, three tries at most and each said, when they did, or when the pass ran past its
   bound: interrupted_wait_on() says how it is timed. */
static void collect_interval_pass_on(unsigned int flag, const char *backend) {
    char            name[400];
    ev_timer        t;
    ev_tstamp       read_at = 0., began = 0., took = 0., waited = -1.;
    int             tries = 0;
    struct ev_loop *l = ev_loop_new(flag | EVFLAG_NOENV);
    if (!l) { snprintf(name, sizeof name, "%s: a pass under an io collect interval", backend); SKIP(name, "the backend is not available on this host"); return; }
    if (ev_backend(l) != flag) {
        snprintf(name, sizeof name, "%s: a pass under an io collect interval: the loop asked for this backend runs on it (%#x)", backend, ev_backend(l));
        OK(0, name);
        ev_loop_destroy(l);
        return;
    }
    ev_set_loop_release_cb(l, iw_on_release, 0);
    ev_set_io_collect_interval(l, 0.15);
    ev_run(l, EVRUN_NOWAIT); /* the loop's own start-up done before the pass measured */
    snprintf(name, sizeof name, "%s: a pass under an io collect interval", backend);
    do {
        iw_fired          = 0;
        iw_released       = -1.;
        iw_arm_at_release = 0;
        read_at           = ev_clock_now();
        ev_now_update(l);
        ev_timer_init(&t, iw_timer_cb, 0.4, 0.); ev_timer_start(l, &t);
        began = ev_clock_now();
        ev_run(l, EVRUN_ONCE);
        took = ev_clock_now() - began;
        ev_timer_stop(l, &t);
        waited = iw_released < 0. ? -1. : iw_released - began;
    } while (took < 2. && (waited < 0.14 ? made_again(name, &tries, 3, began - read_at, 0.01) : made_again(name, &tries, 3, took, 0.6)));
    snprintf(name, sizeof name, "%s: under an io collect interval of 0.15 s and with no signal, the pass ends at its 0.4 s timer -- its wait is armed against the clock read as it begins, not the loop's time, which the sleep left behind (%.3f s, the wait from %.3f s)", backend, (double) took, (double) waited);
    OK(waited >= 0.14 && took + began - read_at >= 0.39 && took < 0.6 && iw_fired == 1, name);
    ev_loop_destroy(l);
}
/* A pass after one that left a deadline standing (io_uring's timerfd, armed again only for an earlier
   deadline; Linux only, as io_uring is). The first pass must have ended on the pipe with its 0.10 s timer unfired --
   that is what leaves the timerfd standing --, and the check says where that deadline was as the second pass began:
   a host that stalled between the two makes the leg "ahead" a second leg "behind", said, never a failure; one that
   stalled before the first pass, its 0.10 s gone and its timer fired, left nothing standing, and the leg is made again,
   three tries at most and each said, as it is when the second pass ran past its bound. The pipe's
   byte is read by its callback, so that the descriptor is quiet when its watcher is stopped: the leg is about the
   deadline alone, on any backend (left readable and open, a stopped descriptor ended the next pass at once on epoll,
   which takes a descriptor out of the kernel's set only at the event that follows its stop -- upstream libev's, and
   qev's before its blocking wait was made again after such an event, which the closed-descriptor legs hold). */
static int st_pipe, st_first;
static void st_pipe_cb(struct ev_loop *l, ev_io *w, int r) { char c; (void) l; (void) r; if (read(w->fd, &c, 1) == 1) ++st_pipe; }
static void st_first_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; ++st_first; }
static void standing_deadline_pass_on(unsigned int flag, const char *backend, int behind) {
    char            name[520];
    int             fds[2];
    ev_io           p;
    ev_timer        a, b;
    ev_tstamp       first_at, first_took, began_first = 0., read_at = 0., began = 0., took = 0.;
    int             tries = 0;
    struct ev_loop *l = ev_loop_new(flag | EVFLAG_NOENV);
    snprintf(name, sizeof name, "%s: a pass after one that left a deadline standing, that deadline %s", backend, behind ? "already behind" : "still ahead");
    if (!l) { SKIP(name, "the backend is not available on this host"); return; }
    if (ev_backend(l) != flag || pipe(fds) != 0) { OK(0, name); ev_loop_destroy(l); return; }
    ev_run(l, EVRUN_NOWAIT); /* the loop's own start-up done before the passes measured */
    do {
        (void) !write(fds[1], "x", 1);
        st_pipe = st_first = 0;
        first_at = ev_clock_now();
        ev_now_update(l);
        ev_timer_init(&a, st_first_cb, 0.10, 0.); ev_timer_start(l, &a);
        ev_io_init(&p, st_pipe_cb, fds[0], EV_READ); ev_io_start(l, &p);
        began_first = ev_clock_now();
        ev_run(l, EVRUN_ONCE); /* sized for the 0.10 s timer, ended at once by the pipe */
        first_took = ev_clock_now() - first_at;
        ev_io_stop(l, &p);
        ev_timer_stop(l, &a);
        while (behind && ev_clock_now() < began_first + 0.15)
            msleep(10);
        iw_fired = 0;
        read_at  = ev_clock_now();
        ev_now_update(l);
        ev_timer_init(&b, iw_timer_cb, 0.4, 0.); ev_timer_start(l, &b);
        began = ev_clock_now();
        ev_run(l, EVRUN_ONCE);
        took = ev_clock_now() - began;
        ev_timer_stop(l, &b);
    } while (st_pipe == 1 && took < 2. && (st_first ? made_again(name, &tries, 3, first_took, 0.10) : made_again(name, &tries, 3, took, 0.6)));
    snprintf(name, sizeof name, "%s: a pass an event ended left a deadline standing 0.10 s from its start, its timer stopped since; the next pass, that deadline %s as it begins (%.3f s after the first), ends at its own 0.4 s timer and not at the standing one (%.3f s)", backend, began - began_first < 0.10 ? "still ahead" : "already behind", (double) (began - began_first), (double) took);
    OK(st_pipe == 1 && st_first == 0 && took + began - read_at >= 0.39 && took < 0.6 && iw_fired == 1, name);
    close(fds[0]);
    close(fds[1]);
    ev_loop_destroy(l);
}
struct iw_leg { unsigned int flag; const char *name; int ends_pass; };
static void iw_leg_run(void *p) { struct iw_leg *g = (struct iw_leg *) p; interrupted_wait_on(g->flag, g->name, g->ends_pass, IW_PLAIN); }
static void iw_collect_leg_run(void *p) { struct iw_leg *g = (struct iw_leg *) p; collect_interval_pass_on(g->flag, g->name); }
static void st_ahead_leg_run(void *p) { struct iw_leg *g = (struct iw_leg *) p; standing_deadline_pass_on(g->flag, g->name, 0); }
static void st_behind_leg_run(void *p) { struct iw_leg *g = (struct iw_leg *) p; standing_deadline_pass_on(g->flag, g->name, 1); }
#endif
static void test_interrupted_wait(void) {
    static const struct { unsigned int flag; const char *name; int ends_pass; } all[] = {
        {EVBACKEND_SELECT, "select", 0}, {EVBACKEND_POLL, "poll", 1}, {EVBACKEND_EPOLL, "epoll", 1}, {EVBACKEND_KQUEUE, "kqueue", 0},
        {EVBACKEND_LINUXAIO, "linuxaio", 1}, {EVBACKEND_IOURING, "iouring", 1},
    };
    unsigned int have = ev_supported_backends();
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i)
        if (have & all[i].flag) {
#ifdef __linux__
            if (all[i].flag == EVBACKEND_IOURING) { /* a ring: on a thread of its own, SIGALRM reaching it there */
                struct iw_leg g = { all[i].flag, all[i].name, all[i].ends_pass };
                on_own_thread(iw_leg_run, &g, "iouring: a signal while the pass waits");
                on_own_thread(iw_collect_leg_run, &g, "iouring: a pass under an io collect interval");
                on_own_thread(st_ahead_leg_run, &g, "iouring: a pass after one that left a deadline standing, ahead");
                on_own_thread(st_behind_leg_run, &g, "iouring: a pass after one that left a deadline standing, behind");
                continue;
            }
#endif
            interrupted_wait_on(all[i].flag, all[i].name, all[i].ends_pass, IW_PLAIN);
            if (!all[i].ends_pass) { /* select, kqueue: the retry with no time left, the io collect interval's legs */
                interrupted_wait_on(all[i].flag, all[i].name, 0, IW_NONE_LEFT);
                interrupted_wait_on(all[i].flag, all[i].name, 0, IW_COLLECT);
                interrupted_wait_on(all[i].flag, all[i].name, 0, IW_SLEEP_CUT);
                interrupted_wait_on(all[i].flag, all[i].name, 0, IW_SLEEP_OVERRUN);
            }
        }
}
#endif

/* ---- the DEFAULT loop comes back clean after it was destroyed with watchers on it (Huly QB-1246) ----
 * Its structure is static: ev_default_loop() after ev_loop_destroy() finds what the destroy left. The detach resets
 * what the loop counted of the user's watchers -- a count left above zero made the next ev_run wait for watchers
 * that are gone, and one left below zero (the loop's own child watcher stopped without the reference it gave back)
 * made it wait for ever with none -- and empties the inotify list a late ev_stat_stop no longer reaches, where a
 * stat started again linked to itself. */
static void test_default_loop_recreated(void) {
    struct ev_loop *d = ev_default_loop(0);
    ev_timer        t;
    int             left;
    if (!d) { OK(0, "ev_default_loop()"); return; }
    ev_timer_init(&t, dd_timer_cb, 5., 0.); ev_timer_start(d, &t);
#if EV_STAT_ENABLE
    ev_stat st; ev_stat_init(&st, dd_stat_cb, ".", 0.); ev_stat_start(d, &st);
#endif
#if EV_CHILD_ENABLE && !defined(_WIN32)
    ev_child ch; ev_child_init(&ch, dd_child_cb, 0, 0); ev_child_start(d, &ch);
#endif
#if EV_CLEANUP_ENABLE
    ev_cleanup cln; ev_cleanup_init(&cln, dd_cleanup_cb); ev_cleanup_start(d, &cln);
    dd_cleanup_ran = 0;
#endif
    ev_loop_destroy(d);
    left = DD_LEFT(&t);
#if EV_CLEANUP_ENABLE
    left += DD_LEFT(&cln);
    OK(dd_cleanup_ran == 1, "the cleanup watcher of a destroyed loop ran once, before the loop detached it");
#endif
#if EV_STAT_ENABLE
    left += DD_LEFT(&st);
#endif
#if EV_CHILD_ENABLE && !defined(_WIN32)
    left += DD_LEFT(&ch);
#endif
    OK(left == 0, "the watchers left on the destroyed default loop read inactive and not pending");
    if (left) return; /* the stops below would write into the loop's stale lists */
    d = ev_default_loop(0);
    OK(d && *ev_active_count_addr(d) == 0 && ev_io_count(d) == 0, "the default loop, created again, counts nothing active");
    if (!d) return;
#if EV_STAT_ENABLE
    ev_stat_stop(d, &st);  /* late: returns before it unlinks */
    ev_stat_start(d, &st); /* on the loop created again */
    OK(((ev_watcher_list *) &st)->next != (ev_watcher_list *) &st, "a stat watcher started again on the default loop is not linked to itself");
    ev_stat_stop(d, &st);
#endif
#if EV_CHILD_ENABLE && !defined(_WIN32)
    ev_child_stop(d, &ch);
#endif
#if EV_CLEANUP_ENABLE
    ev_cleanup_stop(d, &cln);
#endif
    ev_timer_stop(d, &t);
    ev_loop_destroy(d); /* a clean destroy this time */
    d = ev_default_loop(0);
    OK(d && *ev_active_count_addr(d) == 0, "after a clean destroy the default loop counts nothing active either");
    if (d) ev_loop_destroy(d);
}

/* ---- the default loop, made again, is told nothing of the loop before (Huly QB-1284) ----
 * Its structure is static, and what a destroyed loop had left in it was the next one's: on io_uring and linux aio a
 * count of active watchers one short, so that its first run ended at once with the timer unfired; everywhere a fork
 * watcher told of a fork the old loop was still to be told of, and the count of iterations. What the program set
 * itself is kept, as upstream keeps it: the user data, and the release and acquire callbacks, called with it. Three
 * lives on every backend, the second leaving its watchers started: the third is held to what the first is. */
enum { DL_TIMER, DL_IO, DL_PERIODIC, DL_SIGNAL, DL_ASYNC, DL_FORK, DL_KINDS };
static int dl_hits[DL_KINDS], dl_released, dl_acquired, dl_data;
#define DL_CB(name, type, kind) static void name(struct ev_loop *l, type *w, int r) { (void) l; (void) w; (void) r; ++dl_hits[kind]; }
DL_CB(dl_timer_cb, ev_timer, DL_TIMER)
#ifndef _WIN32
DL_CB(dl_io_cb, ev_io, DL_IO)
#endif
#if EV_PERIODIC_ENABLE
DL_CB(dl_periodic_cb, ev_periodic, DL_PERIODIC)
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
DL_CB(dl_signal_cb, ev_signal, DL_SIGNAL)
#endif
#if EV_ASYNC_ENABLE
DL_CB(dl_async_cb, ev_async, DL_ASYNC)
#endif
#if EV_FORK_ENABLE
DL_CB(dl_fork_cb, ev_fork, DL_FORK)
#endif
static void dl_release(struct ev_loop *l) EV_NOEXCEPT { dl_released += ev_userdata(l) == &dl_data; }
static void dl_acquire(struct ev_loop *l) EV_NOEXCEPT { dl_acquired += ev_userdata(l) == &dl_data; }
struct dl_life { /* a life's own watchers: one left started must outlive its loop */
    ev_timer t, soon;
#ifndef _WIN32
    ev_io io;
#endif
#if EV_PERIODIC_ENABLE
    ev_periodic p;
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
    ev_signal s;
#endif
#if EV_ASYNC_ENABLE
    ev_async a;
#endif
#if EV_FORK_ENABLE
    ev_fork f;
#endif
};
/* one life: 0 when nothing of another shows and every watcher is told, else what is wrong, in words */
static const char *dl_live(struct dl_life *w, unsigned int flag, int rd, int nth) {
    struct ev_loop *d = ev_default_loop(flag | EVFLAG_NOENV);
    const char     *bad = 0;
    ev_tstamp       took;
    int             i, all = 0, tries = 0;
    if (!d || ev_backend(d) != flag) {
        if (d) ev_loop_destroy(d);
        return "no loop on this backend here";
    }
    memset(dl_hits, 0, sizeof dl_hits);
    dl_released = dl_acquired = 0;
    if (*ev_active_count_addr(d) != 0 || ev_io_count(d) != 0) bad = "a count of active watchers that is not 0 as it is made";
    else if (ev_iteration(d) != 0) bad = "iterations it did not run";
    else if (ev_userdata(d) != (nth == 0 ? (void *) 0 : (void *) &dl_data)) bad = "not the user data the program set";
#if EV_FORK_ENABLE
    ev_fork_init(&w->f, dl_fork_cb); ev_fork_start(d, &w->f); ev_unref(d);
#endif
    do { /* again when the run made no wait and its 20 ms were over: the callbacks are read in a wait */
        dl_hits[DL_TIMER] = 0;
        took = ev_clock_now(); /* before the loop's time is read for the timer: the 20 ms are whole from here */
        ev_now_update(d);
        ev_timer_init(&w->t, dl_timer_cb, 0.020, 0.); ev_timer_start(d, &w->t);
        ev_run(d, 0);
        took = ev_clock_now() - took;
    } while (nth != 0 && !dl_released && dl_hits[DL_TIMER] == 1 && made_again("the default loop made again, a run over a 20 ms timer", &tries, 3, took, 0.020));
    if (!bad && (dl_hits[DL_TIMER] != 1 || took < 0.020)) bad = "a run that ends before its 20 ms timer";
    if (!bad && (nth == 0 ? dl_released || dl_acquired : dl_released < 1 || dl_released != dl_acquired)) bad = "a wait without the release and acquire callbacks the program set";
    if (!bad && dl_hits[DL_FORK]) bad = "a fork watcher told of another loop's fork";
#ifndef _WIN32
    ev_io_init(&w->io, dl_io_cb, rd, EV_READ); ev_io_start(d, &w->io); /* readable, never read */
#else
    (void) rd;
#endif
    ev_timer_init(&w->soon, dl_timer_cb, 0.002, 0.); ev_timer_start(d, &w->soon);
#if EV_PERIODIC_ENABLE
    ev_periodic_init(&w->p, dl_periodic_cb, ev_time() + 0.005, 0., 0); ev_periodic_start(d, &w->p);
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
    ev_signal_init(&w->s, dl_signal_cb, SIGUSR1); ev_signal_start(d, &w->s);
    raise(SIGUSR1);
#endif
#if EV_ASYNC_ENABLE
    ev_async_init(&w->a, dl_async_cb); ev_async_start(d, &w->a);
    ev_async_send(d, &w->a);
#endif
    for (i = 0; i < 2000 && !all; ++i) {
        ev_run(d, EVRUN_NOWAIT);
        all = dl_hits[DL_TIMER] >= 2;
#ifndef _WIN32
        all = all && dl_hits[DL_IO];
#endif
#if EV_PERIODIC_ENABLE
        all = all && dl_hits[DL_PERIODIC];
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
        all = all && dl_hits[DL_SIGNAL];
#endif
#if EV_ASYNC_ENABLE
        all = all && dl_hits[DL_ASYNC];
#endif
        if (!all) msleep(1);
    }
    if (!bad && !all) bad = "a watcher never told";
    if (nth != 1) { /* set in the first, taken back in the third: the second says no word of them */
        ev_set_userdata(d, nth ? (void *) 0 : (void *) &dl_data);
        ev_set_loop_release_cb(d, nth ? 0 : dl_release, nth ? 0 : dl_acquire);
    }
    ev_loop_fork(d); /* dropped with this loop */
    if (nth != 1) { /* the second leaves its watchers started */
#ifndef _WIN32
        ev_io_stop(d, &w->io);
#endif
#if EV_PERIODIC_ENABLE
        ev_periodic_stop(d, &w->p);
#endif
#if EV_SIGNAL_ENABLE && !defined(_WIN32)
        ev_signal_stop(d, &w->s);
#endif
#if EV_ASYNC_ENABLE
        ev_async_stop(d, &w->a);
#endif
#if EV_FORK_ENABLE
        ev_ref(d); ev_fork_stop(d, &w->f);
#endif
    }
    ev_loop_destroy(d);
    return bad;
}
static void test_default_loop_lives(void) {
    static const struct { unsigned int flag; const char *name; } all[] = {
        {EVBACKEND_SELECT, "select"}, {EVBACKEND_POLL, "poll"}, {EVBACKEND_EPOLL, "epoll"}, {EVBACKEND_KQUEUE, "kqueue"},
        {EVBACKEND_PORT, "event ports"}, {EVBACKEND_LINUXAIO, "linux aio"}, {EVBACKEND_IOURING, "io_uring"},
    };
    static struct dl_life lives[sizeof all / sizeof *all][3];
    int                   fds[2] = {-1, -1};
    size_t                i;
    int                   k;
#ifndef _WIN32
    if (pipe(fds) != 0 || write(fds[1], "x", 1) != 1) { OK(0, "the default loop made three times: no pipe"); return; }
#endif
    for (i = 0; i < sizeof all / sizeof *all; ++i)
        if (ev_supported_backends() & all[i].flag) {
            const char *bad = 0;
            char        name[240];
            for (k = 0; k < 3 && !bad; ++k)
                bad = dl_live(&lives[i][k], all[i].flag, fds[0], k);
            if (bad && k == 1 && !strncmp(bad, "no loop", 7)) {
                snprintf(name, sizeof name, "%s: the default loop made, used and destroyed three times", all[i].name);
                SKIP(name, bad);
                continue;
            }
            snprintf(name, sizeof name, "%s: the default loop made, used and destroyed three times is each time a new one%s%s (QB-1284)", all[i].name, bad ? "; the last made has " : "", bad ? bad : "");
            OK(!bad, name);
        }
#ifndef _WIN32
    close(fds[0]);
    close(fds[1]);
#endif
}

/* ---- a loop's clock is fresh as the loop is handed back (Huly QB-1284) ----
 * A timer armed just after ev_loop_new() returns never fires before its delay, counted from that return. The loop read
 * the time, then made its backend: a kernel that took 42 ms to make a ring gave back a loop 42 ms behind, and a 20 ms
 * timer armed there fired at once. ev_default_loop() starts its child watcher after its backend, and is held to the
 * same. The making is slowed here by hand, on every backend: each allocation a loop makes once its own block is there
 * takes 25 ms, through the library's own hook (left in place, a pass-through to realloc and free). Making a poll or a
 * select loop allocates nothing more: ev_loop_new() has nothing to slow there, ev_default_loop() its child watcher's
 * pipe. The timer's 20 ms are counted from the first reading after the return, so a thread taken off its CPU between
 * the loop's reading and that one counts against it: five tries, one whole is enough -- a clock left behind by 25 ms
 * or more gives none. */
static int   fc_on, fc_seen, fc_slowed, fc_fired;
static void *fc_alloc(void *ptr, long size) {
    if (size > 0) {
        if (fc_on && ++fc_seen > (fc_on == 1)) { /* ev_loop_new()'s first is the loop's own block */
            ++fc_slowed;
            msleep(25);
        }
        return realloc(ptr, (size_t) size);
    }
    if (size == 0)
        free(ptr);
    return 0;
}
static void fc_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; ++fc_fired; }
static struct ev_loop *fc_make(unsigned int flag, int is_default) {
    struct ev_loop *l;
    fc_seen = fc_slowed = 0;
    fc_on   = is_default ? 2 : 1;
    l       = is_default ? ev_default_loop(flag | EVFLAG_NOENV) : ev_loop_new(flag | EVFLAG_NOENV);
    fc_on   = 0;
    return l;
}
static void fresh_clock_on(unsigned int flag, const char *backend, int is_default) {
    const char *how  = is_default ? "ev_default_loop()" : "ev_loop_new()";
    ev_tstamp   best = 0., least_made = 1e9;
    int         tries, fired = 1, slowed = 0;
    char        name[320];
    for (tries = 0; tries < 5 && best < 0.0195; ++tries) {
        ev_tstamp const t = ev_clock_now();
        struct ev_loop *l = fc_make(flag, is_default);
        ev_tstamp const made = ev_clock_now(); /* the return */
        ev_timer        w;
        ev_tstamp       took;
        if (!l) {
            snprintf(name, sizeof name, "%s: a timer armed as %s returns", backend, how);
            SKIP(name, "no loop on this backend here");
            return;
        }
        slowed   = fc_slowed;
        fc_fired = 0;
        ev_timer_init(&w, fc_cb, 0.020, 0.); ev_timer_start(l, &w);
        ev_run(l, 0);
        took = ev_clock_now() - made;
        fired &= fc_fired == 1;
        if (took > best) best = took;
        if (made - t < least_made) least_made = made - t;
        ev_loop_destroy(l);
    }
    snprintf(name, sizeof name, "%s: a 20 ms timer armed as %s returns fires no sooner, however long the making took (%d allocation(s) of 25 ms, %.1f ms: fired %.1f ms after the return, the longest of %d tries; QB-1284)",
             backend, how, slowed, least_made * 1e3, best * 1e3, tries);
    OK(fired && best >= 0.0195 && (!slowed || least_made > 0.022), name);
}
static void test_fresh_clock(void) {
    static const struct { unsigned int flag; const char *name; } all[] = {
        {EVBACKEND_SELECT, "select"}, {EVBACKEND_POLL, "poll"}, {EVBACKEND_EPOLL, "epoll"}, {EVBACKEND_KQUEUE, "kqueue"},
        {EVBACKEND_PORT, "event ports"}, {EVBACKEND_LINUXAIO, "linux aio"}, {EVBACKEND_IOURING, "io_uring"},
    };
    struct ev_loop *d;
    size_t          i;
    ev_set_allocator(fc_alloc);
    for (i = 0; i < sizeof all / sizeof *all; ++i)
        if (ev_supported_backends() & all[i].flag) {
            fresh_clock_on(all[i].flag, all[i].name, 0);
            fresh_clock_on(all[i].flag, all[i].name, 1);
        }
    /* and only a loop being made: asked again, the default loop keeps its time, as ev_now() promises */
    d = ev_default_loop(EVFLAG_NOENV);
    if (d) {
        ev_tstamp const was = ev_now(d);
        msleep(5);
        OK(ev_default_loop(EVFLAG_NOENV) == d && ev_now(d) == was, "ev_default_loop() asked again returns the loop with its time where it was (QB-1284)");
        ev_loop_destroy(d);
    } else
        SKIP("ev_default_loop() asked again", "no default loop here");
}

/* ---- a thousand timers all fire ---- */
static int  many_fired;
static void many_cb(struct ev_loop *l, ev_timer *w, int r) {
    (void)w; (void)r;
    if (++many_fired == 1000) ev_break(l, EVBREAK_ALL);
}
static void test_many_timers(void) {
    many_fired = 0;
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    static ev_timer ts[1000];
    for (int i = 0; i < 1000; ++i) {
        ev_timer_init(&ts[i], many_cb, 0.01 + (i % 10) * 0.001, 0.0);
        ev_timer_start(l, &ts[i]);
    }
    ev_timer wd; ev_timer_init(&wd, wd_cb, 5.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    OK(many_fired == 1000, "1000 concurrent timers all fire (heap scales)");
    ev_loop_destroy(l);
}

#if EV_ASYNC_ENABLE
# ifndef _WIN32
/* ---- ev_async_send from another thread wakes a blocking loop ---- */
static int async_woke;
static void xthread_async_cb(struct ev_loop *l, ev_async *w, int r) { (void)w; (void)r; async_woke = 1; ev_break(l, EVBREAK_ALL); }
static struct ev_loop *xt_loop;
static ev_async        xt_async;
static void *sender(void *arg) {
    (void)arg;
    /* Give the main thread time to block in ev_run. */
    struct timespec ts = {0, 50 * 1000 * 1000};
    nanosleep(&ts, NULL);
    ev_async_send(xt_loop, &xt_async);
    return NULL;
}
static void test_async_from_thread(void) {
    async_woke = 0;
    xt_loop = ev_loop_new(EVFLAG_AUTO);
    ev_async_init(&xt_async, xthread_async_cb);
    ev_async_start(xt_loop, &xt_async);
    ev_timer wd; ev_timer_init(&wd, wd_cb, 3.0, 0.0); ev_timer_start(xt_loop, &wd);
    pthread_t th;
    if (pthread_create(&th, NULL, sender, NULL) != 0) {
        SKIP("cross-thread ev_async_send", "pthread_create failed");
        ev_loop_destroy(xt_loop);
        return;
    }
    ev_run(xt_loop, 0);
    pthread_join(th, NULL);
    OK(async_woke == 1, "ev_async_send from another thread wakes a blocking loop");
    ev_async_stop(xt_loop, &xt_async);
    ev_loop_destroy(xt_loop);
}
# else
static void test_async_from_thread(void) { SKIP("cross-thread ev_async_send", "POSIX threads only in this test"); }
# endif
#else
static void test_async_from_thread(void) { SKIP("cross-thread ev_async_send", "EV_ASYNC_ENABLE is 0 in this build"); }
#endif

/* ---- the non-blocking pass at its floor (QB-188): a loop that holds no fd and is driven only by
 * EVRUN_NOWAIT passes never polls its backend -- the evpipe behind its signal and async watchers is
 * not counted as a pollable fd, and a pass that cannot sleep raises no wake-up handshake -- and
 * everything the evpipe would have carried still arrives, through the flags, on the next pass.
 * These are the shapes an embedder that drives the loop from its own scheduler hits on every
 * busy pass of a thread that owns a timer, so each is pinned in both directions: delivered, and
 * delivered by the pass right after the send. ---- */
static int nw_async_hits;
#if EV_ASYNC_ENABLE
static void nw_async_cb(struct ev_loop *l, ev_async *w, int r) { (void)l; (void)w; (void)r; ++nw_async_hits; }
static struct ev_loop *nw_loop;
static ev_async        nw_async;
# ifndef _WIN32
/* Cross-thread progress counters (the loop thread and nw_sender): plain `volatile` does not make
   an access atomic to ThreadSanitizer, so the coordination is expressed with the __atomic builtins
   -- RELAXED, since the real ordering is the ev_async wake itself, not these counters. */
#define NW_LOAD(x)     __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define NW_STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)
static int             nw_hits_seen;   /* the loop thread's count, read by the sender */
static int             nw_late;        /* a send the loop took more than 2 s to deliver: a lost wake, not a slow host */
static int             nw_sent;        /* sender-only until the join */
static void *nw_sender(void *arg) {
    int rounds = *(int *) arg, i;
    for (i = 0; i < rounds; ++i) {
        int       before = NW_LOAD(nw_hits_seen);
        ev_tstamp t0     = ev_time();
        ev_async_send(nw_loop, &nw_async);
        ++nw_sent;
        /* A loop thread that only ever spins NOWAIT passes is a CPU hog, and a loaded host
           (measured: a 20-job build beside this suite) parks it for 100+ ms at a time; the
           budget is for a wake that is LOST -- one the next send would deliver -- not for a
           slow one, so it is wall-clock and generous. */
        while (NW_LOAD(nw_hits_seen) == before && ev_time() - t0 < 2.0) msleep(1);
        if (NW_LOAD(nw_hits_seen) == before) { NW_STORE(nw_late, 1); break; } /* one lost wake is the finding; do not wait 2 s per round for 199 more */
    }
    return NULL;
}
# endif
static void test_nowait_async(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer far_off;
    nw_loop = l;
    ev_async_init(&nw_async, nw_async_cb);
    ev_async_start(l, &nw_async);
    ev_timer_init(&far_off, tick_cb, 3600.0, 0.0); ev_timer_start(l, &far_off); /* what a pending request timeout looks like */
    OK(ev_io_count(l) == 0, "the evpipe an async watcher creates is not a pollable fd: io_count stays 0");
    nw_async_hits = 0;
    ev_run(l, EVRUN_NOWAIT);
    OK(nw_async_hits == 0, "a NOWAIT pass with nothing sent invokes no async callback");
    ev_async_send(l, &nw_async);          /* between two passes: no handshake was raised, so this took the flag path */
    ev_run(l, EVRUN_NOWAIT);
    OK(nw_async_hits == 1, "an ev_async_send between two NOWAIT passes is delivered by the very next pass, with no fd to poll");
    ev_async_send(l, &nw_async); ev_async_send(l, &nw_async);
    ev_run(l, EVRUN_NOWAIT);
    OK(nw_async_hits == 2, "two sends before a pass coalesce into one callback, as they always did");
    {                                     /* a park -- a blocking pass -- and NOWAIT passes again afterwards */
        ev_timer soon; ev_timer_init(&soon, tick_cb, 0.002, 0.0); ev_timer_start(l, &soon);
        tick_fired = 0;
        {                                 /* sleeps until the timer: the evpipe IS polled here. A wait of whole
                                             milliseconds can return a hair before a deadline read on a finer
                                             clock and hand the timer to the next pass (seen once on a hosted
                                             Windows VM, 2026-09-19): the count is the subject, so pass until fired. */
            ev_tstamp t0 = ev_time();
            do ev_run(l, EVRUN_ONCE); while (tick_fired == 0 && ev_time() - t0 < 1.0);
        }
        OK(tick_fired == 1, "a blocking pass over the same loop fires the timer it parked on");
        OK(ev_io_count(l) == 0, "a blocking pass over the same loop still counts no pollable fd afterwards");
        ev_timer_stop(l, &soon);          /* a no-op once it fired; a stack watcher must never outlive its block */
        ev_async_send(l, &nw_async);
        ev_run(l, EVRUN_NOWAIT);
        OK(nw_async_hits == 3, "a send after the park is delivered by the next NOWAIT pass");
    }
# ifndef _WIN32
    {                                     /* another thread sends; this one only ever runs NOWAIT passes: no poll, ever */
        pthread_t th;
        int rounds = 200;
        NW_STORE(nw_hits_seen, nw_async_hits); NW_STORE(nw_late, 0); nw_sent = 0;
        if (pthread_create(&th, NULL, nw_sender, &rounds) == 0) {
            ev_tstamp t0 = ev_time();
            while (!NW_LOAD(nw_late) && nw_async_hits < 3 + rounds) { /* until the last send is delivered, not merely sent */
                ev_run(l, EVRUN_NOWAIT);
                NW_STORE(nw_hits_seen, nw_async_hits);
                if (ev_time() - t0 > 20.0) break;   /* the watchdog: a lost wake would otherwise spin forever */
            }
            pthread_join(th, NULL);
            if (nw_late || nw_async_hits != 3 + rounds)
                printf("        (late=%d sent=%d hits=%d expected=%d)\n", nw_late, nw_sent, nw_async_hits, 3 + rounds);
            OK(nw_late == 0 && nw_async_hits == 3 + rounds,
               "200 cross-thread sends, each delivered by a NOWAIT-only loop before the next, none coalesced, none lost");
        } else
            SKIP("cross-thread sends into a NOWAIT-only loop", "pthread_create failed");
    }
    {                                     /* the mixed shape: parks (blocking passes) interleaved with NOWAIT passes while
                                             the other thread keeps sending -- the window in which a sender WRITES the
                                             evpipe (it saw the handshake up) and the byte lands after the poll returned */
        pthread_t th;
        int rounds = 200;
        ev_timer cap; ev_timer_init(&cap, tick_cb, 0.0005, 0.0005); ev_timer_start(l, &cap);
        NW_STORE(nw_hits_seen, nw_async_hits); NW_STORE(nw_late, 0); nw_sent = 0;
        if (pthread_create(&th, NULL, nw_sender, &rounds) == 0) {
            ev_tstamp t0 = ev_time();
            while (!NW_LOAD(nw_late) && nw_async_hits < 3 + 2 * rounds) {
                int i;
                ev_run(l, EVRUN_ONCE);    /* a park of at most 0.5 ms */
                NW_STORE(nw_hits_seen, nw_async_hits);
                for (i = 0; i < 50; ++i) { ev_run(l, EVRUN_NOWAIT); NW_STORE(nw_hits_seen, nw_async_hits); }
                if (ev_time() - t0 > 20.0) break;
            }
            pthread_join(th, NULL);
            if (nw_late || nw_async_hits != 3 + 2 * rounds)
                printf("        (late=%d sent=%d hits=%d expected=%d)\n", nw_late, nw_sent, nw_async_hits, 3 + 2 * rounds);
            OK(nw_late == 0 && nw_async_hits == 3 + 2 * rounds,
               "200 sends into a loop alternating parks and NOWAIT passes: each delivered before the next, none lost");
        } else
            SKIP("cross-thread sends across parks and NOWAIT passes", "pthread_create failed");
        ev_timer_stop(l, &cap);
    }
# endif
    ev_timer_stop(l, &far_off);
    ev_async_stop(l, &nw_async);
    ev_loop_destroy(l);
}
#else
static void test_nowait_async(void) { SKIP("async delivery into a NOWAIT-only loop", "EV_ASYNC_ENABLE is 0 in this build"); }
#endif

#if EV_SIGNAL_ENABLE && !defined(_WIN32)
static int nw_sig_hits;
static void nw_sig_cb(struct ev_loop *l, ev_signal *w, int r) { (void)l; (void)w; (void)r; ++nw_sig_hits; }
static void test_nowait_signal(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);   /* the default loop's sighandler + evpipe path, not signalfd */
    ev_signal sw;
    ev_timer far_off;
    ev_signal_init(&sw, nw_sig_cb, SIGUSR1); ev_signal_start(l, &sw);
    ev_timer_init(&far_off, tick_cb, 3600.0, 0.0); ev_timer_start(l, &far_off);
    OK(ev_io_count(l) == 0, "the evpipe a signal watcher creates is not a pollable fd either");
    nw_sig_hits = 0;
    ev_run(l, EVRUN_NOWAIT);
    raise(SIGUSR1);                       /* the handler runs here, between two passes, and takes the flag path */
    ev_run(l, EVRUN_NOWAIT);
    OK(nw_sig_hits == 1, "a signal raised between two NOWAIT passes is delivered by the very next pass, with no fd to poll");
    ev_timer_stop(l, &far_off);
    ev_signal_stop(l, &sw);
    ev_loop_destroy(l);
}
#else
static void test_nowait_signal(void) { SKIP("signal delivery into a NOWAIT-only loop", "POSIX signals with EV_SIGNAL_ENABLE only"); }
#endif

static void test_nowait_clock(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer far_off;
    ev_tstamp before;
    ev_timer_init(&far_off, tick_cb, 3600.0, 0.0); ev_timer_start(l, &far_off);
    ev_run(l, EVRUN_NOWAIT);
    before = ev_now(l);
    msleep(5);
    ev_run(l, EVRUN_NOWAIT);              /* one clock read per NOWAIT pass, not two -- and not zero */
    OK(ev_now(l) - before >= 0.004, "a NOWAIT pass still advances ev_now (its one clock read is the post-poll one)");
    {                                     /* the read is what an expiring timer is judged against */
        /* the loop's time read again before the start: the row above is written after the pass that read it, and a line
           can take longer than the 3 ms. A pass that did not run at once -- the 3 ms over by the loop's own clock as it
           ended -- says nothing, and is made again, five tries at most. */
        ev_timer  soon;
        ev_tstamp began, took;
        int       tries = 0;
        ev_timer_init(&soon, tick_cb, 0.003, 0.0);
        do {
            ev_timer_stop(l, &soon);
            began = ev_clock_now();
            ev_now_update(l);
            ev_timer_set(&soon, 0.003, 0.0); ev_timer_start(l, &soon);
            tick_fired = 0;
            ev_run(l, EVRUN_NOWAIT);
            took = ev_clock_now() - began;
        } while (made_again("a NOWAIT pass beside a timer 3 ms out", &tries, 5, took, 0.003));
        OK(tick_fired == 0 && took < 0.003, "a timer 3 ms out does not fire on a pass that runs at once");
        msleep(5);
        ev_run(l, EVRUN_NOWAIT);
        OK(tick_fired == 1, "and fires on the first pass after its deadline, judged on that pass's own clock read");
        ev_timer_stop(l, &soon);
    }
    ev_timer_stop(l, &far_off);
    ev_loop_destroy(l);
}

/* ---- EVRUN_NOPOLL: the embedder owns the io cadence (QB-191) ---- */
/* A non-blocking pass with the flag reifies timers and invokes pending events but never calls
 * the backend poll; the next pass without it delivers what the fd holds; a BLOCKING pass ignores
 * the flag, because with an fd to wait on the poll is the wake. */
#ifndef _WIN32
static int nopoll_io_hits;
static void nopoll_io_cb(struct ev_loop *l, ev_io *w, int r) { char c; (void)l; (void)r; (void) !read(w->fd, &c, 1); ++nopoll_io_hits; } /* drains, so the fd is quiet again */
#endif /* POSIX read(): its one user is the pipe half below (an implicit declaration under clang-cl's C99) */
static void test_nopoll(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer t;
    OK(*ev_io_count_addr(l) == (int) ev_io_count(l) && ev_io_count(l) == 0, "ev_io_count_addr reads the count ev_io_count reports");
    ev_timer_init(&t, tick_cb, 0.0, 0.0); ev_timer_start(l, &t);
    msleep(2);
    tick_fired = 0;
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    OK(tick_fired == 1, "a NOWAIT|NOPOLL pass still fires an expired timer");
    ev_timer_init(&t, fed_cb, 3600.0, 0.0); ev_timer_start(l, &t);
    ev_feed_event(l, &t, EV_CUSTOM);
    fed = 0;
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    OK(fed == 1, "a NOWAIT|NOPOLL pass still invokes a pending (fed) event");
    ev_timer_stop(l, &t);
#ifndef _WIN32
    {
        int   fds[2];
        ev_io w;
        if (pipe(fds) == 0) {
            ev_io_init(&w, nopoll_io_cb, fds[0], EV_READ); ev_io_start(l, &w);
            OK(*ev_io_count_addr(l) == 1, "the inline count follows ev_io_start");
            nopoll_io_hits = 0;
            (void) !write(fds[1], "x", 1);
            {
                const unsigned int fed0 = *ev_io_fed_addr(l);
                ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
                OK(nopoll_io_hits == 0 && *ev_io_fed_addr(l) == fed0, "a readable fd is NOT delivered by a NOWAIT|NOPOLL pass: no backend poll ran, the fed count did not move");
                ev_run(l, EVRUN_NOWAIT);
                OK(nopoll_io_hits == 1 && *ev_io_fed_addr(l) == fed0 + 1, "the next NOWAIT pass without the flag delivers it, and the fed count says the poll found one fd");
                ev_run(l, EVRUN_NOWAIT);
                OK(*ev_io_fed_addr(l) == fed0 + 1, "a poll that finds nothing leaves the fed count alone");
            }
            (void) !write(fds[1], "y", 1);
            ev_run(l, EVRUN_ONCE | EVRUN_NOPOLL);
            OK(nopoll_io_hits == 2, "a blocking pass ignores the flag: with an fd to wait on, the poll is the wake");
            ev_io_stop(l, &w);
            close(fds[0]); close(fds[1]);
        } else {
            SKIP("EVRUN_NOPOLL over a readable fd", "pipe() failed");
        }
    }
#endif
    ev_loop_destroy(l);
}

/* ---- the embedder supplies the pass's clock (QB-190) ---- */
/* qb's core reads the monotonic clock on its idle passes anyway; ev_now_set hands that reading
   to the loop so the NOWAIT pass that follows reads none of its own. Timers are judged against
   the supplied time -- a sample ahead of the wall fires a far timer at once -- the loop's clock
   never steps back for an old sample, the supply stands for ONE pass, and a blocking pass
   always re-reads. */
static int ns_fired;
static void ns_cb(struct ev_loop *l, ev_timer *w, int r) { (void)l; (void)w; (void)r; ++ns_fired; }
static void test_now_set(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer t;
    ev_run(l, EVRUN_NOWAIT);                                    /* one plain pass: the loop's own reading */
    {
        ev_tstamp c0 = ev_clock_now(), c1;
        msleep(2);
        c1 = ev_clock_now();
        OK(c1 > c0 && c1 - c0 < 1.0, "ev_clock_now reads the loop's monotonic clock: it advances across a sleep");
    }
    ev_timer_init(&t, ns_cb, 5.0, 0.0);                          /* a timer five seconds out */
    ev_now_set(l, ev_clock_now());
    ev_timer_start(l, &t);
    ns_fired = 0;
    ev_run(l, EVRUN_NOWAIT);
    OK(ns_fired == 0, "a five-second timer armed against a fresh supplied clock does not fire on that pass");
    ev_now_set(l, ev_clock_now() + 10.0);                        /* the embedder says it is ten seconds later */
    ev_run(l, EVRUN_NOWAIT);
    OK(ns_fired == 1, "the loop judges its timers against the SUPPLIED time: the pass fires the timer at once, no clock read of its own");
    {
        ev_timer z; ev_tstamp ahead;
        ev_timer_init(&z, ns_cb, 0.0, 0.0); ev_timer_start(l, &z); /* a zero timer's deadline IS the loop's time */
        ahead = ev_timer_next(l);
        ev_timer_stop(l, &z);
        ev_now_set(l, ev_clock_now() - 100.0);                   /* an older sample ... */
        ev_timer_start(l, &z);
        OK(ahead > ev_clock_now() + 9.0 && ev_timer_next(l) >= ahead, "a supplied sample older than the loop's time is ignored: the loop's clock never steps back");
        ev_timer_stop(l, &z);
    }
    ev_loop_destroy(l);
    l = ev_loop_new(EVFLAG_AUTO);
    ev_run(l, EVRUN_NOWAIT);
    {
        ev_tstamp rt0, t0;
        ev_now_set(l, ev_clock_now());
        ev_run(l, EVRUN_NOWAIT);                                 /* consumes the supply */
        rt0 = ev_now(l);
        msleep(20);
        ev_run(l, EVRUN_NOWAIT);                                 /* no supply: this pass reads its own clock */
        OK(ev_now(l) - rt0 >= 0.015, "a supplied clock stands for one NOWAIT pass: the next one reads the clock again (20 ms slept, the loop saw them)");
        t0 = ev_time();                                          /* before the supply, which the timer counts from */
        ev_now_set(l, ev_clock_now());                           /* a supply, then a BLOCKING pass */
        ev_timer_init(&t, ns_cb, 0.01, 0.0); ev_timer_start(l, &t);
        {
            ev_tstamp began = ev_time(), ended, rt1;
            ev_run(l, EVRUN_ONCE);
            ended = ev_time();
            OK(ended - t0 >= 0.005 && ended - began < 0.5, "a blocking pass after a supply still sleeps until its timer: a wait reads the clock it needs");
            rt1 = ev_now(l);
            msleep(20);
            ev_run(l, EVRUN_NOWAIT);
            OK(ev_now(l) - rt1 >= 0.015, "and the supply did not outlive it: the NOWAIT pass after the wait read the clock again");
        }
    }
    ev_loop_destroy(l);
}

/* ---- a supplied clock's realtime refresh keeps a due periodic due (QB-316) ----
   ev_now_set reads the realtime clock again once the supplied time has run MIN_TIMEJUMP/2 (half a
   second) past the last real read, as time_update does. time_update recomputes the periodics only
   when that read shows a wall-clock JUMP; ev_now_set recomputed them on every refresh -- and
   recomputing an interval or rescheduled periodic moves its deadline past the new ev_rt_now, so
   one that fell due inside that half second was pushed past the very pass that should fire it.
   Each shape waits 0.6 s on the loop's own clock (past its 50 ms deadline AND past the refresh
   threshold), then runs ONE non-blocking pass: through ev_now_set, and through a plain pass, the
   control time_update always got right. A one-shot absolute periodic is never recomputed. */
static int nsp_fired;
static void nsp_cb(struct ev_loop *l, ev_periodic *w, int r) { (void)l; (void)w; (void)r; ++nsp_fired; }
static ev_tstamp nsp_resched(ev_periodic *w, ev_tstamp now) { (void)w; return now + 0.05; }
static int now_set_periodic_fires(int kind, int supplied) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_tstamp       t0 = ev_clock_now();
    ev_periodic     p;
    if (kind == 0)
        ev_periodic_init(&p, nsp_cb, 0., 0.05, 0);             /* every 50 ms of wall clock */
    else if (kind == 1)
        ev_periodic_init(&p, nsp_cb, 0., 0., nsp_resched);     /* 50 ms after each fire, by its callback */
    else
        ev_periodic_init(&p, nsp_cb, ev_now(l) + 0.05, 0., 0); /* once, at an absolute time */
    ev_periodic_start(l, &p);
    nsp_fired = 0;
    while (ev_clock_now() - t0 < 0.6) msleep(10);
    if (supplied) ev_now_set(l, ev_clock_now());
    ev_run(l, EVRUN_NOWAIT);
    ev_periodic_stop(l, &p);
    ev_loop_destroy(l);
    return nsp_fired;
}
static void test_now_set_periodic(void) {
    OK(now_set_periodic_fires(0, 0) == 1, "control: an interval periodic that fell due across the half-second realtime refresh fires on a plain NOWAIT pass");
    OK(now_set_periodic_fires(0, 1) == 1, "and on a NOWAIT pass after ev_now_set: no wall-clock jump, so its deadline is not recomputed past the pass (QB-316)");
    OK(now_set_periodic_fires(1, 1) == 1, "a rescheduled periodic due across ev_now_set's refresh fires too: its callback is not asked about a jump that did not happen (QB-316)");
    OK(now_set_periodic_fires(2, 1) == 1, "control: a one-shot absolute periodic fires across ev_now_set's refresh, recomputed or not");
}

/* ---- the earliest deadline and the timer count, read without the loop (QB-190) ---- */
static void test_timer_next(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer a, b;
    ev_tstamp next, before, after;
    ev_run(l, EVRUN_NOWAIT);
    OK(*ev_timer_count_addr(l) == 0 && ev_timer_next(l) >= 1e12, "no timer: the count reads 0 and the earliest deadline is beyond any reading (1e12 s or more)");
    before = ev_clock_now();                                     /* the loop's time lies between the two readings */
    ev_now_update(l);
    after = ev_clock_now();
    ev_timer_init(&a, ns_cb, 3.0, 0.0); ev_timer_start(l, &a);
    ev_timer_init(&b, ns_cb, 1.0, 0.0); ev_timer_start(l, &b);
    {
        ev_tstamp now;
        next = ev_timer_next(l); now = ev_clock_now();
        OK(*ev_timer_count_addr(l) == 2, "the count follows ev_timer_start");
        OK(next > before + 0.9 && next < after + 1.1, "the earliest deadline is the one-second timer's, on ev_clock_now's scale");
        OK(next > now, "an embedder comparing its own reading sees the deadline ahead: nothing to fire this pass");
    }
    ev_timer_stop(l, &b);
    /* the two were started at one time of the loop: judged from the first's deadline, not from a clock that runs on while
       the rows above are written */
    OK(*ev_timer_count_addr(l) == 1 && ev_timer_next(l) > next + 1.999 && ev_timer_next(l) < next + 2.001, "stopping the earliest timer moves the deadline to the next one");
    ev_now_set(l, ev_timer_next(l) + 0.001);                     /* the embedder's reading passes the deadline */
    ns_fired = 0;
    ev_run(l, EVRUN_NOWAIT);
    OK(ns_fired == 1 && *ev_timer_count_addr(l) == 0 && ev_timer_next(l) >= 1e12, "a reading at or past the deadline means due: the pass fires it, and the count and the deadline read empty again");
    ev_loop_destroy(l);
}

/* ---- the periodic count, read without the loop (Huly QB-275) ----
   ev_timer_next already folds the earliest periodic into its deadline, but an embedder that asks
   for that deadline only while *ev_timer_count_addr is non-zero never sees a loop that holds
   periodics and no timer: ev_periodic_count_addr is the count it reads beside it. The address
   follows start, stop, again and a one-shot periodic firing (which stops itself). */
static int pc_fired;
static void pc_cb(struct ev_loop *l, ev_periodic *w, int r) { (void)l; (void)w; (void)r; ++pc_fired; }
static void test_periodic_count(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    const int      *n = ev_periodic_count_addr(l);
    ev_periodic     once, every;
    OK(n && *n == 0, "fresh loop: ev_periodic_count_addr is valid and reads 0");
    ev_periodic_init(&once, pc_cb, ev_now(l) + 0.02, 0., 0);     /* fires once, 20 ms out */
    ev_periodic_init(&every, pc_cb, 0., 3600., 0);               /* hourly, far away */
    ev_periodic_start(l, &once);
    ev_periodic_start(l, &every);
    OK(*n == 2 && *ev_timer_count_addr(l) == 0, "two started periodics: the count reads 2 while the timer count still reads 0 -- what a timer-only gate missed");
    ev_periodic_again(l, &every);
    OK(*n == 2, "ev_periodic_again re-arms in place: still 2");
    {
        ev_tstamp t0 = ev_time();
        pc_fired = 0;
        do ev_run(l, EVRUN_ONCE); while (!pc_fired && ev_time() - t0 < 2.0);
    }
    OK(pc_fired == 1 && *n == 1 && ev_periodic_count_addr(l) == n, "the one-shot periodic fired and stopped itself: the count reads 1, through the same address");
    ev_periodic_stop(l, &every);
    OK(*n == 0, "stopping the last one brings it to 0");
    ev_periodic_stop(l, &every);
    OK(*n == 0, "stopping it a second time does not go below 0");
    ev_loop_destroy(l);
}

/* ---- with a periodic, the loop's next read of the wall clock is a deadline too (Huly QB-1277) ----
   A periodic is due on the wall clock, and the loop sees that clock jump by reading it again
   MIN_TIMEJUMP/2 (half a second) after its last read, on a pass. An embedder that runs the loop only
   when ev_timer_next is due never let it look -- a periodic due in an hour fired in an hour after the
   clock was set a day ahead -- so while a periodic is active ev_timer_next names that read, and a
   NOWAIT pass made at it moves it half a second on. A timer is on the monotonic clock: alone, it gets
   its own deadline and nothing else. */
static void test_timer_next_wall_read(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_timer        t;
    ev_periodic     p;
    ev_tstamp       next, t0;
    ev_timer_init(&t, ns_cb, 3600., 0.); ev_timer_start(l, &t);
    OK(ev_timer_next(l) > ev_clock_now() + 3000., "a far timer alone: ev_timer_next is its deadline, no read of the wall clock in it");
    ev_now_update(l);
    ev_periodic_init(&p, pc_cb, ev_now(l) + 3600., 0., 0); ev_periodic_start(l, &p);
    next = ev_timer_next(l);
    OK(next <= ev_clock_now() + 0.5, "beside a far periodic, ev_timer_next is the loop's next wall-clock read, at most half a second away (QB-1277)");
    t0 = ev_clock_now();
    while (ev_clock_now() <= next && ev_clock_now() - t0 < 1.0) msleep(5);
    t0 = ev_clock_now();                         /* the read is made after this, the next one half a second after it */
    ev_now_set(l, ev_clock_now());               /* what an embedder hands the pass it runs for the read */
    ev_run(l, EVRUN_NOWAIT);
    OK(ev_timer_next(l) > t0 + 0.4, "the NOWAIT pass made at the read moves the next one half a second on");
    ev_periodic_stop(l, &p);
    OK(ev_timer_next(l) > ev_clock_now() + 3000., "the periodic stopped: the timer's deadline again");
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
}

#if EV_ASYNC_ENABLE
/* ---- a wake that no pass has delivered, read without the loop (QB-190) ---- */
static int wp_hits;
static void wp_cb(struct ev_loop *l, ev_async *w, int r) { (void)l; (void)w; (void)r; ++wp_hits; }
static void test_wake_pending(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_async a;
    ev_async_init(&a, wp_cb); ev_async_start(l, &a);
    ev_run(l, EVRUN_NOWAIT);
    OK(*ev_wake_pending_addr(l) == 0, "nothing sent: no wake pending");
    ev_async_send(l, &a);                                        /* between passes: the flag path */
    OK(*ev_wake_pending_addr(l) != 0, "an ev_async_send between two passes is a pending wake an embedder can read inline");
    wp_hits = 0;
    ev_run(l, EVRUN_NOWAIT);
    OK(wp_hits == 1 && *ev_wake_pending_addr(l) == 0, "the pass that delivers it clears the flag");
    ev_async_stop(l, &a);
    ev_loop_destroy(l);
}
#endif

/* ---- concurrent ev_loop_new from N threads (QB-192; Windows: QB-337, QB-340) ----
   Every VirtualCore thread in qb creates its own loop with ev_loop_new, which runs loop_init's
   have_realtime / have_monotonic capability probe -- file-scope flags shared by ALL loops. N
   threads doing that at once read and write those flags concurrently; before QB-192 that was a
   data race (idempotent, but a race), invisible until ev.c was instrumented. This drives the
   exact shape: THREADS loops created, each run once and destroyed, all at the same time. It
   asserts every loop came up with a working clock; under ThreadSanitizer it asserts the absence
   of the loop_init race (a plain build cannot see it, which is the whole point of the gate).
   On Windows the same first loops also resolve the process-wide clock caches (ev_win32.c) and
   run wepoll's global initialisation (the first epoll_create), both from N threads at once: the
   same start gate, Win32 threads. No race detector exists for MSVC, so there the case asserts
   that the cold, concurrent start WORKS; the single-initialiser property of the clock caches is
   witnessed deterministically by tests/test-win32-internals.c. */
#define NLOOP_THREADS 8
static int lc_ok[NLOOP_THREADS];
static int lc_ready, lc_go;
#ifdef _WIN32
static SRWLOCK            lc_start_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE lc_start_cond = CONDITION_VARIABLE_INIT;
# define LC_LOCK()      AcquireSRWLockExclusive(&lc_start_lock)
# define LC_UNLOCK()    ReleaseSRWLockExclusive(&lc_start_lock)
# define LC_WAIT()      SleepConditionVariableSRW(&lc_start_cond, &lc_start_lock, INFINITE, 0)
# define LC_BROADCAST() WakeAllConditionVariable(&lc_start_cond)
#else
static pthread_mutex_t lc_start_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  lc_start_cond  = PTHREAD_COND_INITIALIZER;
# define LC_LOCK()      pthread_mutex_lock(&lc_start_mutex)
# define LC_UNLOCK()    pthread_mutex_unlock(&lc_start_mutex)
# define LC_WAIT()      pthread_cond_wait(&lc_start_cond, &lc_start_mutex)
# define LC_BROADCAST() pthread_cond_broadcast(&lc_start_cond)
#endif
static void lc_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; ev_break(l, EVBREAK_ALL); }
static void lc_body(int idx) {
    struct ev_loop *l;
    LC_LOCK();
    ++lc_ready;
    LC_BROADCAST();
    while (!lc_go) LC_WAIT();
    LC_UNLOCK();
    l = ev_loop_new(EVFLAG_AUTO);                    /* <- loop_init: the capability probe */
    if (l) {
        ev_timer t;
        ev_timer_init(&t, lc_timer_cb, 0.001, 0.0); ev_timer_start(l, &t);
        ev_run(l, 0);                                /* one real turn: the clock must advance a timer to fire it */
        lc_ok[idx] = (ev_now(l) > 0.);               /* the loop got a working clock from loop_init */
        ev_timer_stop(l, &t);
        ev_loop_destroy(l);
    }
}
#ifdef _WIN32
static DWORD WINAPI lc_thread(LPVOID arg) { lc_body(*(int *) arg); return 0; }
#else
static void *lc_thread(void *arg) { lc_body(*(int *) arg); return NULL; }
#endif
static void test_concurrent_loop_new(void) {
#ifdef _WIN32
    HANDLE    th[NLOOP_THREADS];
#else
    pthread_t th[NLOOP_THREADS];
#endif
    int id[NLOOP_THREADS], i, started = 0, all_ok = 1;
    lc_ready = lc_go = 0;
    for (i = 0; i < NLOOP_THREADS; ++i) { lc_ok[i] = 0; id[i] = i; }
    for (i = 0; i < NLOOP_THREADS; ++i) {
#ifdef _WIN32
        if ((th[started] = CreateThread(NULL, 0, lc_thread, &id[i], 0, NULL)) != NULL) ++started;
#else
        if (pthread_create(&th[started], NULL, lc_thread, &id[i]) == 0) ++started;
#endif
    }
    LC_LOCK();
    while (lc_ready < started) LC_WAIT();
    lc_go = 1;
    LC_BROADCAST();
    LC_UNLOCK();
    for (i = 0; i < started; ++i) {
#ifdef _WIN32
        WaitForSingleObject(th[i], INFINITE);
        CloseHandle(th[i]);
#else
        pthread_join(th[i], NULL);
#endif
    }
    if (started < NLOOP_THREADS) { SKIP("concurrent ev_loop_new", "thread creation failed"); return; }
    for (i = 0; i < NLOOP_THREADS; ++i) all_ok = all_ok && lc_ok[i];
    OK(all_ok, "N threads each create a loop, run a timer to completion and destroy it, concurrently: every loop's clock works (loop_init's capability probe is race-free -- QB-192; on Windows also the cold clock caches and wepoll's init -- QB-337, QB-340)");
}

#ifndef _WIN32

/* ---- two threads sending into ONE loop at once (QB-192) ----
   The wake protocol's async_pending flag and each ev_async.sent are written by ANY sending
   thread and read/cleared by the loop thread. One sender is test_nowait_async; two senders,
   each to its own async watcher, exercise the flags under real concurrent writers -- the shape
   TSan must find clean once ev.c is instrumented, and a lost/misattributed wake would drop a
   count here. Each sender does ROUNDS sends and waits for its own watcher to catch up. */
#define TS_ROUNDS 300
static ev_async ts_a[2];
static int      ts_hits[2];
static int      ts_seen[2];       /* the loop thread's published per-watcher count */
static void ts_cb0(struct ev_loop *l, ev_async *w, int r) { (void)l; (void)w; (void)r; ++ts_hits[0]; }
static void ts_cb1(struct ev_loop *l, ev_async *w, int r) { (void)l; (void)w; (void)r; ++ts_hits[1]; }
static void *ts_sender(void *arg) {
    int k = *(int *) arg, i;
    for (i = 0; i < TS_ROUNDS; ++i) {
        int before = __atomic_load_n(&ts_seen[k], __ATOMIC_RELAXED);
        ev_async_send(nw_loop, &ts_a[k]);
        ev_tstamp t0 = ev_time();
        while (__atomic_load_n(&ts_seen[k], __ATOMIC_RELAXED) == before && ev_time() - t0 < 2.0) msleep(1);
        if (__atomic_load_n(&ts_seen[k], __ATOMIC_RELAXED) == before) break; /* a lost wake */
    }
    return NULL;
}
static void test_async_two_senders(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    pthread_t th[2];
    int       id[2] = {0, 1}, i, started = 0;
    ev_timer  far_off;
    nw_loop = l;
    ts_hits[0] = ts_hits[1] = ts_seen[0] = ts_seen[1] = 0;
    ev_async_init(&ts_a[0], ts_cb0); ev_async_start(l, &ts_a[0]);
    ev_async_init(&ts_a[1], ts_cb1); ev_async_start(l, &ts_a[1]);
    ev_timer_init(&far_off, tick_cb, 3600.0, 0.0); ev_timer_start(l, &far_off);
    for (i = 0; i < 2; ++i) if (pthread_create(&th[started], NULL, ts_sender, &id[i]) == 0) ++started;
    if (started == 2) {
        ev_tstamp t0 = ev_time();
        while ((ts_hits[0] < TS_ROUNDS || ts_hits[1] < TS_ROUNDS) && ev_time() - t0 < 20.0) {
            ev_run(l, EVRUN_NOWAIT);
            __atomic_store_n(&ts_seen[0], ts_hits[0], __ATOMIC_RELAXED);
            __atomic_store_n(&ts_seen[1], ts_hits[1], __ATOMIC_RELAXED);
        }
        for (i = 0; i < started; ++i) pthread_join(th[i], NULL);
        OK(ts_hits[0] == TS_ROUNDS && ts_hits[1] == TS_ROUNDS,
           "two threads sending into one loop at once: every send on each of the two async watchers is delivered, none lost, none misattributed (QB-192)");
    } else {
        for (i = 0; i < started; ++i) pthread_join(th[i], NULL);
        SKIP("two concurrent async senders", "pthread_create failed");
    }
    ev_async_stop(l, &ts_a[0]); ev_async_stop(l, &ts_a[1]);
    ev_timer_stop(l, &far_off);
    ev_loop_destroy(l);
}

/* ---- the owner's ev_async_pending against a send from another thread (QB-724) ----
   ev_async_send publishes w->sent with a release store (EV_WAKE_STORE_REL); the public
   ev_async_pending read it as a plain volatile lvalue -- not an atomic access, so the quick check
   the manual recommends before running the loop raced the sender, and ThreadSanitizer reports it
   as a data race. The witness is that check, spun by the owner while a second thread sends: a
   plain build always saw the send; under TSan the read must also be race-free. */
static ev_async ap_async;
static int      ap_hits;
static void ap_cb(struct ev_loop *l, ev_async *w, int r) { (void)l; (void)w; (void)r; ++ap_hits; }
static void *ap_sender(void *arg) { (void)arg; ev_async_send(nw_loop, &ap_async); return NULL; }
static void test_async_pending_xthread(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    pthread_t       th;
    nw_loop = l;
    ap_hits = 0;
    ev_async_init(&ap_async, ap_cb); ev_async_start(l, &ap_async);
    OK(!ev_async_pending(&ap_async), "a started async watcher nothing was sent to is not pending");
    if (pthread_create(&th, NULL, ap_sender, NULL) == 0) {
        ev_tstamp t0   = ev_time();
        int       seen = 0;
        while (!(seen = ev_async_pending(&ap_async)) && ev_time() - t0 < 5.0) {}
        pthread_join(th, NULL);
        OK(seen, "the owner's ev_async_pending, spun while another thread sends, sees the send -- through the acquire load ev_async_send's release store pairs with (QB-724)");
        ev_run(l, EVRUN_NOWAIT);
        OK(ap_hits == 1 && !ev_async_pending(&ap_async), "the next pass delivers that send and clears the flag ev_async_pending reads");
    } else
        SKIP("ev_async_pending against a cross-thread send", "pthread_create failed");
    ev_async_stop(l, &ap_async);
    ev_loop_destroy(l);
}
#endif

#ifdef __linux__
/* ---- io_uring: non-blocking passes over a quiet fd make no syscall storm (QB-81) ----
   The backend armed its timerfd at "now" on every timeout-0 poll: it expired at once, its one-shot
   POLL_ADD completed, the drain reset the deadline, the POLL_ADD was re-armed through io_uring_enter,
   and the next pass armed "now" again -- three syscalls per cycle, the quiet-socket pass measured
   at 47x epoll's whatever qb's poll cadence. The mechanism is not reachable from the API, so the
   witness is the ratio a user sees: N NOWAIT passes over one quiet pipe end on an io_uring loop
   against the same on an epoll loop, back to back in this process (host speed and a sanitizer's
   slow-down cancel out: the storm measured ~10x under TSan, the fix ~0.3x). Each side is the better
   of two alternated runs, so one descheduling cannot fail it. The fd never fires: its callback
   counts rather than aborts, and that count is asserted. */
#define QP_PASSES 200000
static int qp_fired;
static void qp_quiet_cb(struct ev_loop *l, ev_io *w, int r) { (void)l; (void)w; (void)r; ++qp_fired; }
static double qp_nowait_seconds(unsigned int backend, int *ok) {
    struct ev_loop *l = ev_loop_new(backend);
    int fds[2], i; ev_io w; ev_tstamp t0, t1;
    *ok = 0;
    if (!l) return 0.;
    if (pipe(fds) != 0) { ev_loop_destroy(l); return 0.; }
    ev_io_init(&w, qp_quiet_cb, fds[0], EV_READ); ev_io_start(l, &w);
    ev_run(l, EVRUN_NOWAIT);                        /* the one real registration with the backend */
    t0 = ev_time();
    for (i = 0; i < QP_PASSES; ++i) ev_run(l, EVRUN_NOWAIT);
    t1 = ev_time();
    ev_io_stop(l, &w); close(fds[0]); close(fds[1]); ev_loop_destroy(l);
    *ok = 1;
    return t1 - t0;
}
static void test_iouring_quiet_nowait(void) {
    const char *name = "io_uring: N non-blocking passes over a quiet fd cost no more than 2x epoll's (the timerfd re-armed at now on every pass made it 47x -- QB-81)";
    double u1, e1, u2, e2, u, e; int oku = 0, oke = 0;
    if (!(ev_supported_backends() & EVBACKEND_IOURING)) { SKIP(name, "io_uring not compiled in"); return; }
    if (!(ev_supported_backends() & EVBACKEND_EPOLL))   { SKIP(name, "no epoll to compare against"); return; }
    qp_fired = 0;
    u1 = qp_nowait_seconds(EVBACKEND_IOURING, &oku);
    if (!oku) { SKIP(name, "io_uring unavailable at runtime (ev_loop_new returned NULL)"); return; }
    e1 = qp_nowait_seconds(EVBACKEND_EPOLL, &oke);
    u2 = qp_nowait_seconds(EVBACKEND_IOURING, &oku);
    e2 = qp_nowait_seconds(EVBACKEND_EPOLL, &oke);
    if (!oke || !oku) { SKIP(name, "a loop or pipe could not be created"); return; }
    u = u1 < u2 ? u1 : u2; e = e1 < e2 ? e1 : e2;
    printf("        io_uring %.1f ms, epoll %.1f ms for %d quiet NOWAIT passes each (ratio %.2f), fd fired %d times\n",
           u * 1e3, e * 1e3, QP_PASSES, e > 0. ? u / e : 0., qp_fired);
    OK(qp_fired == 0 && e > 0. && u <= 2.0 * e, name);
}

/* ---- io_uring: a BLOCKING wait still honours its timer deadline (the positive control of QB-81) ----
   The fix arms the timerfd only when the poll will sleep; this proves the sleeping path still does:
   an io_uring loop holding one 20 ms timer, run blocking, must return in about 20 ms -- neither at
   once (a deadline never armed would wake on nothing... or hang) nor much later. */
static void test_iouring_blocking_timer(void) {
    const char *name = "io_uring: a blocking run over a 20 ms timer returns in 15..500 ms (the timerfd is still armed for a real sleep -- QB-81)";
    struct ev_loop *l; ev_timer t; ev_tstamp read_at, t0, dt;
    if (!(ev_supported_backends() & EVBACKEND_IOURING)) { SKIP(name, "io_uring not compiled in"); return; }
    l = ev_loop_new(EVBACKEND_IOURING);
    if (!l) { SKIP(name, "io_uring unavailable at runtime"); return; }
    tick_fired = 0;
    read_at = ev_time(); /* before the loop's time, which the timer counts from, is read again */
    ev_now_update(l);
    ev_timer_init(&t, tick_cb, 0.020, 0.0); ev_timer_start(l, &t);
    t0 = ev_time();
    ev_run(l, 0);
    dt = ev_time() - t0;
    ev_timer_stop(l, &t);
    printf("        blocking run over a 20 ms timer under io_uring returned after %.1f ms\n", dt * 1e3);
    OK(tick_fired == 1 && dt + t0 - read_at >= 0.015 && dt <= 0.5, name);
    ev_loop_destroy(l);
}

/* ---- io_uring: non-blocking passes over more ready descriptors than the completion queue holds (QB-1284) ----
   The ring has 64 submission entries and a completion queue of twice that. With 300 descriptors ready at once their
   completions overflow it: the kernel keeps the surplus aside, raises IORING_SQ_CQ_OVERFLOW, and from then on every
   completion joins that backlog until an io_uring_enter(GETEVENTS) brings it into the ring. The loop wakes through
   poll(2) on the ring and never enters for completions, so the pass asks for them itself when the flag is up -- the
   non-blocking pass in its own code since it was split from the blocking one. Without that, the first 128 descriptors
   are told once and nobody is told again. Each descriptor stays ready (its byte is left in the pipe): after fifty
   passes every one of the 300 has been told several times. The blocking pass asks the same way, in its own code:
   fifty EVRUN_ONCE passes then tell every descriptor again, and none waits for the 50 ms timer beside them: read around
   the wait itself, by the loop's release and acquire callbacks -- a host that stops a pass lets the timer fire unwaited.
   Linux 5.5 to 5.12 also refuse a submission while such a backlog stands (EBUSY, until the queue is read): there the
   reify of these 300 meets it, reads the queue and submits again -- test-linux-internals makes that refusal on any
   kernel. */
#define OV_FDS 300
static int ov_hits[OV_FDS];
static void ov_cb(struct ev_loop *l, ev_io *w, int r) { (void)l; (void)r; ++*(int *) w->data; }
static ev_tstamp ov_released, ov_waited; /* the longest wait */
static void ov_release_cb(struct ev_loop *l) { (void)l; ov_released = ev_time(); }
static void ov_acquire_cb(struct ev_loop *l) { ev_tstamp const waited = ev_time() - ov_released; (void)l; if (waited > ov_waited) ov_waited = waited; }
static void test_iouring_nowait_overflow(void) {
    const char *name = "io_uring: fifty non-blocking passes over 300 ready descriptors, more than the completion queue holds, tell every one of them at least five times (QB-1284)";
    const char *wait = "io_uring: fifty blocking passes over the same 300 tell every one of them at least five times, and none waits for the 50 ms timer beside them (QB-1284)";
    static ev_io w[OV_FDS]; static int fds[OV_FDS][2];
    struct ev_loop *l; struct rlimit rl; int i, n = 0, least, most, pass; ev_timer t; ev_tstamp t0, took;
    if (!(ev_supported_backends() & EVBACKEND_IOURING)) { SKIP(name, "io_uring not compiled in"); SKIP(wait, "io_uring not compiled in"); return; }
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || (rlim_t) (2 * OV_FDS + 64) > rl.rlim_cur) { SKIP(name, "not enough descriptors for 300 pipes"); SKIP(wait, "not enough descriptors for 300 pipes"); return; }
    l = ev_loop_new(EVBACKEND_IOURING);
    if (!l) { SKIP(name, "io_uring unavailable at runtime"); SKIP(wait, "io_uring unavailable at runtime"); return; }
    for (i = 0; i < OV_FDS; ++i) {
        if (pipe(fds[i]) != 0) break;
        if (write(fds[i][1], "x", 1) != 1) { close(fds[i][0]); close(fds[i][1]); break; }
        ov_hits[i] = 0;
        ev_io_init(&w[i], ov_cb, fds[i][0], EV_READ); w[i].data = &ov_hits[i];
        ev_io_start(l, &w[i]);
        ++n;
    }
    if (n == OV_FDS) {
        for (pass = 0; pass < 50; ++pass) ev_run(l, EVRUN_NOWAIT);
        least = most = ov_hits[0];
        for (i = 1; i < OV_FDS; ++i) { if (ov_hits[i] < least) least = ov_hits[i]; if (ov_hits[i] > most) most = ov_hits[i]; }
        printf("        300 ready descriptors under io_uring, fifty non-blocking passes: each told between %d and %d times\n", least, most);
        OK(least >= 5, name);
        for (i = 0; i < OV_FDS; ++i) ov_hits[i] = 0;
        tick_fired = 0;
        ov_waited  = 0.;
        ev_set_loop_release_cb(l, ov_release_cb, ov_acquire_cb);
        t0 = ev_time();
        for (pass = 0; pass < 50; ++pass) {
            ev_now_update(l); /* armed from now, not from the loop's last pass */
            ev_timer_init(&t, tick_cb, 0.05, 0.0); ev_timer_start(l, &t);
            ev_run(l, EVRUN_ONCE);
            ev_timer_stop(l, &t);
        }
        took  = ev_time() - t0;
        ev_set_loop_release_cb(l, 0, 0);
        least = most = ov_hits[0];
        for (i = 1; i < OV_FDS; ++i) { if (ov_hits[i] < least) least = ov_hits[i]; if (ov_hits[i] > most) most = ov_hits[i]; }
        printf("        fifty blocking passes, a 50 ms timer beside them: each told between %d and %d times, the timer fired %d time(s), the longest wait %.3f s, in %.3f s\n", least, most, tick_fired, ov_waited, took);
        OK(least >= 5 && ov_waited < 0.04, wait);
    } else {
        SKIP(name, "300 pipes could not be made");
        SKIP(wait, "300 pipes could not be made");
    }
    for (i = 0; i < n; ++i) { ev_io_stop(l, &w[i]); close(fds[i][0]); close(fds[i][1]); }
    ev_loop_destroy(l);
}

/* ---- epoll: a blocking wait under a millisecond is honoured under a millisecond (QB-196) ---- */
/* epoll_wait takes whole milliseconds and libev rounds UP, so a blocking run over a 200 us timer
 * slept a full millisecond on this backend: measured in qb's core, a 100 us timer on a parked
 * thread fired 1010 us late. Through epoll_pwait2 the kernel honours a timespec to the thread's
 * timer slack (50 us by default). The MINIMUM is kept, and the first round under 800 us is enough: the
 * millisecond path cannot return before 1 ms, so that round is the nanosecond path and nothing else, and
 * a loaded host only ever moves a round upward -- twenty in a row at times, hence five hundred at
 * most, each of those past the bound printed; a round that did not fire its timer is judged at once. The kernel is asked first, the same question the loop asks at init: where the call does not
 * work -- a kernel without it (< 5.11), a filter that refuses it -- the loop waits through epoll_wait
 * and the case is a SKIP, never a FAIL. */
static void test_epoll_ns_wait(void) {
    const char *name = "epoll: a blocking run over a 200 us timer returns under 800 us at least once in 500 (epoll_pwait2 -- QB-196)";
#if EV_USE_EPOLL_PWAIT2
    struct ev_loop *l; ev_timer t; ev_tstamp best = 1.0; int i, late = 0;
    if (!(ev_supported_backends() & EVBACKEND_EPOLL)) { SKIP(name, "epoll not compiled in"); return; }
    {
        struct timespec zero = {0, 0}; struct epoll_event e[1];
        int fd = epoll_create1(0), r = fd >= 0 ? epoll_pwait2(fd, e, 1, &zero, 0) : 0;
        if (fd >= 0) close(fd);
        if (r < 0) { SKIP(name, "epoll_pwait2 does not work here: a kernel without it (Linux < 5.11), or a filter that refuses it"); return; }
    }
    l = ev_loop_new(EVBACKEND_EPOLL | EVFLAG_NOENV);
    if (!l || ev_backend(l) != EVBACKEND_EPOLL) { SKIP(name, "epoll unavailable at runtime"); if (l) ev_loop_destroy(l); return; }
    for (i = 0; i < 500 && best >= 0.0008; ++i) {
        ev_tstamp t0, dt;
        tick_fired = 0;
        ev_timer_init(&t, tick_cb, 0.0002, 0.0); ev_timer_start(l, &t);
        t0 = ev_clock_now();
        ev_run(l, 0);
        dt = ev_clock_now() - t0;
        ev_timer_stop(l, &t);
        if (tick_fired != 1) { best = 1.0; break; }
        if (dt < best) best = dt;
        if (dt >= 0.0008) printf("%s%.0f", late++ ? " " : "  NOTE  epoll, a run over a 200 us timer: made again after these, not under 800 us: ", dt * 1e6);
    }
    if (late) printf("\n");
    printf("        blocking run over a 200 us timer under epoll: the best of %d returned after %.0f us\n", i, best * 1e6);
    OK(best < 0.0008, name);
    ev_loop_destroy(l);
#else
    SKIP(name, "epoll_pwait2 not declared by this libc (glibc < 2.35)");
#endif
}

/* ---- io_uring: descriptor 0 is watched like any other (QB-336) ----
   The backend tags each POLL_ADD fd | generation << 32, and the first registration of descriptor 0
   carries generation 0 -- the tag 0, which the completion drain discarded as if it were a sentinel,
   before delivering the readiness or re-arming the one-shot poll: a watcher on fd 0 (stdin, or the
   first socket of a daemon that closed it) never fired. Descriptor 0 becomes a pipe's read end
   BEFORE the loop is created, so neither the ring nor its timerfd can take the number, and the
   watcher is driven twice: the second event needs the re-arm the first completion schedules. The
   control: stopped, the watcher reports nothing (its poll removed, the cancelled completion of the
   old generation ignored); restarted -- generation 1, a nonzero tag -- it reports the byte that
   arrived meanwhile. */
static int fd0_hits;
static void fd0_cb(struct ev_loop *l, ev_io *w, int r) {
    char c;
    if ((r & EV_READ) && read(w->fd, &c, 1) == 1) ++fd0_hits;
    ev_break(l, EVBREAK_ALL);
}
static void test_iouring_fd_zero(void) {
    const char *name = "io_uring: a watcher on descriptor 0 fires, and fires again after its one-shot re-arm (tag 0 is not a sentinel -- QB-336)";
    const char *ctl  = "io_uring: control -- stopped, the fd 0 watcher is silent; restarted (generation 1) it reports the byte that came meanwhile";
    struct ev_loop *l; ev_io w; ev_timer wd; int fds[2], saved, i, first = 0, silent = 0;
    if (!(ev_supported_backends() & EVBACKEND_IOURING)) { SKIP(name, "io_uring not compiled in"); SKIP(ctl, "io_uring not compiled in"); return; }
    saved = dup(0);                      /* -1 when the harness closed stdin: restored as closed */
    if (pipe(fds) != 0) { if (saved >= 0) close(saved); SKIP(name, "pipe() failed"); SKIP(ctl, "pipe() failed"); return; }
    if (fds[0] != 0) {
        if (dup2(fds[0], 0) != 0) {
            close(fds[0]); close(fds[1]); if (saved >= 0) close(saved);
            SKIP(name, "dup2 onto descriptor 0 failed"); SKIP(ctl, "dup2 onto descriptor 0 failed"); return;
        }
        close(fds[0]);
    }
    l = ev_loop_new(EVBACKEND_IOURING);
    if (l) {
        fd0_hits = 0;
        ev_io_init(&w, fd0_cb, 0, EV_READ); ev_io_start(l, &w);
        ev_timer_init(&wd, wd_cb, 2.0, 0.0);
        for (i = 0; i < 2; ++i) {
            ev_timer_set(&wd, 2.0, 0.0); ev_timer_start(l, &wd);
            if (write(fds[1], "x", 1) == 1) ev_run(l, 0);
            ev_timer_stop(l, &wd);
        }
        first = fd0_hits;
        ev_io_stop(l, &w);
        if (write(fds[1], "x", 1) == 1)
            for (i = 0; i < 4; ++i) ev_run(l, EVRUN_NOWAIT);
        silent = fd0_hits == first;
        ev_io_start(l, &w);
        ev_timer_set(&wd, 2.0, 0.0); ev_timer_start(l, &wd);
        ev_run(l, 0);
        ev_timer_stop(l, &wd);
        ev_io_stop(l, &w);
        ev_loop_destroy(l);
    }
    close(fds[1]);
    if (saved >= 0) { dup2(saved, 0); close(saved); } else close(0);
    if (!l) { SKIP(name, "io_uring unavailable at runtime"); SKIP(ctl, "io_uring unavailable at runtime"); return; }
    OK(first == 2, name);
    OK(silent && fd0_hits == first + 1, ctl);
}

/* ---- io_uring: one loop handed from thread to thread, never concurrently (QB-744) ----
   docs/ev.pod (THREADS) lets calls on one loop come from different threads as long as they never
   overlap -- the leader/follower model hands a loop around. The ring was created
   IORING_SETUP_SINGLE_ISSUER, which binds submission to the creating thread: the first SQE another
   thread submitted came back EEXIST and went to ev_syserr, abort by default. And a poll outlives the
   thread that submitted it only until it fires: the kernel then completes it -ECANCELED, which the
   drain dropped without re-arming, so the watcher went silent for good. The loop is created and
   armed on this thread, handed to a second one -- which completes this thread's poll, registers a
   watcher and re-arms it -- and handed back once the second thread has exited with its poll armed.
   A syserr callback counts instead of aborting, so the defect fails the case rather than the
   process; the mask names the rounds that timed out. */
static int  ho_hits, ho_syserr, ho_round_no, ho_missed;   /* ho_missed: bit k set = round k timed out */
static void ho_syserr_cb(const char *msg) { (void)msg; ++ho_syserr; }
static void ho_cb(struct ev_loop *l, ev_io *w, int r) {
    char c;
    if ((r & EV_READ) && read(w->fd, &c, 1) == 1) ++ho_hits;
    ev_break(l, EVBREAK_ALL);
}
struct ho_ctx { struct ev_loop *l; ev_io *w2; ev_timer *wd; int p1[2], p2[2]; };
static void ho_round(struct ev_loop *l, ev_timer *wd, int wfd) {
    int before = ho_hits;
    ev_timer_set(wd, 2.0, 0.0); ev_timer_start(l, wd);
    if (write(wfd, "x", 1) == 1) ev_run(l, 0);
    ev_timer_stop(l, wd);
    if (ho_hits == before) ho_missed |= 1 << ho_round_no;
    ++ho_round_no;
}
static void *ho_thread(void *arg) {
    struct ho_ctx *c = (struct ho_ctx *) arg;
    ho_round(c->l, c->wd, c->p1[1]);     /* a poll the first thread armed, completed while it sleeps in pthread_join */
    ev_io_start(c->l, c->w2);
    ho_round(c->l, c->wd, c->p2[1]);     /* a registration submitted from this thread */
    ho_round(c->l, c->wd, c->p2[1]);     /* its re-arm, from this thread */
    ev_run(c->l, EVRUN_NOWAIT);          /* hand over with this thread's re-arms submitted, then exit */
    return NULL;
}
static void test_iouring_thread_handoff(void) {
    const char *name = "io_uring: a loop handed between threads one at a time keeps delivering, with no syserr (no SINGLE_ISSUER binding -- QB-744)";
    struct ho_ctx c; ev_io w1, w2; ev_timer wd; pthread_t th; int started;
    if (!(ev_supported_backends() & EVBACKEND_IOURING)) { SKIP(name, "io_uring not compiled in"); return; }
    if (pipe(c.p1) != 0) { SKIP(name, "pipe() failed"); return; }
    if (pipe(c.p2) != 0) { close(c.p1[0]); close(c.p1[1]); SKIP(name, "pipe() failed"); return; }
    c.l = ev_loop_new(EVBACKEND_IOURING);
    if (!c.l) {
        close(c.p1[0]); close(c.p1[1]); close(c.p2[0]); close(c.p2[1]);
        SKIP(name, "io_uring unavailable at runtime"); return;
    }
    c.w2 = &w2; c.wd = &wd;
    ev_io_init(&w2, ho_cb, c.p2[0], EV_READ);   /* started by the second thread: its own registration */
    ho_hits = ho_syserr = ho_round_no = ho_missed = 0;
    ev_set_syserr_cb(ho_syserr_cb);
    ev_timer_init(&wd, wd_cb, 2.0, 0.0);
    ev_io_init(&w1, ho_cb, c.p1[0], EV_READ); ev_io_start(c.l, &w1);
    ho_round(c.l, &wd, c.p1[1]);         /* created and registered on this thread */
    ev_run(c.l, EVRUN_NOWAIT);           /* hand over with this thread's re-arm submitted */
    started = pthread_create(&th, NULL, ho_thread, &c) == 0;
    if (started) {
        pthread_join(th, NULL);
        ho_round(c.l, &wd, c.p2[1]);     /* back here: a poll the second thread armed before it exited */
        ho_round(c.l, &wd, c.p1[1]);
    }
    ev_set_syserr_cb(0);                 /* the default: perror + abort */
    ev_io_stop(c.l, &w1); ev_io_stop(c.l, &w2);
    ev_loop_destroy(c.l);
    close(c.p1[0]); close(c.p1[1]); close(c.p2[0]); close(c.p2[1]);
    if (!started) { SKIP(name, "pthread_create failed"); return; }
    printf("        %d of 6 hand-off rounds delivered (rounds missed: mask 0x%x), %d syserr\n", ho_hits, (unsigned) ho_missed, ho_syserr);
    OK(ho_hits == 6 && ho_syserr == 0, name);
}

#if EV_USE_LINUXAIO
/* ---- linux aio: the loop returns every allocation it made (QB-338) ----
   The backend grows two pointer arrays of its own (the per-fd iocb table and the submission batch);
   its teardown freed the iocbs the table points to but neither array, and the fallback to epoll --
   taken when the aio context cannot be regrown -- dropped them as well, after which no destroy ever
   looked at them again. The witness is libev's own allocator hook: a pass-through to realloc/free
   that counts live blocks, installed once and left in place (there is no way back to the built-in
   one, and this one behaves exactly like it). Each case must end with the count it began with. */
static long qa_live;
static int  qa_installed;
static void *qa_alloc(void *ptr, long size) {
    if (size > 0) {
        void *p = realloc(ptr, (size_t) size);
        if (p && !ptr) __atomic_add_fetch(&qa_live, 1, __ATOMIC_RELAXED);
        return p;
    }
    if (size == 0 && ptr) { __atomic_sub_fetch(&qa_live, 1, __ATOMIC_RELAXED); free(ptr); }
    return 0;
}
static long qa_now(void) {
    if (!qa_installed) { ev_set_allocator(qa_alloc); qa_installed = 1; }
    return __atomic_load_n(&qa_live, __ATOMIC_RELAXED);
}
static int la_hits;
static void la_cb(struct ev_loop *l, ev_io *w, int r) { (void)l; (void)w; if (r & EV_READ) ++la_hits; }
static long la_proc(const char *path) {
    long v = -1; FILE *f = fopen(path, "r");
    if (f) { if (fscanf(f, "%ld", &v) != 1) v = -1; fclose(f); }
    return v;
}
/* The capacity the kernel gives the backend's first context (io_setup of 15 requests; the kernel
   scales it by the CPU count): one more fd than this in flight cannot fit and forces the regrow. */
static int la_first_ring_capacity(void) {
    aio_context_t ctx = 0; int nr;
    if (syscall(SYS_io_setup, 15, &ctx) != 0) return -1;
    nr = (int) ((const unsigned *) (uintptr_t) ctx)[1];   /* struct aio_ring { id, nr, ... } */
    syscall(SYS_io_destroy, ctx);
    return nr;
}
/* n duplicates of one pipe read end, each with its own watcher: one byte makes all of them ready. */
static int la_watch(struct ev_loop *l, ev_io *ws, int *dups, int from, int to, int rfd) {
    int i;
    for (i = from; i < to; ++i) {
        if ((dups[i] = dup(rfd)) < 0) return i;
        ev_io_init(&ws[i], la_cb, dups[i], EV_READ); ev_io_start(l, &ws[i]);
    }
    return to;
}
static void la_unwatch(struct ev_loop *l, ev_io *ws, int *dups, int n) {
    int i;
    for (i = 0; i < n; ++i) { ev_io_stop(l, &ws[i]); close(dups[i]); }
}
/* Passes until every watcher reported (each pass re-arms all of them: the byte stays in the pipe). */
static int la_pump(struct ev_loop *l, int n) {
    int pass;
    for (pass = 0; pass < 64; ++pass) {
        la_hits = 0;
        ev_run(l, EVRUN_NOWAIT);
        if (la_hits >= n) return 1;
    }
    return 0;
}
static void test_linuxaio_lifecycle(void) {
    const char *name = "linux aio: three create / deliver / destroy cycles end with every allocation returned (QB-338)";
    long before; int cycle, delivered = 1, fds[2];
    if (!(ev_supported_backends() & EVBACKEND_LINUXAIO)) { SKIP(name, "linux aio not available on this kernel"); return; }
    if (pipe(fds) != 0) { SKIP(name, "pipe() failed"); return; }
    before = qa_now();
    for (cycle = 0; cycle < 3; ++cycle) {
        struct ev_loop *l = ev_loop_new(EVBACKEND_LINUXAIO);
        ev_io w; int dup0;
        if (!l || ev_backend(l) != EVBACKEND_LINUXAIO) {
            if (l) ev_loop_destroy(l);
            close(fds[0]); close(fds[1]);
            SKIP(name, "linux aio unavailable at runtime (io_setup refused)"); return;
        }
        if (write(fds[1], "x", 1) != 1) delivered = 0;
        if (la_watch(l, &w, &dup0, 0, 1, fds[0]) != 1) delivered = 0;
        else {
            delivered = delivered && la_pump(l, 1);
            la_unwatch(l, &w, &dup0, 1);
        }
        { char c; if (read(fds[0], &c, 1) != 1) delivered = 0; }
        ev_loop_destroy(l);
    }
    close(fds[0]); close(fds[1]);
    printf("        %ld block(s) still live after three linux aio loops were destroyed\n", qa_now() - before);
    OK(delivered && qa_now() == before, name);
}
/* More fds in flight than the first context holds: io_submit answers EAGAIN, the backend destroys
   the context and sets up a larger one (the arrays are KEPT -- they are about to be reused), and
   every watcher still reports, from the aio backend. */
/* The system's aio quota (fs.aio-max-nr) is one for every process, and the fallback case below takes all of it on
   purpose: a regrow another process of this suite makes at that moment is refused its larger context (io_setup:
   EAGAIN) and goes on as epoll, as it must -- twelve suites at once had this case red in nine. A run that would fail
   is made again, three in all; then io_setup itself is asked what the loop's regrow asks, context after context
   (linuxaio_nr_events() in ev_linuxaio.c: 15 requests doubled at each regrow, rounded to the ring's pages), until one
   holds the descriptors: EAGAIN on the way is the quota, a SKIP that says so; any other answer, and the case fails. */
static int la_regrow_size(int iteration) {
    int requests = 15 << iteration, one_page = (4096 / 32) / 2, first_page = ((4096 - 32) / 32 - 2) / 2;
    return requests > first_page ? requests / one_page * one_page + first_page : requests;
}
static int la_quota_refuses(int n, int *size) {
    int k;
    for (k = 1; k < 16; ++k) {
        aio_context_t ctx = 0; int cap;
        *size = la_regrow_size(k);
        if (syscall(SYS_io_setup, *size, &ctx) != 0) return errno == EAGAIN;
        cap = (int) ((const unsigned *) (uintptr_t) ctx)[1];
        syscall(SYS_io_destroy, ctx);
        if (cap > n) return 0;
    }
    return 0;
}
static void test_linuxaio_regrow(void) {
    const char *name = "linux aio: more fds than the first context holds regrow it in place -- every watcher reports, still on aio, and teardown returns every allocation (QB-338)";
    long before; int cap, n, got, fds[2], delivered, still_aio, attempt, size = 0; struct ev_loop *l;
    static ev_io ws[4096]; static int dups[4096]; struct rlimit rl;
    if (!(ev_supported_backends() & EVBACKEND_LINUXAIO)) { SKIP(name, "linux aio not available on this kernel"); return; }
    cap = la_first_ring_capacity();
    if (cap <= 0) { SKIP(name, "io_setup refused"); return; }
    n = cap + 16;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || (rlim_t) n + 64 > rl.rlim_cur || n > 4096) {
        SKIP(name, "not enough descriptors to overflow the first aio context"); return;
    }
    for (attempt = 1;; ++attempt) {
        if (pipe(fds) != 0) { SKIP(name, "pipe() failed"); return; }
        before = qa_now();
        l = ev_loop_new(EVBACKEND_LINUXAIO);
        if (!l || ev_backend(l) != EVBACKEND_LINUXAIO) {
            if (l) ev_loop_destroy(l);
            close(fds[0]); close(fds[1]);
            SKIP(name, "linux aio unavailable at runtime (io_setup refused)"); return;
        }
        got = la_watch(l, ws, dups, 0, n, fds[0]);
        delivered = got == n && write(fds[1], "x", 1) == 1 && la_pump(l, n);
        still_aio = ev_backend(l) == EVBACKEND_LINUXAIO;
        la_unwatch(l, ws, dups, got);
        ev_loop_destroy(l);
        close(fds[0]); close(fds[1]);
        printf("        run %d: first context holds %d, %d fds in flight: all reported=%d, backend still aio=%d, %ld block(s) live after destroy\n",
               attempt, cap, n, delivered, still_aio, qa_now() - before);
        if ((delivered && still_aio && qa_now() == before) || attempt == 3) break;
    }
    if (delivered && !still_aio && qa_now() == before && la_quota_refuses(n, &size)) {
        char why[240];
        snprintf(why, sizeof why, "three runs went on as epoll, every watcher told, and io_setup answers EAGAIN to the %d requests a regrow asks: the system's aio quota (fs.aio-max-nr) is taken by other processes",
                 size);
        SKIP(name, why);
        return;
    }
    OK(delivered && still_aio && qa_now() == before, name);
}
/* The same overflow with the system-wide aio quota taken (/proc/sys/fs/aio-max-nr): the larger
   context cannot be set up, so the backend falls back to epoll for good. It must keep delivering,
   and its teardown -- epoll's, now -- must still return the aio arrays. The quota is held only for
   the passes that trigger the fallback and released at once. */
static void test_linuxaio_fallback(void) {
    const char *name = "linux aio: when the context cannot be regrown the loop falls back to epoll, keeps delivering, and teardown returns every allocation (QB-338)";
    long before, max_nr, used, spare; int cap, n, got, fds[2], delivered, fell_back; struct ev_loop *l;
    aio_context_t hog = 0;
    static ev_io ws[4096]; static int dups[4096]; struct rlimit rl;
    if (!(ev_supported_backends() & EVBACKEND_LINUXAIO)) { SKIP(name, "linux aio not available on this kernel"); return; }
    cap = la_first_ring_capacity();
    if (cap <= 0) { SKIP(name, "io_setup refused"); return; }
    n = cap + 16;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || (rlim_t) n + 64 > rl.rlim_cur || n > 4096) {
        SKIP(name, "not enough descriptors to overflow the first aio context"); return;
    }
    if (pipe(fds) != 0) { SKIP(name, "pipe() failed"); return; }
    before = qa_now();
    l = ev_loop_new(EVBACKEND_LINUXAIO);
    if (!l || ev_backend(l) != EVBACKEND_LINUXAIO) {
        if (l) ev_loop_destroy(l);
        close(fds[0]); close(fds[1]);
        SKIP(name, "linux aio unavailable at runtime (io_setup refused)"); return;
    }
    got = la_watch(l, ws, dups, 0, n, fds[0]);
    max_nr = la_proc("/proc/sys/fs/aio-max-nr");
    used   = la_proc("/proc/sys/fs/aio-nr");
    spare  = max_nr - used;
    fell_back = 0; delivered = 0;
    if (got == n && max_nr > 0 && used >= 0 && spare > 0 && spare <= (1L << 18)
        && syscall(SYS_io_setup, (unsigned) spare, &hog) == 0) {
        /* The regrow frees the loop's 15 requests and asks for 30: it must not fit. Another
           process that released aio contexts meanwhile would let it, which is a SKIP, not a FAIL. */
        if (max_nr - la_proc("/proc/sys/fs/aio-nr") >= 15) {
            syscall(SYS_io_destroy, hog);
            la_unwatch(l, ws, dups, got);
            ev_loop_destroy(l);
            close(fds[0]); close(fds[1]);
            SKIP(name, "the system aio quota moved under the test"); return;
        }
        if (write(fds[1], "x", 1) == 1) {
            int pass;
            for (pass = 0; pass < 8 && ev_backend(l) == EVBACKEND_LINUXAIO; ++pass) ev_run(l, EVRUN_NOWAIT);
        }
        syscall(SYS_io_destroy, hog);
        fell_back = ev_backend(l) == EVBACKEND_EPOLL;
        delivered = fell_back && la_pump(l, n);
    } else {
        la_unwatch(l, ws, dups, got);
        ev_loop_destroy(l);
        close(fds[0]); close(fds[1]);
        SKIP(name, "the aio quota could not be taken (aio-max-nr too large, or raced)"); return;
    }
    la_unwatch(l, ws, dups, got);
    ev_loop_destroy(l);
    close(fds[0]); close(fds[1]);
    printf("        %d fds, quota taken: fell back to epoll=%d, all reported after=%d, %ld block(s) live after destroy\n",
           n, fell_back, delivered, qa_now() - before);
    OK(fell_back && delivered && qa_now() == before, name);
}
#endif
#endif

/* ---- the loop's clock: sub-millisecond, and it never steps back (QB-193) ---- */
/* On Windows libev read both its clocks from GetSystemTimeAsFileTime, the system tick -- 1 to
 * 15.6 ms steps -- and judged every timer against it; qev reads QueryPerformanceCounter. A
 * timer started and run inside one tick is the shape test_io_count begins with, and it is why
 * that case failed on MSVC before this one existed.
 * The loop's readings BRACKET the 50 ms window (Huly QB-1056): the first is taken before the
 * window opens, one more after it closed, and the wall clock is read around both. Read the other
 * way round -- the window opened, then the first reading, the last one before the check that
 * closed it -- a preemption at either end left the loop's clock measuring less than the 50 ms, and
 * the test failed about once in ten runs on a loaded host. The upper bound is the wall time the
 * readings actually spanned, not a constant a long stall can exceed. A stall inside the window
 * leaves no time to read in: a window with too few readings is opened again, five at most and each
 * said, when two readings back to back were a millisecond or more apart -- the system tick moves a
 * few times in every one of them. */
static ev_tstamp clock_reading(struct ev_loop *l, ev_tstamp last, int *distinct, int *backwards) {
    ev_tstamp now;
    ev_now_update(l);
    now = ev_now(l);
    if (now != last) ++*distinct;
    if (now < last) ++*backwards;
    return now;
}
static void test_clock_resolution(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_tstamp w0, w1, t0, t, read_at, stopped, first, last;
    int distinct = 0, backwards = 0, tries = 0;
    do {
        distinct = 0;
        w0 = ev_time();
        ev_now_update(l);
        first = last = ev_now(l);
        t0 = read_at = ev_time();
        stopped = 0.;
        while ((t = ev_time()) - t0 < 0.05) { /* 50 ms of back-to-back reads */
            if (t - read_at > stopped) stopped = t - read_at;
            read_at = t;
            last = clock_reading(l, last, &distinct, &backwards);
        }
        if (t - read_at > stopped) stopped = t - read_at;
        last = clock_reading(l, last, &distinct, &backwards); /* after the window closed */
        w1 = ev_time();
    } while (distinct < 1000 && made_again("50 ms of back-to-back reads, the longest time between two", &tries, 5, stopped, 0.001));
    OK(distinct >= 1000, "ev_now moves at least 1000 times in 50 ms of back-to-back reads: a clock finer than 50 us, not the system tick");
    OK(backwards == 0, "ev_now never steps back across back-to-back reads");
    OK(last - first >= 0.045 && last - first <= w1 - w0 + 0.005, "and the loop's clock measures the 50 ms the wall clock did, and no more than the wall clock spanned");
    ev_loop_destroy(l);
}

/* ---- the loop's clock is the one std::chrono::steady_clock reads (Huly QB-1181) ---- */
/* A timer runs on the loop's clock and a C++ embedder measures its waits on steady_clock, so a
 * wait armed for d ends no earlier than d on steady_clock only if they are ONE clock. On Apple
 * they were not: CLOCK_MONOTONIC there is the wall clock less the boot time -- microsecond steps,
 * slewed by every correction timed makes -- while libc++'s steady_clock reads CLOCK_MONOTONIC_RAW;
 * the loop read 8.3 s ahead of it, ran 16.6 ppm fast after a correction, and a qb wait of 50 ms
 * measured 27 us short. One clock: a reading of ev_clock_now() lies between two readings of the
 * clock steady_clock reads -- CLOCK_MONOTONIC_RAW on Apple, CLOCK_MONOTONIC on the other POSIX
 * systems, QueryPerformanceCounter on Windows, or the EV_MONOTONIC_CLOCK a build defines for both
 * -- to the rounding of the conversion. */
static ev_tstamp steady_seconds(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER        c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (ev_tstamp) c.QuadPart / (ev_tstamp) freq.QuadPart;
#else
    struct timespec ts = { 0, 0 };
# if defined(EV_MONOTONIC_CLOCK)
    const clockid_t id = EV_MONOTONIC_CLOCK; /* the build chose the clock for its steady_clock (docs/ev.pod) */
# elif defined(__APPLE__)
    const clockid_t id = CLOCK_MONOTONIC_RAW;
# else
    const clockid_t id = CLOCK_MONOTONIC;
# endif
    if (clock_gettime(id, &ts) != 0)
        return -1.; /* a clock the system refuses: no reading lies in [-1, -1] */
    return (ev_tstamp) ts.tv_sec + (ev_tstamp) ts.tv_nsec * 1e-9;
#endif
}
static void test_clock_source(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO); /* the monotonic probe runs with the first loop */
    ev_tstamp worst = 0.;
    int i, outside = 0;
    for (i = 0; i < 1000; ++i) {
        ev_tstamp s0 = steady_seconds(), c = ev_clock_now(), s1 = steady_seconds();
        ev_tstamp off = c < s0 ? s0 - c : c > s1 ? c - s1 : 0.;
        if (off > 1e-7) { ++outside; if (off > worst) worst = off; }
    }
    if (outside) printf("  (ev_clock_now fell outside the bracket %d times in 1000, by up to %.3f us)\n", outside, worst * 1e6);
    OK(outside == 0, "ev_clock_now reads the clock steady_clock reads: every reading lies between two of it");
    ev_loop_destroy(l);
}

#ifdef QEV_TEST_SECCOMP
/* ---- a system call the loop can do without, refused by a seccomp filter (QB-1284) ----
 * A filter written before a call existed answers it with the errno the filter was written with -- EPERM in most: a
 * container runtime's default profile, a service's SystemCallFilter= --, where a kernel older than the call answers
 * ENOSYS. A loop that takes every answer but ENOSYS for "the call is there" believes it has epoll_pwait2 under such a
 * filter: its first blocking wait fails, and a wait that fails ends the process ("(libev) epoll_wait: Operation not
 * permitted", SIGABRT). The rule each such question of the loop follows: a call serves only if it WORKED when the loop
 * asked; refused, whatever the errno, the loop takes the path it has for a kernel without the call -- epoll_wait for
 * epoll_pwait2, the next backend asked for where one of io_uring's or linux aio's own calls is refused (io_uring_enter,
 * the timerfd_settime of io_uring's timerfd, io_submit, io_getevents: each asked once as the backend comes up, where
 * the first pass that met the refusal ended the process). A filter put on once the loop is up: further down.
 * Each case is a process of its own, since a filter is never taken off: the filter, a loop, a readable pipe and a
 * 20 ms timer, blocking passes. Its control is the same process without the filter, and must get the backend the case
 * refuses a call of: where it does not, the case would pass by having refused nothing, and is a SKIP. */
static int rc_timer, rc_io;
/* the run ends once both are told, whichever is first -- a host that stops the thread can make the timer due before the
   loop has asked for the pipe --, or by the watchdog */
static void rc_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; rc_timer = 1; if (rc_io) ev_break(l, EVBREAK_ALL); }
static void rc_io_cb(struct ev_loop *l, ev_io *w, int r) { char c; (void)r; if (read(w->fd, &c, 1) == 1) rc_io = 1; if (rc_timer) ev_break(l, EVBREAK_ALL); }
/* nr answers error from here on; so does nr2 when it is not 0 -- the number the C library makes the same call by where
   time_t is 64 bits on a 32-bit system */
static int rc_filter(int nr, int nr2, int error) {
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned int) nr, 1, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned int) (nr2 ? nr2 : nr), 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ((unsigned int) error & SECCOMP_RET_DATA)),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)};
    struct sock_fprog p = { sizeof f / sizeof f[0], f };
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p) == 0;
}
/* The process of one case. Its exit code: 0 the backend expected came up (none, where none is expected), the pipe was
   told and the timer fired; 10 no filter can be put on here; 11 no loop; 12 another backend; 13 the pipe or the timer
   was not told within the watchdog's 2 s; 14 no pipe. */
static void rc_child(int nr, int nr2, int error, unsigned ask, unsigned expect) {
    struct ev_loop *l; ev_timer t, wd; ev_io io; int p[2];
    if (error && !rc_filter(nr, nr2, error)) _exit(10);
    l = ev_loop_new(ask | EVFLAG_NOENV);
    if (!expect) _exit(l ? 12 : 0);
    if (!l) _exit(11);
    if (ev_backend(l) != expect) _exit(12);
    if (pipe(p) != 0 || write(p[1], "x", 1) != 1) _exit(14);
    ev_io_init(&io, rc_io_cb, p[0], EV_READ); ev_io_start(l, &io);
    ev_timer_init(&t, rc_timer_cb, 0.02, 0.0); ev_timer_start(l, &t);
    ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    _exit(rc_timer && rc_io ? 0 : 13);
}
/* runs it: its exit code, minus the signal that ended it, or -1000 where no process could be made or read */
static int rc_run(int nr, int nr2, int error, unsigned ask, unsigned expect) {
    struct sigaction chld, old_chld;
    int   status = 0;
    pid_t pid, got;
    memset(&chld, 0, sizeof chld);
    chld.sa_handler = SIG_DFL; /* its status is read: see the fork case below */
    sigemptyset(&chld.sa_mask);
    sigaction(SIGCHLD, &chld, &old_chld);
    pid = fork();
    if (pid == 0) rc_child(nr, nr2, error, ask, expect);
    if (pid < 0) { sigaction(SIGCHLD, &old_chld, NULL); return -1000; }
    do got = waitpid(pid, &status, 0); while (got < 0 && errno == EINTR);
    sigaction(SIGCHLD, &old_chld, NULL);
    if (got != pid) return -1000;
    return WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status);
}
/* What the kernel says of io_uring when asked without a loop: a ring that keeps what overflows its completion queue,
   an io_uring_enter of nothing, a monotonic timerfd and a timerfd_settime that disarms it. A loop asked for io_uring
   where all of that works must get it: a question of the loop's own that refused a working kernel would turn every io_uring case of this
   suite into a skip. */
static int rc_kernel_gives_iouring(void) {
#if defined(SYS_io_uring_setup) && defined(SYS_io_uring_enter)
    unsigned int      params[30]; /* struct io_uring_params: 120 octets; features is its sixth word */
    struct itimerspec its;
    int               ring, tfd, ok;
    memset(params, 0, sizeof params);
    memset(&its, 0, sizeof its);
    ring = (int) syscall(SYS_io_uring_setup, 64, params);
    if (ring < 0) return 0;
    tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    ok  = (params[5] & 2u /* IORING_FEAT_NODROP */) && syscall(SYS_io_uring_enter, ring, 0, 0, 0, 0, 0) == 0
          && tfd >= 0 && timerfd_settime(tfd, 0, &its, 0) == 0;
    if (tfd >= 0) close(tfd);
    close(ring);
    return ok;
#else
    return 0;
#endif
}
static void test_iouring_comes_up(void) {
    const char *name = "io_uring: where the kernel gives a ring that keeps its overflow, takes an io_uring_enter of nothing and a timerfd_settime, a loop asked for io_uring gets it (QB-1284)";
    struct ev_loop *l;
    if (!(ev_supported_backends() & EVBACKEND_IOURING)) { /* of the library linked, whatever this file was compiled with */
        SKIP(name, rc_kernel_gives_iouring() ? "the kernel gives it, and this library has no io_uring backend: built without it" : "this library has no io_uring backend: built without it, or a kernel older than 5.6.1");
        return;
    }
    if (!rc_kernel_gives_iouring()) { SKIP(name, "the kernel or a filter refuses one of those calls here, or this file was compiled without their numbers"); return; }
    l = ev_loop_new(EVBACKEND_IOURING | EVFLAG_NOENV);
    OK(l && ev_backend(l) == EVBACKEND_IOURING, name);
    if (l) ev_loop_destroy(l);
}
/* Whether the kernel has epoll_pwait2 at all: where it has not, a row that refuses it refuses nothing and says SKIP. */
#ifdef SYS_epoll_pwait2
# define RC_PWAIT2 SYS_epoll_pwait2
#else
# define RC_PWAIT2 (-1)
#endif
static int rc_kernel_gives_pwait2(void) {
#ifdef SYS_epoll_pwait2
    struct epoll_event e; struct timespec zero = {0, 0};
    int const fd = epoll_create1(0), r = fd >= 0 ? (int) syscall(SYS_epoll_pwait2, fd, &e, 1, &zero, NULL, 0) : -1;
    if (fd >= 0) close(fd);
    return r >= 0;
#else
    return 0;
#endif
}
/* Whether the loop's clock is the monotonic one: with none -- a library built without it, or refused it -- its times are
   the wall clock's, and once up it never arms io_uring's timerfd: a row that refuses that arming refuses nothing. The
   first loop finds the clock; every case here runs after one. */
static int rc_loop_clock_is_monotonic(void) {
    struct timespec a, b; ev_tstamp now;
# ifdef EV_MONOTONIC_CLOCK
    clockid_t const id = EV_MONOTONIC_CLOCK;
# else
    clockid_t const id = CLOCK_MONOTONIC;
# endif
    if (clock_gettime(id, &a) != 0) return 0;
    now = ev_clock_now();
    if (clock_gettime(id, &b) != 0) return 0;
    return now >= (ev_tstamp) a.tv_sec + (ev_tstamp) a.tv_nsec * 1e-9 - 1e-3 && now <= (ev_tstamp) b.tv_sec + (ev_tstamp) b.tv_nsec * 1e-9 + 1e-3;
}
#define RC_NO_ARMING "the loop's clock is the wall clock: it never arms io_uring's timerfd, and the row would refuse nothing"
static void test_refused_calls(void) {
#ifdef SYS_timerfd_settime64
# define RC_TIMERFD_SETTIME64 SYS_timerfd_settime64
#else
# define RC_TIMERFD_SETTIME64 0
#endif
    static const struct { const char *call; int nr, nr2; unsigned ask, of, expect; const char *then; } rows[] = {
#if EV_USE_EPOLL_PWAIT2 && defined(SYS_epoll_pwait2)
        {"epoll_pwait2", SYS_epoll_pwait2, 0, EVBACKEND_EPOLL, EVBACKEND_EPOLL, EVBACKEND_EPOLL, "epoll waits through epoll_wait"},
#endif
#if EV_USE_IOURING && defined(SYS_io_uring_enter)
        {"io_uring_enter", SYS_io_uring_enter, 0, EVBACKEND_IOURING | EVBACKEND_EPOLL, EVBACKEND_IOURING, EVBACKEND_EPOLL, "a loop asked for io_uring or epoll gets epoll"},
        {"io_uring_enter", SYS_io_uring_enter, 0, EVBACKEND_IOURING, EVBACKEND_IOURING, 0, "a loop asked for io_uring alone gets none"},
        {"timerfd_settime", SYS_timerfd_settime, RC_TIMERFD_SETTIME64, EVBACKEND_IOURING | EVBACKEND_EPOLL, EVBACKEND_IOURING, EVBACKEND_EPOLL, "a loop asked for io_uring or epoll gets epoll"},
#endif
#if EV_USE_LINUXAIO
        {"io_submit", SYS_io_submit, 0, EVBACKEND_LINUXAIO | EVBACKEND_EPOLL, EVBACKEND_LINUXAIO, EVBACKEND_EPOLL, "a loop asked for linux aio or epoll gets epoll"},
        {"io_getevents", SYS_io_getevents, 0, EVBACKEND_LINUXAIO | EVBACKEND_EPOLL, EVBACKEND_LINUXAIO, EVBACKEND_EPOLL, "a loop asked for linux aio or epoll gets epoll"},
#endif
        {NULL, 0, 0, 0, 0, 0, NULL}};
    static const struct { int error; const char *name; } errors[] = {{EPERM, "EPERM"}, {ENOSYS, "ENOSYS"}, {EACCES, "EACCES"}};
    size_t i, e;
    if (!rows[0].call) { SKIP("a call refused by a seccomp filter", "none of the calls is compiled in"); return; }
    for (i = 0; rows[i].call; ++i) {
        char name[320];
        int  control = rc_run(0, 0, 0, rows[i].ask, rows[i].of);
        for (e = 0; e < sizeof errors / sizeof errors[0]; ++e) {
            int r;
            snprintf(name, sizeof name, "%s refused %s by a seccomp filter: %s%s (QB-1284)", rows[i].call, errors[e].name, rows[i].then,
                     rows[i].expect ? ", its pipe told and its 20 ms timer fired through blocking passes" : "");
            if (rows[i].nr == RC_PWAIT2 && !rc_kernel_gives_pwait2()) { SKIP(name, "the kernel has no epoll_pwait2: the row would refuse nothing"); continue; }
            if (control != 0) {
                char why[160];
                snprintf(why, sizeof why, "without a filter the same request does not get the backend that makes the call here (its process ended %d)", control);
                SKIP(name, why);
                continue;
            }
            r = rc_run(rows[i].nr, rows[i].nr2, errors[e].error, rows[i].ask, rows[i].expect);
            if (r == 10) { SKIP(name, "no seccomp filter can be put on a process here"); continue; }
            if (r != 0) printf("        its process ended %d (under 0: by that signal; 11 no loop, 12 another backend, 13 not told)\n", r);
            OK(r == 0, name);
        }
    }
}

/* ---- the same calls refused once the loop is up: a filter put on the process after its loop came up (QB-1284) ----
 * A process that restricts itself once it has started -- its loop made, the call asked and working -- meets the
 * refusal at a later pass: an errno the call does not have, which the loop took for fatal, as every failure of that
 * call. The loop now goes on through the oldest path's calls: epoll_wait for epoll_pwait2, in whole milliseconds from
 * there on; an epoll loop for io_uring (io_uring_enter, the timerfd_settime of its timerfd) and for linux aio
 * (io_submit, io_getevents), every descriptor armed again. Where the filter refuses those too the loop ends as it did.
 * Each case is a process of its own: a loop on the backend that makes the call, a readable pipe and a 5 ms timer
 * through blocking passes, the calls working; then the filter; then six timers two milliseconds apart, which must
 * fire in order, the pipe written again and a 20 ms timer, and the backend the loop is on. Its control is the same
 * process without a filter, which must stay on the backend it began with. */
static ev_timer rl_t[6];
static int      rl_order[6], rl_fired;
static void rl_cb(struct ev_loop *l, ev_timer *w, int r) {
    (void)r;
    if (rl_fired < 6) rl_order[rl_fired] = (int) (w - rl_t);
    if (++rl_fired == 6) ev_break(l, EVBREAK_ALL);
}
/* Its exit code: 0 served before and after the filter, the timers in order, the loop on the backend expected after;
   10 no filter can be put on here; 11 no loop; 12 another backend before the filter; 13 not served before it; 14 no
   pipe; 15 the six timers did not all fire, or not in order; 16 the pipe or the timer not told after it; 17 another
   backend after it. `quiet`: what the loop prints as it ends is not this suite's to show. */
static void rl_child(int nr, int nr2, int error, unsigned of, unsigned then, int quiet) {
    struct ev_loop *l; ev_timer t, wd; ev_io io; int p[2], i;
    l = ev_loop_new(of | EVFLAG_NOENV);
    if (!l) _exit(11);
    if (ev_backend(l) != of) _exit(12);
    if (pipe(p) != 0 || write(p[1], "x", 1) != 1) _exit(14);
    ev_io_init(&io, rc_io_cb, p[0], EV_READ); ev_io_start(l, &io);
    ev_timer_init(&t, rc_timer_cb, 0.005, 0.0); ev_timer_start(l, &t);
    ev_timer_init(&wd, wd_cb, 2.0, 2.0); ev_timer_start(l, &wd);
    ev_run(l, 0);
    if (!rc_timer || !rc_io) _exit(13);
    if (quiet) { int n = open("/dev/null", O_WRONLY); if (n >= 0) dup2(n, 2); }
    if (error && !rc_filter(nr, nr2, error)) _exit(10);
    for (i = 0; i < 6; ++i) { ev_timer_init(&rl_t[i], rl_cb, 0.002 * (i + 1), 0.0); ev_timer_start(l, &rl_t[i]); }
    ev_run(l, 0);
    if (rl_fired != 6) _exit(15);
    for (i = 0; i < 6; ++i) if (rl_order[i] != i) _exit(15);
    rc_timer = rc_io = 0;
    if (write(p[1], "x", 1) != 1) _exit(14);
    ev_timer_set(&t, 0.02, 0.0); ev_timer_start(l, &t);
    ev_timer_again(l, &wd); /* two seconds of its own */
    ev_run(l, 0);
    if (!rc_timer || !rc_io) _exit(16);
    for (i = 0; i < 2; ++i) { /* a pipe told by the last pass alone is asked for again by the next, which may be the first refused */
        ev_timer_set(&t, 0.001, 0.0); ev_timer_start(l, &t);
        ev_run(l, 0);
    }
    _exit(ev_backend(l) == then ? 0 : 17);
}
static int rl_run(int nr, int nr2, int error, unsigned of, unsigned then, int quiet) {
    struct sigaction chld, old_chld;
    int   status = 0;
    pid_t pid, got;
    memset(&chld, 0, sizeof chld);
    chld.sa_handler = SIG_DFL;
    sigemptyset(&chld.sa_mask);
    sigaction(SIGCHLD, &chld, &old_chld);
    pid = fork();
    if (pid == 0) rl_child(nr, nr2, error, of, then, quiet);
    if (pid < 0) { sigaction(SIGCHLD, &old_chld, NULL); return -1000; }
    do got = waitpid(pid, &status, 0); while (got < 0 && errno == EINTR);
    sigaction(SIGCHLD, &old_chld, NULL);
    if (got != pid) return -1000;
    return WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status);
}
/* ---- a refusal is not answered by trying again for ever (QB-1284) ----
 * A loop that noted a refusal and never changed the call would make its pass again at once, for ever: the timers
 * would fire and the pipe be told all the same, and no case above would see it. Each case is a process of its own,
 * all side by side: a loop that has served, the filter, a quiet descriptor to arm -- a submission is pending as the
 * wait begins --, then one second of waiting for a timer with no event. Counted: the passes the loop makes in that
 * second -- which a loaded host does not move -- and, as a second witness with a wide margin, the processor time of
 * the thread (CLOCK_THREAD_CPUTIME_ID). Beside them the same loops with no filter; the epoll one is the loop born on
 * epoll that the others become. Measured on Linux 6.6: one pass with no filter; one for epoll_pwait2, the refused wait
 * made again inside it; two for linux aio; four for io_uring -- the refusal noted, the change, a wait the kernel ends
 * some tens of milliseconds later as it takes the closed ring down, the wait. A loop that tries again for ever makes
 * hundreds of thousands, and spends the second on the processor. */
struct sp_result { int code, passes; unsigned backend; double cpu; };
static void sp_child(int out, int nr, int nr2, int error, unsigned of) {
    struct ev_loop *l; ev_timer t, wd; ev_io io, quiet; int p[2], q[2]; struct sp_result r; struct timespec c0, c1; ev_tstamp began;
    memset(&r, 0, sizeof r);
    r.code = 11;
    l = ev_loop_new(of | EVFLAG_NOENV);
    if (l) {
        r.code = 12;
        if (ev_backend(l) == of) {
            r.code = 14;
            if (pipe(p) == 0 && pipe(q) == 0 && write(p[1], "x", 1) == 1) {
                ev_io_init(&io, rc_io_cb, p[0], EV_READ); ev_io_start(l, &io);
                ev_timer_init(&t, rc_timer_cb, 0.005, 0.0); ev_timer_start(l, &t);
                ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
                ev_run(l, 0);
                ev_timer_stop(l, &wd);
                r.code = 13;
                if (rc_timer && rc_io) {
                    r.code = 10;
                    if (!error || rc_filter(nr, nr2, error)) {
                        ev_io_init(&quiet, rc_io_cb, q[0], EV_READ); ev_io_start(l, &quiet);
                        rc_timer = 0;
                        ev_now_update(l);
                        ev_timer_set(&t, 1.0, 0.0); ev_timer_start(l, &t);
                        began = ev_time();
                        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c0);
                        while (!rc_timer && ev_time() - began < 5.) { ev_run(l, EVRUN_ONCE); ++r.passes; }
                        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1);
                        r.cpu     = (double) (c1.tv_sec - c0.tv_sec) + (double) (c1.tv_nsec - c0.tv_nsec) * 1e-9;
                        r.backend = ev_backend(l);
                        r.code    = rc_timer ? 0 : 15;
                    }
                }
            }
        }
    }
    if (write(out, &r, sizeof r) != (ssize_t) sizeof r) _exit(1);
    _exit(0);
}
#define SP_MAX 16
static void test_refusals_do_not_spin(void) {
    static const struct { const char *call; int nr, nr2; unsigned of; } rows[] = {
        {"no filter", 0, 0, EVBACKEND_EPOLL},
#if EV_USE_EPOLL_PWAIT2 && defined(SYS_epoll_pwait2)
        {"epoll_pwait2", SYS_epoll_pwait2, 0, EVBACKEND_EPOLL},
#endif
#if EV_USE_IOURING && EV_USE_EPOLL && defined(SYS_io_uring_enter)
        {"no filter", 0, 0, EVBACKEND_IOURING},
        {"io_uring_enter", SYS_io_uring_enter, 0, EVBACKEND_IOURING},
        {"timerfd_settime", SYS_timerfd_settime, RC_TIMERFD_SETTIME64, EVBACKEND_IOURING},
#endif
#if EV_USE_LINUXAIO
        {"no filter", 0, 0, EVBACKEND_LINUXAIO},
        {"io_submit", SYS_io_submit, 0, EVBACKEND_LINUXAIO},
        {"io_getevents", SYS_io_getevents, 0, EVBACKEND_LINUXAIO},
#endif
        {NULL, 0, 0, 0}};
    static const struct { int error; const char *name; } errors[] = {{ENOSYS, "ENOSYS"}, {EPERM, "EPERM"}};
    struct { size_t row; int error; const char *ename; pid_t pid; int fd; struct sp_result r; int got; } c[SP_MAX];
    struct sigaction chld, old_chld;
    size_t i, e, n = 0, k;
    int    control_passes[SP_MAX];
    memset(&chld, 0, sizeof chld);
    chld.sa_handler = SIG_DFL;
    sigemptyset(&chld.sa_mask);
    sigaction(SIGCHLD, &chld, &old_chld);
    for (i = 0; rows[i].call; ++i)
        for (e = 0; e < (rows[i].nr ? sizeof errors / sizeof errors[0] : 1) && n < SP_MAX; ++e, ++n) {
            int ends[2];
            c[n].row = i; c[n].error = rows[i].nr ? errors[e].error : 0; c[n].ename = rows[i].nr ? errors[e].name : ""; c[n].got = 0; c[n].fd = -1;
            c[n].pid = -1;
            if (pipe(ends) != 0) continue;
            c[n].pid = fork();
            if (c[n].pid == 0) { close(ends[0]); sp_child(ends[1], rows[i].nr, rows[i].nr2, c[n].error, rows[i].of); }
            close(ends[1]);
            c[n].fd = ends[0];
        }
    for (k = 0; k < n; ++k) {
        int status; pid_t got;
        if (c[k].pid <= 0) continue;
        c[k].got = read(c[k].fd, &c[k].r, sizeof c[k].r) == (ssize_t) sizeof c[k].r;
        close(c[k].fd);
        do got = waitpid(c[k].pid, &status, 0); while (got < 0 && errno == EINTR);
    }
    sigaction(SIGCHLD, &old_chld, NULL);
    /* the passes of each backend's loop with no filter */
    for (k = 0; k < n; ++k)
        control_passes[k] = -1;
    for (k = 0; k < n; ++k)
        if (!rows[c[k].row].nr && c[k].got && c[k].r.code == 0)
            for (i = 0; i < n; ++i)
                if (rows[c[i].row].of == rows[c[k].row].of) control_passes[i] = c[k].r.passes;
    for (k = 0; k < n; ++k) {
        char name[400];
        const char *on = rows[c[k].row].of == EVBACKEND_EPOLL ? "epoll" : rows[c[k].row].of == EVBACKEND_IOURING ? "io_uring" : "linux aio";
        if (!rows[c[k].row].nr) {
            snprintf(name, sizeof name, "control, no filter: a loop on %s waits one second for a timer with no event in a few passes, and takes next to no processor time (QB-1284)", on);
            if (!c[k].got || c[k].r.code == 11 || c[k].r.code == 12) { SKIP(name, "no such loop here"); continue; }
            printf("        %s, no filter: %d pass(es), %.4f s of processor time, its process said %d\n", on, c[k].r.passes, c[k].r.cpu, c[k].r.code);
            OK(c[k].r.code == 0 && c[k].r.passes >= 1 && c[k].r.passes <= 4 && c[k].r.cpu < 0.25, name);
            continue;
        }
        snprintf(name, sizeof name, "%s refused %s once the %s loop is up: the second of waiting that follows takes a few passes, no more than eight beyond the same loop's with no filter, and next to no processor time -- the refusal is not answered by trying again for ever (QB-1284)",
                 rows[c[k].row].call, c[k].ename, on);
        if (rows[c[k].row].nr == RC_PWAIT2 && !rc_kernel_gives_pwait2()) { SKIP(name, "the kernel has no epoll_pwait2: the row would refuse nothing"); continue; }
        if (rows[c[k].row].nr == SYS_timerfd_settime && !rc_loop_clock_is_monotonic()) { SKIP(name, RC_NO_ARMING); continue; }
        if (control_passes[k] < 0) { SKIP(name, "without a filter the same process does not get a loop that serves here"); continue; }
        if (!c[k].got) { OK(0, name); continue; }
        if (c[k].r.code == 10) { SKIP(name, "no seccomp filter can be put on a process here"); continue; }
        printf("        %s %s on %s: %d pass(es) (%d with no filter), %.4f s of processor time, backend %u after, its process said %d\n",
               rows[c[k].row].call, c[k].ename, on, c[k].r.passes, control_passes[k], c[k].r.cpu, c[k].r.backend, c[k].r.code);
        OK(c[k].r.code == 0 && c[k].r.passes >= 1 && c[k].r.passes <= control_passes[k] + 8 && c[k].r.cpu < 0.25, name);
    }
}

static void test_late_refusals(void) {
    static const struct { const char *call; int nr, nr2; unsigned of, then; const char *how; } rows[] = {
#if EV_USE_EPOLL_PWAIT2 && defined(SYS_epoll_pwait2)
        {"epoll_pwait2", SYS_epoll_pwait2, 0, EVBACKEND_EPOLL, EVBACKEND_EPOLL, "the epoll loop waits through epoll_wait"},
#endif
#if EV_USE_IOURING && EV_USE_EPOLL && defined(SYS_io_uring_enter)
        {"io_uring_enter", SYS_io_uring_enter, 0, EVBACKEND_IOURING, EVBACKEND_EPOLL, "the io_uring loop goes on as an epoll loop"},
        {"timerfd_settime", SYS_timerfd_settime, RC_TIMERFD_SETTIME64, EVBACKEND_IOURING, EVBACKEND_EPOLL, "the io_uring loop goes on as an epoll loop"},
#endif
#if EV_USE_LINUXAIO
        {"io_submit", SYS_io_submit, 0, EVBACKEND_LINUXAIO, EVBACKEND_EPOLL, "the linux aio loop goes on as an epoll loop"},
        {"io_getevents", SYS_io_getevents, 0, EVBACKEND_LINUXAIO, EVBACKEND_EPOLL, "the linux aio loop goes on as an epoll loop"},
#endif
        {NULL, 0, 0, 0, 0, NULL}};
    static const struct { int error; const char *name; } errors[] = {{EPERM, "EPERM"}, {ENOSYS, "ENOSYS"}, {EACCES, "EACCES"}};
    size_t i, e;
    if (!rows[0].call) { SKIP("a call refused by a seccomp filter once the loop is up", "none of the calls is compiled in"); return; }
    for (i = 0; rows[i].call; ++i) {
        char name[360];
        int  control = rl_run(0, 0, 0, rows[i].of, rows[i].of, 0);
        for (e = 0; e < sizeof errors / sizeof errors[0]; ++e) {
            int r;
            snprintf(name, sizeof name, "%s refused %s by a seccomp filter put on once the loop is up: %s, six timers two milliseconds apart fire in order, its pipe is told and its 20 ms timer fires (QB-1284)",
                     rows[i].call, errors[e].name, rows[i].how);
            if (rows[i].nr == RC_PWAIT2 && !rc_kernel_gives_pwait2()) { SKIP(name, "the kernel has no epoll_pwait2: the row would refuse nothing"); continue; }
            if (rows[i].nr == SYS_timerfd_settime && !rc_loop_clock_is_monotonic()) { SKIP(name, RC_NO_ARMING); continue; }
            if (control != 0) {
                char why[200];
                snprintf(why, sizeof why, "without a filter the same process does not get, or does not keep, the backend that makes the call here (it ended %d)", control);
                SKIP(name, why);
                continue;
            }
            r = rl_run(rows[i].nr, rows[i].nr2, errors[e].error, rows[i].of, rows[i].then, 0);
            if (r == 10) { SKIP(name, "no seccomp filter can be put on a process here"); continue; }
            if (r != 0) printf("        its process ended %d (under 0: by that signal; 13 not served before the filter, 15 timers, 16 not told after it, 17 another backend after it)\n", r);
            OK(r == 0, name);
        }
    }
#if EV_USE_EPOLL_PWAIT2 && defined(SYS_epoll_pwait2) && defined(SYS_epoll_wait)
    {
        /* nothing older to wait through: the loop ends as it did, by its fatal error (SIGABRT) */
        const char *name = "epoll_pwait2 and epoll_wait both refused EPERM by a seccomp filter put on once the loop is up: the loop ends as it did, its failed wait fatal (SIGABRT; QB-1284)";
        int control = rl_run(0, 0, 0, EVBACKEND_EPOLL, EVBACKEND_EPOLL, 1), r;
        if (control != 0) SKIP(name, "without a filter the same process does not get an epoll loop that serves here");
        else {
            r = rl_run(SYS_epoll_pwait2, SYS_epoll_wait, EPERM, EVBACKEND_EPOLL, EVBACKEND_EPOLL, 1);
            if (r == 10) SKIP(name, "no seccomp filter can be put on a process here");
            else {
                if (r != -SIGABRT) printf("        its process ended %d\n", r);
                OK(r == -SIGABRT, name);
            }
        }
    }
#endif
}
#endif

#ifdef __linux__
/* ---- io_uring across a fork: the child's loop keeps its count of active watchers (QB-1284) ----
 * ev_loop_fork makes the backend again in the child: the ring's own deadline timerfd and its watcher with it. The
 * loop gives up one reference for that watcher as it starts it, so that it does not keep a run alive; made again
 * without the reference taken back first, the loop's count of active watchers was one short after each fork, and the
 * child's run over ONE timer ended at once, the timer unfired -- epoll and linux aio waited. One timer and nothing
 * else here, so that the count is the timer's alone; an alarm ends a child that waits for ever. */
static int uf_hit;
static void uf_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; uf_hit = 1; ev_break(l, EVBREAK_ALL); }
static void test_iouring_fork(void) {
    const char *name = "io_uring: after fork and ev_loop_fork, the child's run over one 50 ms timer waits for it and fires it (QB-1284)";
    struct ev_loop *l; ev_timer warm, t; struct sigaction chld, old_chld; pid_t pid, got; int status = 0;
    if (!(ev_supported_backends() & EVBACKEND_IOURING)) { SKIP(name, "io_uring not compiled in"); return; }
    l = ev_loop_new(EVBACKEND_IOURING);
    if (!l) { SKIP(name, "io_uring unavailable at runtime"); return; }
    ev_timer_init(&warm, stop_cb, 0.01, 0.0); ev_timer_start(l, &warm);
    ev_run(l, 0); /* the loop works before the fork */
    memset(&chld, 0, sizeof chld);
    chld.sa_handler = SIG_DFL; /* its status is read: see the fork case below */
    sigemptyset(&chld.sa_mask);
    sigaction(SIGCHLD, &chld, &old_chld);
    pid = fork();
    if (pid == 0) {
        ev_tstamp t0;
        alarm(10);
        ev_loop_fork(l);
        uf_hit = 0;
        t0 = ev_time();   /* before the loop's time is read, which the timer counts from */
        ev_now_update(l); /* that time dates from the run before the fork */
        ev_timer_init(&t, uf_cb, 0.05, 0.0); ev_timer_start(l, &t);
        ev_run(l, 0);
        _exit(uf_hit == 1 && ev_time() - t0 >= 0.04 ? 0 : uf_hit ? 2 : 1);
    }
    if (pid < 0) { sigaction(SIGCHLD, &old_chld, NULL); SKIP(name, "fork failed"); ev_loop_destroy(l); return; }
    do got = waitpid(pid, &status, 0); while (got < 0 && errno == EINTR);
    sigaction(SIGCHLD, &old_chld, NULL);
    if (!(got == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0))
        printf("        its process: %s %d (1: the run ended with the timer unfired; 2: it fired early; signal 14: it waited for ever)\n",
               got == pid && WIFSIGNALED(status) ? "signal" : "exit", got != pid ? -1 : WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    OK(got == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, name);
    ev_loop_destroy(l);
}
#endif

#ifndef _WIN32
/* ---- a real fork(): the child re-arms with ev_loop_fork and its loop works ---- */
static int postfork_hit;
static void postfork_cb(struct ev_loop *l, ev_timer *w, int r) { (void)w; (void)r; postfork_hit = 1; ev_break(l, EVBREAK_ALL); }
static void test_real_fork(void) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    /* Prove the loop worked pre-fork so the child result is meaningful. */
    ev_timer warm; ev_timer_init(&warm, stop_cb, 0.01, 0.0); ev_timer_start(l, &warm);
    ev_run(l, 0);
    /* SIGCHLD at its default while the child runs: ignored (as a parent may leave it at exec), the child is reaped by
       no one, waitpid() fails ECHILD and a status never read passed as 0 (qb Huly QB-1283). It is
       ignored here first, whatever this process was started with and whatever the cases before this one left -- the
       default loop an earlier case destroys stops its child watcher, which puts SIGCHLD back to its default in the
       full profile --, so that the default set next is what lets the status be read; the disposition
       found is put back after. */
    struct sigaction chld, old_chld;
    memset(&chld, 0, sizeof chld);
    chld.sa_handler = SIG_IGN;
    sigemptyset(&chld.sa_mask);
    sigaction(SIGCHLD, &chld, &old_chld);
    chld.sa_handler = SIG_DFL;
    sigaction(SIGCHLD, &chld, NULL);
    pid_t pid = fork();
    if (pid < 0) { sigaction(SIGCHLD, &old_chld, NULL); SKIP("real fork + ev_loop_fork", "fork failed"); ev_loop_destroy(l); return; }
    if (pid == 0) {
        ev_loop_fork(l); /* re-arm backend fds in the child */
        postfork_hit = 0;
        ev_timer t; ev_timer_init(&t, postfork_cb, 0.02, 0.0); ev_timer_start(l, &t);
        ev_timer wd; ev_timer_init(&wd, wd_cb, 2.0, 0.0); ev_timer_start(l, &wd);
        ev_run(l, 0);
        _exit(postfork_hit == 1 ? 0 : 1);
    }
    int   status = 0;
    pid_t got;
    do got = waitpid(pid, &status, 0); while (got < 0 && errno == EINTR);
    sigaction(SIGCHLD, &old_chld, NULL);
    OK(got == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
       "after fork + ev_loop_fork, the child's loop still fires timers (its status read)");
    ev_loop_destroy(l);
}
#else
static void test_real_fork(void) { SKIP("real fork + ev_loop_fork", "POSIX-only in this test"); }
#endif

int main(void) {
    /* unbuffered, as test-linux-internals and test-wallclock: a check that aborts -- the loop's ev_syserr -- keeps
       every line printed before it, and the one that died is the one after the last (qb Huly QB-1283) */
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("qev loop-mechanics coverage (ev %d.%d, backends=0x%x)\n",
           ev_version_major(), ev_version_minor(), ev_supported_backends());

    /* First loop creation must happen concurrently, before earlier cases warm globals. */
    test_concurrent_loop_new();
    test_multi_loop_isolation();
    test_timer_ordering();
    test_timer_repeat();
    test_timer_again();
    test_priorities();
    test_backend_unavailable();
    test_now_update();
    test_iteration_count();
    test_break_state();
    test_active_count();
    test_count_addr();
    test_io_count();
    test_feed_event();
    test_stop_inactive();
    test_destroy_detaches();
#ifndef _WIN32
    test_closed_descriptor_pass();
    test_interrupted_wait();
#endif
    test_default_loop_recreated();
#ifdef __linux__
    on_own_thread_case(test_default_loop_lives, "the default loop made three times");
    on_own_thread_case(test_fresh_clock, "the clock of a loop just made"); /* io_uring loops among them */
#else
    test_default_loop_lives();
    test_fresh_clock();
#endif
    test_many_timers();
    test_async_from_thread();
    test_nowait_async();
    test_nowait_signal();
    test_nowait_clock();
    test_clock_resolution();
    test_clock_source();
    test_nopoll();
    test_now_set();
    test_now_set_periodic();
    test_timer_next();
    test_periodic_count();
    test_timer_next_wall_read();
#if EV_ASYNC_ENABLE
    test_wake_pending();
#else
    SKIP("wake pending (ev_wake_pending_addr)", "async watchers compiled out");
#endif
#ifndef _WIN32
# if EV_ASYNC_ENABLE
    test_async_two_senders();
    test_async_pending_xthread();
# else
    SKIP("two concurrent async senders", "async watchers compiled out");
    SKIP("ev_async_pending against a cross-thread send", "async watchers compiled out");
# endif
#endif
#ifdef __linux__
    on_own_thread_case(test_iouring_quiet_nowait, "io_uring: a quiet NOWAIT pass");
    on_own_thread_case(test_iouring_blocking_timer, "io_uring: a blocking pass and its timer");
    on_own_thread_case(test_iouring_nowait_overflow, "io_uring: non-blocking passes over a completion queue that overflows");
    test_epoll_ns_wait();
    on_own_thread_case(test_iouring_fd_zero, "io_uring: descriptor 0");
    on_own_thread_case(test_iouring_thread_handoff, "io_uring: a loop handed between threads");
    on_own_thread_case(test_iouring_fork, "io_uring: a loop across a fork");
# ifdef QEV_TEST_SECCOMP
    on_own_thread_case(test_iouring_comes_up, "io_uring: a loop asked for it where the kernel gives it");
    test_refused_calls();
    test_late_refusals();
    test_refusals_do_not_spin();
# else
    SKIP("a call refused by a seccomp filter", "the kernel's headers describe no seccomp filter here");
# endif
# if EV_USE_LINUXAIO
    test_linuxaio_lifecycle();
    test_linuxaio_regrow();
    test_linuxaio_fallback();
# else
    SKIP("linux aio: lifecycle, regrow and fallback return every allocation (QB-338)", "EV_USE_LINUXAIO is 0 in this build (QB_EV_USE_LINUXAIO=OFF)");
# endif
#endif
    test_real_fork();

    printf("\n== loops: %d run, %d failed, %d skipped ==\n", g_run, g_fail, g_skip);

    /* Eighty checks are unconditional in every profile on every platform (only the
       cross-thread cases -- the concurrent loop creation and the async senders, which skip when
       a thread cannot be created --, the fork case, the signal half of the NOWAIT cases, the pipe
       halves of the io-count and NOPOLL cases, the wake-pending case of a profile without
       async watchers, the nanosecond epoll wait on a libc or kernel without epoll_pwait2, the
       refused-call cases where no filter can be put on a process, and
       the Linux backend cases where the build or the kernel lacks io_uring or aio
       can legitimately skip, and the backend probe skips only where every backend exists,
       which no platform has; of the destroyed-loop case, the five checks of its run on the default
       backend that need neither a pipe, a signal nor an optional watcher family, and the three of
       the default loop created again). A run below that floor measured nothing and must not read
       as a pass. */
    if (g_run < 80) {
        printf("== FAIL: only %d checks ran; at least 80 are unconditional ==\n", g_run);
        return 1;
    }
    return g_fail ? 1 : 0;
}
