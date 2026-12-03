/*
 * qev — white-box test of a loop built without a monotonic clock (every host but Windows).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 *
 * Built without a monotonic clock (EV_USE_MONOTONIC 0, as an embedder may build it), the loop's clock is the wall clock
 * (ev_time(): gettimeofday() with EV_USE_REALTIME 0), and the wall clock can step back. select and kqueue make a wait a
 * signal interrupted again, for the time left to the deadline the wait was sized against -- and never for more than the
 * whole wait: a wall clock stepped back under it lengthened that wait by the step, without bound (qb Huly QB-1283,
 * review 48 m1). And the step is absorbed once: the deadline moves to the whole wait from the retry that saw it, so
 * that the PASS ends at most one whole wait past the step under signals that keep interrupting it -- the deadline left
 * where it was, every retry was the whole wait again until the stepped clock caught up (review 49 d1). ev.c is compiled
 * into this test -- it links no qev -- with its gettimeofday() routed to a double whose offset a SIGALRM handler steps
 * five seconds back while the pass waits; the pass is timed on CLOCK_MONOTONIC, read here, never through the loop.
 *
 * Registered by CMake on every host but Windows. A build ev.c leaves select out of (EV_USE_SELECT 0: a host without
 * select(), Android) skips select's leg, named; one with neither select nor kqueue has no backend that makes a wait
 * again, and says so (review 49 d8).
 */
#ifndef _WIN32

/* as ev.c defines it, and as it says, before any system header: the select() this test's ev.c calls is then the one the
   library's calls (review 49 d7) */
#ifdef __APPLE__
#define _DARWIN_UNLIMITED_SELECT 1
#endif

/* the configuration the qev target compiles ev.c with, then the monotonic clock taken away -- the clock system call
   too, which would bring it back -- and the wall clock read through gettimeofday() */
#include QB_EV_CONFIG_H
#undef EV_USE_MONOTONIC
#define EV_USE_MONOTONIC 0
#undef EV_USE_REALTIME
#define EV_USE_REALTIME 0
#undef EV_USE_CLOCK_SYSCALL
#define EV_USE_CLOCK_SYSCALL 0
/* gettimeofday() declared from the system's header first, then the loop's calls routed to the double */
#include <signal.h>
#include <sys/time.h>
static volatile sig_atomic_t wc_stepped; /* set by the handler: the wall clock is five seconds behind from then on */
static int
qev_test_gettimeofday(struct timeval *tv, void *tz) {
    int const r = gettimeofday(tv, tz);
    if (r == 0 && wc_stepped)
        tv->tv_sec -= 5;
    return r;
}
#define gettimeofday(tv, tz) qev_test_gettimeofday(tv, tz)
#include "../ev.c"
#if EV_USE_MONOTONIC
#error "test-wallclock must build ev.c without a monotonic clock"
#endif
#if !EV_FEATURE_API
#error "test-wallclock takes the start of a wait from the loop's release callback (EV_FEATURE_API)"
#endif

#include <stdio.h>
#include <string.h>
#include <time.h>

static int checks, failures, skips;
static void
OK(int cond, const char *name) {
    ++checks;
    printf("  %s  %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond)
        ++failures;
}
static void
SKIP(const char *name, const char *why) {
    ++skips;
    printf("  SKIP  %s (%s)\n", name, why);
}
static double
monotonic(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double) ts.tv_sec + (double) ts.tv_nsec * 1e-9;
}

/* where the first signal landed, on CLOCK_MONOTONIC (clock_gettime is async-signal-safe), and the try's first release
   on that clock -- its wait begins --, each under 0 while there is none */
static volatile double wc_at;
static double          wc_released;
/* the first signal steps the wall clock back; the ones after it only interrupt the wait */
static void
wc_on_alarm(int s) {
    (void) s;
    if (!wc_stepped) {
        wc_at      = monotonic();
        wc_stepped = 1;
    }
}
/* the loop's release callback: run right before each blocking call of the backend, the first of a try as its wait
   begins */
static void
wc_on_release(struct ev_loop *l) {
    (void) l;
    if (wc_released < 0.)
        wc_released = monotonic();
}
static void wc_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; }

/* A 0.4 s timer; SIGALRM every 30 ms from 30 ms into the wait, the first one's handler stepping the wall clock five
   seconds back: the wait made again is the whole wait, never more, and so is the rest of the pass, whatever interrupts
   it afterwards -- 0.4 s from the first signal, bounded at 1 s for a host's timer slack (the CI's macOS select overran
   one wait by 64 ms). The time left on the stepped clock would be ~5.37 s -- one wait of that with no ceiling on it;
   with the ceiling alone, the whole wait made again at each of the ~180 signals the stepped clock takes to catch up
   (review 49 d1) -- either way a pass of ~5.4 s.
   It is timed from where the first signal landed: a host may deliver a timer signal late (the CI's macOS runner
   delivered this 30 ms one at ~0.095 s, round 49). A try witnesses only when that signal landed inside the first wait:
   at or after the try's first release -- the loop's release callback runs right before the backend's blocking call; a
   signal that landed between the arming and the wait stepped the clock before any wait was sized against it, and
   interrupted none (review 49 d6) -- and before 0.39 s. One that did not is made again, three tries at most, none
   witnessing a failure. SIGALRM is unblocked for the leg's own window, its handler installed first, and the mask put
   back: a harness may start this test with it blocked (review 49 d5; the test is one thread). The timer is not
   asserted: the loop moves its timers by the step it sees, the time the wait took included (it cannot tell them apart),
   so this one is due 0.4 s after the pass. */
static void
stepped_back_on(unsigned int flag, const char *backend) {
    char             name[240], last[96] = "";
    struct sigaction sa, old;
    struct itimerval it, off;
    sigset_t         alarm, mask;
    ev_timer         t;
    double           began, took = 0., landed = -1., waited = -1.;
    int              tries;
    struct ev_loop  *l = ev_loop_new(flag | EVFLAG_NOENV);
    snprintf(name, sizeof name, "%s: the wall clock stepped back while the pass waits", backend);
    if (!l) {
        SKIP(name, "the backend is not available on this host");
        return;
    }
    if (ev_backend(l) != flag) {
        OK(0, name);
        ev_loop_destroy(l);
        return;
    }
    ev_set_loop_release_cb(l, wc_on_release, 0);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = wc_on_alarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: the wait is interrupted, and made again by the backend */
    sigaction(SIGALRM, &sa, &old);
    sigemptyset(&alarm);
    sigaddset(&alarm, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &alarm, &mask);
    memset(&it, 0, sizeof it);
    memset(&off, 0, sizeof off);
    it.it_value.tv_usec    = 30000;
    it.it_interval.tv_usec = 30000; /* and every 30 ms after: the pass is interrupted until it ends */
    for (tries = 1; tries <= 3; ++tries) {
        wc_stepped = 0; /* the wall clock back in step, the loop catching up in its start-up pass */
        wc_at      = -1.;
        ev_run(l, EVRUN_NOWAIT); /* the loop's own start-up done before the pass measured */
        ev_now_update(l);
        ev_timer_init(&t, wc_timer_cb, 0.4, 0.);
        ev_timer_start(l, &t);
        wc_released = -1.;
        began       = monotonic();
        setitimer(ITIMER_REAL, &it, NULL);
        ev_run(l, EVRUN_ONCE);
        took = monotonic() - began;
        setitimer(ITIMER_REAL, &off, NULL);
        ev_timer_stop(l, &t);
        landed = wc_at < 0. ? -1. : wc_at - began;
        waited = wc_released < 0. ? -1. : wc_released - began;
        if (landed < 0.)
            snprintf(last, sizeof last, "never, the pass %.3f s", took);
        else if (waited < 0.)
            snprintf(last, sizeof last, "at %.3f s, the pass making no wait", landed);
        else if (wc_at < wc_released)
            snprintf(last, sizeof last, "at %.3f s, before the wait began at %.3f s", landed, waited);
        else if (landed >= 0.39)
            snprintf(last, sizeof last, "at %.3f s, not before 0.39 s", landed);
        else
            break; /* inside the first wait: a witness */
        printf("  NOTE  %s: try %d of 3: the signal landed %s: no witness\n", backend, tries, last);
    }
    sigprocmask(SIG_SETMASK, &mask, NULL);
    sigaction(SIGALRM, &old, NULL);
    if (tries > 3) {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped back while the pass waits: the signal landed inside the wait in one of 3 "
                 "tries (the last %s)",
                 backend, last);
        OK(0, name);
    } else {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped 5 s back while the pass waits, a signal every 30 ms: the pass ends one "
                 "whole wait past the step, never later (%.3f s after the first signal at %.3f s)",
                 backend, took - landed, landed);
        OK(took - landed >= 0.39 && took - landed < 1., name);
    }
    ev_loop_destroy(l);
    wc_stepped = 0;
}

int
main(void) {
    unsigned int have = ev_supported_backends();
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("qev wall-clock loop (white-box, no monotonic clock, ev %d.%d)\n", ev_version_major(), ev_version_minor());
#if EV_USE_SELECT
    if (have & EVBACKEND_SELECT)
        stepped_back_on(EVBACKEND_SELECT, "select");
    else
        OK(0, "select is compiled into this build (EV_USE_SELECT), and ev_supported_backends() names it");
#else
    SKIP("select: the wall clock stepped back while the pass waits",
         "select is not compiled into this build: EV_USE_SELECT is 0 -- a host without select(), or Android");
#endif
    if (have & EVBACKEND_KQUEUE)
        stepped_back_on(EVBACKEND_KQUEUE, "kqueue");
    printf("== wallclock: %d run, %d failed, %d skipped ==\n", checks, failures, skips);
#if !EV_USE_SELECT && !EV_USE_KQUEUE
    /* no check can run here, and none is owed: the floor below is for a build that has a backend to check */
    printf("== neither select nor kqueue is compiled into this build: no backend makes an interrupted wait again, nothing "
           "to check ==\n");
    return failures ? 1 : 0;
#else
    return failures || !checks ? 1 : 0;
#endif
}

#else
int
main(void) {
    return 0;
}
#endif
