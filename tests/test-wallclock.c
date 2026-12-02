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
 * review 48 m1). ev.c is compiled into this test -- it links no qev -- with its gettimeofday() routed to a double whose
 * offset a SIGALRM handler steps five seconds back while the pass waits; the pass is timed on CLOCK_MONOTONIC, read
 * here, never through the loop.
 *
 * Registered by CMake on every host but Windows.
 */
#ifndef _WIN32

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

#include <stdio.h>
#include <string.h>
#include <time.h>

static int checks, failures;
static void
OK(int cond, const char *name) {
    ++checks;
    printf("  %s  %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond)
        ++failures;
}
static void
SKIP(const char *name, const char *why) {
    printf("  SKIP  %s (%s)\n", name, why);
}
static double
monotonic(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double) ts.tv_sec + (double) ts.tv_nsec * 1e-9;
}

static int             wc_fired;
static volatile double wc_at; /* where the signal landed, on CLOCK_MONOTONIC (clock_gettime is async-signal-safe) */
static void
wc_on_alarm(int s) {
    (void) s;
    wc_at      = monotonic();
    wc_stepped = 1;
}
static void wc_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; ++wc_fired; }

/* A 0.4 s timer; one signal early in the wait, its handler stepping the wall clock five seconds back: the wait made
   again is the whole wait, never more -- 0.4 s from the signal, bounded at 1 s for a host's timer slack (the CI's
   macOS select overran it by 64 ms); the time left on the stepped clock would be ~5.37 s.
   It is timed from where the signal landed: a host may deliver a timer signal late (the CI's macOS runner delivered
   this 30 ms one at ~0.095 s, round 49). A try witnesses only when its signal landed inside the first wait, before
   0.39 s; one that did not is made again, three tries at most, none witnessing a failure. The timer is not asserted:
   the loop moves its timers by the step it sees, the time the wait took included (it cannot tell them apart), so this
   one is due 0.4 s after the pass. */
static void
stepped_back_on(unsigned int flag, const char *backend) {
    char             name[240];
    struct sigaction sa, old;
    struct itimerval it, off;
    ev_timer         t;
    double           began, took = 0., landed = -1.;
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
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = wc_on_alarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: the wait is interrupted, and made again by the backend */
    sigaction(SIGALRM, &sa, &old);
    memset(&it, 0, sizeof it);
    memset(&off, 0, sizeof off);
    it.it_value.tv_usec = 30000; /* once */
    for (tries = 1; tries <= 3; ++tries) {
        wc_stepped = 0; /* the wall clock back in step, the loop catching up in its start-up pass */
        wc_fired   = 0;
        wc_at      = -1.;
        ev_run(l, EVRUN_NOWAIT); /* the loop's own start-up done before the pass measured */
        ev_now_update(l);
        ev_timer_init(&t, wc_timer_cb, 0.4, 0.);
        ev_timer_start(l, &t);
        began = monotonic();
        setitimer(ITIMER_REAL, &it, NULL);
        ev_run(l, EVRUN_ONCE);
        took = monotonic() - began;
        setitimer(ITIMER_REAL, &off, NULL);
        ev_timer_stop(l, &t);
        landed = wc_at < 0. ? -1. : wc_at - began;
        if (landed >= 0. && landed < 0.39)
            break;
        printf("  NOTE  %s: try %d of 3: the signal landed %s%.3f s: no witness\n", backend, tries,
               landed < 0. ? "never, the pass " : "at ", landed < 0. ? took : landed);
    }
    sigaction(SIGALRM, &old, NULL);
    if (tries > 3) {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped back while the pass waits: the signal landed inside the wait in one of 3 "
                 "tries (the last %s%.3f s)",
                 backend, landed < 0. ? "never, the pass " : "at ", landed < 0. ? took : landed);
        OK(0, name);
    } else {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped 5 s back while the pass waits: the wait made again is the whole wait, "
                 "never more (%.3f s after the signal at %.3f s)",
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
    if (have & EVBACKEND_SELECT)
        stepped_back_on(EVBACKEND_SELECT, "select");
    else
        OK(0, "select is compiled in on every host but Windows");
    if (have & EVBACKEND_KQUEUE)
        stepped_back_on(EVBACKEND_KQUEUE, "kqueue");
    printf("== wallclock: %d run, %d failed ==\n", checks, failures);
    return failures || !checks ? 1 : 0;
}

#else
int
main(void) {
    return 0;
}
#endif
