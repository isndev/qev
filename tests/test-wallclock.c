/*
 * qev — white-box test of a loop built without a monotonic clock (every host but Windows).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 *
 * Built without a monotonic clock (EV_USE_MONOTONIC 0, as an embedder may build it), the loop's clock is the wall clock
 * (ev_time(): gettimeofday() with EV_USE_REALTIME 0), and the wall clock can step back. select and kqueue make a wait a
 * signal interrupted again, for the time left to the deadline the wait was sized against -- and never for more than the
 * whole wait: a wall clock stepped back under it lengthened that wait by the step, without bound (qb Huly QB-1283).
 * And the step is absorbed, once per step: the deadline moves to the whole wait from the retry that saw
 * it, so that the PASS ends at most one whole wait past that retry under signals that keep interrupting it -- the
 * deadline left where it was, every retry was the whole wait again until the stepped clock caught up.
 * ev.c is compiled into this test -- it links no qev -- with its gettimeofday() routed to a double whose
 * offset a SIGALRM handler steps five seconds back while the pass waits; the pass is timed on CLOCK_MONOTONIC, read
 * here, never through the loop. A second leg steps the clock back in an io collect interval's SLEEP: ev_run sizes the
 * wait that follows from the clock, and never for more than the wait it planned. The same double puts
 * the wall clock BEFORE THE EPOCH for a third leg: the deadline of a wait is then 0 or less, and it is a deadline all
 * the same -- read as "no deadline", it made every retry the whole timeout again.
 * Two more legs, no step in them, hold what ev_run hands time_update() around that sleep: the block the pass may have
 * taken, which is all a loop without a monotonic clock has to tell a pass that took long from a clock that jumped --
 * and it moves every timer by a jump. A sleep that overran the whole planned block by more than a second,
 * and a sleep not taken, the pass beginning more than a second past the interval.
 * On Linux, io_uring: its wait ends at poll(2)'s timeout in this build (the deadline timerfd runs on the monotonic
 * clock, and is not armed). A poll that slept its timeout out ends the wait, the wall clock stepped back by another
 * thread meanwhile or not -- select, epoll and linux aio are that leg's controls --, and a wait made
 * again after completions that change nothing is never more than the whole wait.
 *
 * Registered by CMake on every host but Windows. A build ev.c leaves select out of (EV_USE_SELECT 0: a host without
 * select(), Android) skips select's legs, named; one with neither select nor kqueue has no backend that makes an
 * interrupted wait again, and says so -- io_uring's leg runs there all the same. A build that has one
 * and ran no leg of it says that too, by a FAIL line.
 */
#ifndef _WIN32

/* as ev.c defines it, and as it says, before any system header: the select() this test's ev.c calls is then the one the
   library's calls */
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
/* set by a handler, or by io_uring's leg from another thread -- atomically, read so: the wall clock is five seconds
   behind from then on */
static volatile sig_atomic_t wc_stepped;
static time_t                wc_shift; /* seconds the wall clock reads behind, set between loops: before the epoch */
static int
qev_test_gettimeofday(struct timeval *tv, void *tz) {
    int const r = gettimeofday(tv, tz);
    if (r == 0) {
        tv->tv_sec -= wc_shift;
        if (__atomic_load_n(&wc_stepped, __ATOMIC_RELAXED))
            tv->tv_sec -= 5;
    }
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
#ifdef __linux__
#include <pthread.h>
#include <unistd.h>
#endif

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
static int             wc_fired; /* the timer's callback ran: read by the leg that asserts its timer */
/* the first signal steps the wall clock back; the ones after it only interrupt the wait */
static void
wc_on_alarm(int s) {
    (void) s;
    if (!wc_stepped) {
        wc_at      = monotonic();
        wc_stepped = 1;
    }
}
/* signals that only interrupt the wait, the first one's landing noted */
static void
wc_on_alarm_plain(int s) {
    (void) s;
    if (wc_at < 0.)
        wc_at = monotonic();
}
/* one signal whose handler returns only at wc_burn_until, on CLOCK_MONOTONIC: the sleep it lands in overruns */
static volatile double wc_burn_until;
static void
wc_on_alarm_late(int s) {
    (void) s;
    if (wc_at < 0.)
        wc_at = monotonic();
    while (monotonic() < wc_burn_until)
        ;
}
/* the loop's release callback: run before the backend's blocking calls -- right before each select(), once per round
   before kqueue's kevent() and its retries --, the first of a try as its wait begins; and the loop's time in that pass,
   which its wait was sized from */
static double wc_pass_time;
static void
wc_on_release(struct ev_loop *l) {
    if (wc_released < 0.) {
        wc_released  = monotonic();
        wc_pass_time = ev_now(l);
    }
}
static void
wc_timer_cb(struct ev_loop *l, ev_timer *w, int r) {
    (void) l;
    (void) w;
    (void) r;
    ++wc_fired;
}

/* A timer counts from the loop's time, and a host may stop the thread between that reading and a leg's own. So what a
   pass must not be short of is timed from a reading made before the loop's (read_at), what it must not outlast from one
   made after it. A stop inside the pass, once its wait is sized, makes that wait end as much later, and no reading
   tells: a pass that ran past its bound is made again, three tries at most -- a wait made a whole wait too long is
   that at every try. */

/* A 0.4 s timer; SIGALRM every 30 ms from 30 ms into the wait, the first one's handler stepping the wall clock five
   seconds back: the wait made again is the whole wait, never more, and so is the rest of the pass, whatever interrupts
   it afterwards -- 0.4 s from the first signal, bounded at 1 s for a host's timer slack (the CI's macOS select overran
   one wait by 64 ms). The time left on the stepped clock would be ~5.37 s -- one wait of that with no ceiling on it;
   with the ceiling alone, the whole wait made again at each of the ~180 signals the stepped clock takes to catch up
   -- either way a pass of ~5.4 s.
   It is timed from where the first signal landed: a host may deliver a timer signal late (the CI's macOS runner
   delivered this 30 ms one at ~0.095 s). A try witnesses only when that signal landed inside the first wait:
   at or after the try's first release -- the loop's release callback runs before the backend's blocking calls; a
   signal that landed between the arming and the wait stepped the clock before any wait was sized against it, and
   interrupted none -- and before 0.39 s. That first signal is the step and the retry that sees it at
   once, so "one whole wait past the retry that saw the step" is measured from it. The whole wait is what the timer had
   left as the pass began, by the loop's own clock: a host may stop the thread between the timer's start and the pass,
   which is then right to end that much sooner. A try that did not
   witness is made again, three tries at most, none witnessing a failure. SIGALRM is unblocked for the leg's own window,
   its handler installed first, and the mask put back: a harness may start this test with it blocked (the
   test is one thread). The timer is not asserted: the loop moves its timers by the step it sees, the time the wait
   took included (it cannot tell them apart), so this one is due 0.4 s after the pass.
   `in_sleep`: the same under an io collect interval of 0.15 s, the first signal landing in its SLEEP,
   which it cuts short. ev_run sizes the wait that follows from the clock -- the planned end minus now --, and the
   stepped clock leaves ~5.37 s of a 0.4 s wait: never more than the planned wait is waited, so the pass ends one
   planned wait past the step; with a floor alone on that subtraction it waited the step out. A try witnesses when the
   signal landed BEFORE the first release, and that release came before 0.14 s: the sleep was cut short. */
static void
stepped_back_on(unsigned int flag, const char *backend, int in_sleep) {
    char             name[400], last[112] = "";
    struct sigaction sa, old;
    struct itimerval it, off;
    sigset_t         alarm, mask;
    ev_timer         t;
    double           began, took = 0., landed = -1., waited = -1., armed, whole = 0.4;
    int              tries;
    struct ev_loop  *l = ev_loop_new(flag | EVFLAG_NOENV);
    snprintf(name, sizeof name, "%s: the wall clock stepped back %s", backend,
             in_sleep ? "in an io collect interval's sleep" : "while the pass waits");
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
    if (in_sleep)
        ev_set_io_collect_interval(l, 0.15);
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
        armed = ev_now(l);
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
        whole  = 0.4 - (wc_pass_time - armed);
        if (landed < 0.)
            snprintf(last, sizeof last, "never, the pass %.3f s", took);
        else if (waited < 0.)
            snprintf(last, sizeof last, "at %.3f s, the pass making no wait", landed);
        else if (in_sleep && wc_at >= wc_released)
            snprintf(last, sizeof last, "at %.3f s, not before the wait began at %.3f s", landed, waited);
        else if (in_sleep && waited >= 0.14)
            snprintf(last, sizeof last, "at %.3f s, the wait beginning at %.3f s, not before 0.14 s: no sleep cut short", landed,
                     waited);
        else if (in_sleep)
            break; /* in the sleep, which it cut short: a witness */
        else if (wc_at < wc_released)
            snprintf(last, sizeof last, "at %.3f s, before the wait began at %.3f s", landed, waited);
        else if (landed >= whole - 0.01)
            snprintf(last, sizeof last, "at %.3f s, not before %.3f s", landed, whole - 0.01);
        else
            break; /* inside the first wait: a witness */
        printf("  NOTE  %s: try %d of 3: the signal landed %s: no witness\n", backend, tries, last);
    }
    sigprocmask(SIG_SETMASK, &mask, NULL);
    sigaction(SIGALRM, &old, NULL);
    if (tries > 3) {
        snprintf(name, sizeof name, "%s: the wall clock stepped back %s: the signal landed inside the %s in one of 3 tries (the last %s)",
                 backend, in_sleep ? "in an io collect interval's sleep" : "while the pass waits", in_sleep ? "sleep" : "wait", last);
        OK(0, name);
    } else if (in_sleep) {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped 5 s back in an io collect interval's sleep, a signal every 30 ms: the wait that "
                 "follows is the planned one, never more, and the pass ends one planned wait past the step (%.3f s, the "
                 "plan %.3f s, after the first signal at %.3f s, the wait from %.3f s)",
                 backend, took - landed, whole, landed, waited);
        OK(took - landed >= whole - 0.01 && took - landed < 1., name);
    } else {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped 5 s back while the pass waits, a signal every 30 ms: the pass ends one "
                 "whole wait past the retry that saw the step, never later (%.3f s, the whole wait %.3f s, after the first "
                 "signal at %.3f s)",
                 backend, took - landed, whole, landed);
        OK(took - landed >= whole - 0.01 && took - landed < 1., name);
    }
    ev_loop_destroy(l);
    wc_stepped = 0;
}

/* The wall clock BEFORE THE EPOCH: the double reads a hundred seconds before it for the whole life of
   this leg's loop, so the deadline of its wait -- the loop's time plus the wait -- is under 0. It is a deadline all the
   same: SIGALRM every 30 ms from 0.26 s into a 0.4 s wait, each retry waits the time left and the pass ends at its
   timer, which fires (no step here: the loop moves no timer). `deadline > 0.` was select's and kqueue's test for "this
   wait has a deadline": under 0 it read as none, every retry was the whole timeout again, and the pass ended ~255
   signals later, at ~7.9 s. Judged, as the leg above, on a try whose first signal landed inside the wait -- at or after
   the first release, before 0.39 s --, three tries at most. The loop's time is asserted negative: a leg whose clock was
   not before the epoch proved nothing. */
static void
before_the_epoch_on(unsigned int flag, const char *backend) {
    char             name[320], last[96] = "";
    struct sigaction sa, old;
    struct itimerval it, off;
    struct timeval   real;
    sigset_t         alarm, mask;
    ev_timer         t;
    double           read_at = 0., began = 0., took = 0., landed = -1., waited = -1., loop_time;
    int              tries;
    struct ev_loop  *l;
    gettimeofday(&real, NULL); /* through the double: wc_shift is 0 here, the real wall clock */
    wc_shift = real.tv_sec + 100;
    l        = ev_loop_new(flag | EVFLAG_NOENV);
    snprintf(name, sizeof name, "%s: the wall clock before the epoch while the pass waits", backend);
    if (!l) {
        wc_shift = 0;
        SKIP(name, "the backend is not available on this host");
        return;
    }
    if (ev_backend(l) != flag) {
        OK(0, name);
        ev_loop_destroy(l);
        wc_shift = 0;
        return;
    }
    ev_set_loop_release_cb(l, wc_on_release, 0);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = wc_on_alarm_plain;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: the wait is interrupted, and made again by the backend */
    sigaction(SIGALRM, &sa, &old);
    sigemptyset(&alarm);
    sigaddset(&alarm, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &alarm, &mask);
    memset(&it, 0, sizeof it);
    memset(&off, 0, sizeof off);
    it.it_value.tv_usec    = 260000;
    it.it_interval.tv_usec = 30000; /* 0.26, 0.29, ... 0.38 s on a punctual host, the next past the pass */
    for (tries = 1; tries <= 3; ++tries) {
        wc_at    = -1.;
        wc_fired = 0;
        ev_run(l, EVRUN_NOWAIT); /* the loop's own start-up done before the pass measured */
        read_at = monotonic();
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
        else if (landed + began - read_at >= 0.39)
            snprintf(last, sizeof last, "at %.3f s, not before 0.39 s", landed + began - read_at);
        else if (took >= 0.6 && took < 2.) /* seconds of it are the retries' own, judged at once */
            snprintf(last, sizeof last, "at %.3f s, the pass %.3f s, not under 0.6 s", landed, took);
        else
            break; /* inside the wait: a witness */
        printf("  NOTE  %s: try %d of 3: the signal landed %s: no witness\n", backend, tries, last);
    }
    sigprocmask(SIG_SETMASK, &mask, NULL);
    sigaction(SIGALRM, &old, NULL);
    loop_time = ev_now(l);
    if (tries > 3) {
        snprintf(name, sizeof name,
                 "%s: the wall clock before the epoch while the pass waits: the signal landed inside the wait, and the "
                 "pass ended in time, in one of 3 tries (the last %s)",
                 backend, last);
        OK(0, name);
    } else {
        snprintf(name, sizeof name,
                 "%s: the wall clock before the epoch (the loop's time %.1f s), a signal every 30 ms from 0.26 s: a "
                 "deadline under 0 is a deadline -- each retry waits the time left and the pass ends at its 0.4 s timer "
                 "(%.3f s, the first signal at %.3f s)",
                 backend, loop_time, took, landed);
        OK(loop_time < 0. && took + began - read_at >= 0.39 && took < 0.6 && wc_fired == 1, name);
    }
    ev_loop_destroy(l);
    wc_shift = 0;
}

/* A sleep that overran. Under an io collect interval of 0.15 s, a 2 s timer: ev_run plans its block --
   MAX_BLOCKTIME, 0.743 s, the timer being further --, sleeps the interval first, then waits what the clock leaves of
   the plan. One signal 10 ms into the sleep, whose handler returns at 1.4 s: nothing is left to wait, the pass ends
   there, and what it hands time_update() is the PLANNED block, 0.743 s, whatever the sleep and the wait each took --
   1.4 s against that plus MIN_TIMEJUMP is a pass that took long, and the timer is where it was: 0.6 s left. Handed the
   sleep as it was ASKED for and the wait made after it, 0.15 s and none, time_update() reads a clock that jumped and
   moves every timer by the 1.4 s: this one is 2.0 s away again.
   A try witnesses when its signal landed and the pass made NO wait -- the sleep it cut outlasted the plan: one that
   landed after the sleep interrupted a wait, and one that landed before the pass read its clock (a host that stalled
   10 ms there) left the pass a wait to make -- and the pass ended before 1.7 s: past the planned block and
   MIN_TIMEJUMP, 1.743 s, a correct loop reads a jump, and a host that stalled 0.35 s between the handler's return and
   the loop's look at its clock gets there. Three tries at most, none witnessing a failure. */
static void
overrun_sleep_on(unsigned int flag, const char *backend) {
    char             name[400], last[112] = "";
    struct sigaction sa, old;
    struct itimerval it, off;
    sigset_t         alarm, mask;
    ev_timer         t;
    double           began, took = 0., landed = -1., waited = -1., left = -1.;
    int              tries;
    struct ev_loop  *l = ev_loop_new(flag | EVFLAG_NOENV);
    snprintf(name, sizeof name, "%s: an io collect interval's sleep that overran the planned block", backend);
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
    /* the release callback is this leg's witness that a pass made NO wait: seen to run first, on a wait of 1 ms */
    wc_released = -1.;
    for (tries = 1; tries <= 3; ++tries) { /* again: a pass past its 1 ms, a host slower than that, leaves no wait */
        double const from = monotonic();
        ev_now_update(l);
        ev_timer_init(&t, wc_timer_cb, 0.001, 0.);
        ev_timer_start(l, &t);
        ev_run(l, EVRUN_ONCE);
        double const ran = monotonic() - from;
        ev_timer_stop(l, &t);
        if (wc_released >= 0. || ran < 0.001)
            break;
        printf("  NOTE  %s: try %d of 3: no wait, the 1 ms timer due before it (%.4f s)\n", backend, tries, ran);
    }
    if (wc_released < 0.) {
        snprintf(name, sizeof name,
                 "%s: an io collect interval's sleep that overran the planned block: the loop's release callback runs as a "
                 "wait begins (it did not: this leg cannot tell a pass that made no wait)",
                 backend);
        OK(0, name);
        ev_loop_destroy(l);
        return;
    }
    ev_set_io_collect_interval(l, 0.15);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = wc_on_alarm_late;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: the sleep is cut short */
    sigaction(SIGALRM, &sa, &old);
    sigemptyset(&alarm);
    sigaddset(&alarm, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &alarm, &mask);
    memset(&it, 0, sizeof it);
    memset(&off, 0, sizeof off);
    it.it_value.tv_usec = 10000; /* once, 10 ms into the 0.15 s sleep: a host 100 ms late still lands it there */
    for (tries = 1; tries <= 3; ++tries) {
        wc_at    = -1.;
        wc_fired = 0;
        ev_run(l, EVRUN_NOWAIT); /* the loop's own start-up done before the pass measured */
        ev_now_update(l);
        ev_timer_init(&t, wc_timer_cb, 2., 0.);
        ev_timer_start(l, &t);
        wc_released   = -1.;
        began         = monotonic();
        wc_burn_until = began + 1.4;
        setitimer(ITIMER_REAL, &it, NULL);
        ev_run(l, EVRUN_ONCE);
        took = monotonic() - began;
        setitimer(ITIMER_REAL, &off, NULL);
        left = ev_timer_remaining(l, &t);
        ev_timer_stop(l, &t);
        landed = wc_at < 0. ? -1. : wc_at - began;
        waited = wc_released < 0. ? -1. : wc_released - began;
        if (landed < 0.)
            snprintf(last, sizeof last, "never, the pass %.3f s", took);
        else if (waited >= 0.)
            snprintf(last, sizeof last, "at %.3f s, the pass making a wait from %.3f s: not a sleep that outlasted the plan", landed,
                     waited);
        else if (took >= 1.7)
            snprintf(last, sizeof last, "at %.3f s, the pass %.3f s: the host stalled after the handler, past what is no jump", landed,
                     took);
        else
            break; /* in the sleep, which outlasted the planned block: a witness */
        printf("  NOTE  %s: try %d of 3: the signal landed %s: no witness\n", backend, tries, last);
    }
    sigprocmask(SIG_SETMASK, &mask, NULL);
    sigaction(SIGALRM, &old, NULL);
    if (tries > 3) {
        snprintf(name, sizeof name,
                 "%s: an io collect interval's sleep that overran the planned block: the signal landed inside the sleep in one "
                 "of 3 tries (the last %s)",
                 backend, last);
        OK(0, name);
    } else {
        snprintf(name, sizeof name,
                 "%s: under an io collect interval of 0.15 s, a sleep that overran the planned block by more than a second -- "
                 "a signal in it whose handler returns at 1.4 s -- is no clock jump: the 2 s timer is where it was, unfired, "
                 "%.3f s left (the pass %.3f s, the signal at %.3f s)",
                 backend, left, took, landed);
        OK(wc_fired == 0 && left > 0.1 && left < 1., name);
    }
    ev_loop_destroy(l);
}

/* A sleep not taken. Under an io collect interval of 0.15 s, a 2 s timer, and 1.3 s spent between the
   loop's last look at the clock and the pass: the interval is long past, the pass takes no sleep and waits the 0.7 s
   left to its timer, which fires. The sleep not taken was left as computed, 0.15 s less the 1.3 s: under 0, and added
   to the wait it made the block time_update() got 0.45 s UNDER 0 -- the 0.7 s the wait took read as a clock that
   jumped, every timer moved by it, and the one due unfired (upstream libev's). No signal here; a try witnesses when
   the pass began before the timer was due, with a wait left to make -- a host that stalled 0.6 s more left none --,
   three tries at most. The pass ends at its timer, 2 s after the loop's time was taken. */
static void
sleep_not_taken_on(unsigned int flag, const char *backend) {
    char            name[400], last[96] = "";
    ev_timer        t;
    double          read_at = 0., updated = 0., began = 0., took = 0.;
    int             tries;
    struct timespec nap = {0, 10 * 1000 * 1000};
    struct ev_loop *l   = ev_loop_new(flag | EVFLAG_NOENV);
    snprintf(name, sizeof name, "%s: a pass that begins past its io collect interval", backend);
    if (!l) {
        SKIP(name, "the backend is not available on this host");
        return;
    }
    if (ev_backend(l) != flag) {
        OK(0, name);
        ev_loop_destroy(l);
        return;
    }
    ev_set_io_collect_interval(l, 0.15);
    for (tries = 1; tries <= 3; ++tries) {
        wc_fired = 0;
        ev_run(l, EVRUN_NOWAIT); /* the loop's own start-up done before the pass measured */
        read_at = monotonic();
        ev_now_update(l);
        updated = monotonic();
        ev_timer_init(&t, wc_timer_cb, 2., 0.);
        ev_timer_start(l, &t);
        while (monotonic() < updated + 1.3)
            nanosleep(&nap, NULL);
        began = monotonic();
        ev_run(l, EVRUN_ONCE);
        took = monotonic() - began;
        ev_timer_stop(l, &t);
        if (began - read_at < 1.9)
            break; /* a wait of 0.1 s and more was left to make: a witness */
        snprintf(last, sizeof last, "%.3f s after the loop's time was taken, its 2 s timer due or nearly", began - read_at);
        printf("  NOTE  %s: try %d of 3: the pass began %s: no witness\n", backend, tries, last);
    }
    if (tries > 3) {
        snprintf(name, sizeof name,
                 "%s: a pass that begins past its io collect interval: the pass began with a wait left to make in one of 3 "
                 "tries (the last %s)",
                 backend, last);
        OK(0, name);
    } else {
        snprintf(name, sizeof name,
                 "%s: under an io collect interval of 0.15 s, a pass that begins %.3f s after the loop's time was taken "
                 "takes no sleep, and its wait is no clock jump: it ends at its 2 s timer, which fires (the pass %.3f s, "
                 "%.3f s in all)",
                 backend, began - updated, took, began - updated + took);
        OK(wc_fired == 1 && began - read_at + took >= 1.98 && began - updated + took < 2.5, name);
    }
    ev_loop_destroy(l);
}

#ifdef __linux__
/* The wall clock stepped five seconds back 0.1 s into the wait of a pass with a 0.4 s timer, by ANOTHER thread -- a
   signal would end the pass on epoll, linux aio and io_uring, as an interrupted wait does there. io_uring's wait is
   poll(2) on the ring, and in this build its timeout is the wake: the deadline timerfd runs on the monotonic clock and
   the loop's time here is the wall clock, so it is not armed. A poll that slept its timeout out ends the wait, as the
   timeouts of select's, epoll's and linux aio's waits end theirs -- the leg's controls --, and the pass ends at 0.4 s.
   Made again after that poll, for what the stepped clock seemed to leave, the wait was a whole wait more, the pass
   0.8 s; with no ceiling on it, the step more, 5.4 s. A try witnesses when the step
   landed inside the first wait -- after the try's first release, before 0.39 s --, three tries at most. io_uring's leg
   runs on a thread of its own, as test-loops runs every io_uring leg: a ring's teardown queues work on each thread that
   used it, and that work interrupts the thread's next waits. */
struct wc_stepper {
    double at;     /* when to step the clock back, on CLOCK_MONOTONIC */
    double landed; /* when it did: read once the thread is joined */
};
static void *
wc_step_at(void *p) {
    struct wc_stepper *s   = (struct wc_stepper *) p;
    struct timespec    nap = {0, 1000 * 1000};
    while (monotonic() < s->at)
        nanosleep(&nap, NULL);
    s->landed = monotonic();
    __atomic_store_n(&wc_stepped, 1, __ATOMIC_RELAXED);
    return NULL;
}
static void
stepped_back_by_a_thread_on(unsigned int flag, const char *backend) {
    char              name[400], last[112] = "";
    ev_timer          t;
    pthread_t         stepper;
    struct wc_stepper s;
    double            read_at = 0., began = 0., took = 0., landed = -1., waited = -1.;
    int               tries;
    struct ev_loop   *l = ev_loop_new(flag | EVFLAG_NOENV);
    snprintf(name, sizeof name, "%s: the wall clock stepped back by another thread while the pass waits", backend);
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
    for (tries = 1; tries <= 3; ++tries) {
        __atomic_store_n(&wc_stepped, 0, __ATOMIC_RELAXED); /* the loop catching up in its start-up pass */
        ev_run(l, EVRUN_NOWAIT);                           /* the loop's own start-up done before the pass measured */
        read_at = monotonic();
        ev_now_update(l);
        ev_timer_init(&t, wc_timer_cb, 0.4, 0.);
        ev_timer_start(l, &t);
        wc_released = -1.;
        began       = monotonic();
        s.at        = began + 0.1;
        s.landed    = -1.;
        if (pthread_create(&stepper, NULL, wc_step_at, &s) != 0) {
            ev_timer_stop(l, &t);
            snprintf(last, sizeof last, "nowhere: no thread could be made to step it");
            printf("  NOTE  %s: try %d of 3: the step landed %s: no witness\n", backend, tries, last);
            continue;
        }
        ev_run(l, EVRUN_ONCE);
        took = monotonic() - began;
        pthread_join(stepper, NULL);
        ev_timer_stop(l, &t);
        landed = s.landed - began;
        waited = wc_released < 0. ? -1. : wc_released - began;
        if (waited < 0.)
            snprintf(last, sizeof last, "at %.3f s, the pass making no wait (the pass %.3f s)", landed, took);
        else if (s.landed < wc_released)
            snprintf(last, sizeof last, "at %.3f s, before the wait began at %.3f s", landed, waited);
        else if (landed + began - read_at >= 0.39)
            snprintf(last, sizeof last, "at %.3f s, not before 0.39 s", landed + began - read_at);
        else if (took >= 0.6)
            snprintf(last, sizeof last, "at %.3f s, the pass %.3f s, not under 0.6 s", landed, took);
        else
            break; /* inside the first wait: a witness */
        printf("  NOTE  %s: try %d of 3: the step landed %s: no witness\n", backend, tries, last);
    }
    if (tries > 3) {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped back by another thread while the pass waits: the step landed inside the wait, "
                 "and the pass ended in time, in one of 3 tries (the last %s)",
                 backend, last);
        OK(0, name);
    } else {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped 5 s back by another thread while the pass waits (no signal): the wait's own "
                 "timeout ends it, never a whole wait more (%.3f s, the step at %.3f s)",
                 backend, took, landed);
        OK(took + began - read_at >= 0.39 && took < 0.6, name);
    }
    ev_loop_destroy(l);
    __atomic_store_n(&wc_stepped, 0, __ATOMIC_RELAXED);
}

#if EV_USE_IOURING
/* io_uring, the wait made again: completions that change nothing -- a stopped watcher's POLL_REMOVE and
   the poll it cancelled, posted as the remove is submitted -- leave the wait to be made again for the time left to the
   pass's deadline, never more than the whole wait. The wall clock stepped five seconds back as the pass submits that
   remove, at the pass's first release, from the loop's own thread: the stepped clock leaves ~5.4 s of a 0.4 s wait,
   the step is absorbed, and the pass ends at its 0.4 s; with no ceiling the wait made again lasted the step, ~5.4 s. A
   try witnesses when the step landed at the pass's first release and a wait followed it -- two releases at least, the
   submit's and the poll's --, three tries at most. */
static int wc_step_at_release; /* armed: the next release steps the wall clock back */
static int wc_releases;        /* the releases of the pass measured */
static void
wc_on_release_step(struct ev_loop *l) {
    (void) l;
    ++wc_releases;
    if (wc_step_at_release) {
        wc_step_at_release = 0;
        __atomic_store_n(&wc_stepped, 1, __ATOMIC_RELAXED);
        wc_released = monotonic();
    }
}
static void
wc_io_cb(struct ev_loop *l, ev_io *w, int r) {
    (void) l;
    (void) w;
    (void) r;
}
static void
stepped_back_at_a_removal_on(unsigned int flag, const char *backend) {
    char            name[400], last[112] = "";
    ev_timer        t;
    ev_io           w;
    int             fds[2];
    double          read_at = 0., began = 0., took = 0., stepped = -1.;
    int             tries;
    struct ev_loop *l = ev_loop_new(flag | EVFLAG_NOENV);
    snprintf(name, sizeof name, "%s: the wall clock stepped back as the pass submits a watcher's removal", backend);
    if (!l) {
        SKIP(name, "the backend is not available on this host");
        return;
    }
    if (ev_backend(l) != flag) {
        OK(0, name);
        ev_loop_destroy(l);
        return;
    }
    if (pipe(fds) != 0) {
        SKIP(name, "pipe()");
        ev_loop_destroy(l);
        return;
    }
    ev_set_loop_release_cb(l, wc_on_release_step, 0);
    for (tries = 1; tries <= 3; ++tries) {
        __atomic_store_n(&wc_stepped, 0, __ATOMIC_RELAXED); /* the loop catching up in its start-up pass */
        ev_run(l, EVRUN_NOWAIT);                           /* the loop's own start-up done before the pass measured */
        ev_io_init(&w, wc_io_cb, fds[0], EV_READ);
        ev_io_start(l, &w);
        ev_run(l, EVRUN_NOWAIT); /* its poll submitted: nothing to read */
        ev_io_stop(l, &w);       /* the remove is the next pass's first submit */
        read_at = monotonic();
        ev_now_update(l);
        ev_timer_init(&t, wc_timer_cb, 0.4, 0.);
        ev_timer_start(l, &t);
        wc_releases        = 0;
        wc_released        = -1.;
        wc_step_at_release = 1;
        began              = monotonic();
        ev_run(l, EVRUN_ONCE);
        took               = monotonic() - began;
        wc_step_at_release = 0;
        ev_timer_stop(l, &t);
        stepped = wc_released < 0. ? -1. : wc_released - began;
        if (stepped < 0.)
            snprintf(last, sizeof last, "nowhere: the pass made no release (the pass %.3f s)", took);
        else if (wc_releases < 2)
            snprintf(last, sizeof last, "at %.3f s, and no wait followed it (the pass %.3f s)", stepped, took);
        else if (took >= 0.6)
            snprintf(last, sizeof last, "at %.3f s, the pass %.3f s, not under 0.6 s", stepped, took);
        else
            break; /* at the submit, a wait after it: a witness */
        printf("  NOTE  %s: try %d of 3: the step landed %s: no witness\n", backend, tries, last);
    }
    if (tries > 3) {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped back as the pass submits a watcher's removal: the step landed at the submit, "
                 "a wait after it that ended in time, in one of 3 tries (the last %s)",
                 backend, last);
        OK(0, name);
    } else {
        snprintf(name, sizeof name,
                 "%s: the wall clock stepped 5 s back as the pass submits a watcher's removal: the wait made again after "
                 "what changes nothing is never more than the whole wait (%.3f s, %d releases, the step at %.3f s)",
                 backend, took, wc_releases, stepped);
        OK(took + began - read_at >= 0.39 && took < 0.6, name);
    }
    ev_set_loop_release_cb(l, 0, 0);
    ev_loop_destroy(l);
    close(fds[0]);
    close(fds[1]);
    __atomic_store_n(&wc_stepped, 0, __ATOMIC_RELAXED);
}
struct wc_leg {
    unsigned int flag;
    const char  *backend;
};
static void *
wc_leg_main(void *p) {
    struct wc_leg const *g = (struct wc_leg const *) p;
    stepped_back_by_a_thread_on(g->flag, g->backend);
    stepped_back_at_a_removal_on(g->flag, g->backend);
    return NULL;
}
#endif
#endif

int
main(void) {
    unsigned int have = ev_supported_backends();
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("qev wall-clock loop (white-box, no monotonic clock, ev %d.%d)\n", ev_version_major(), ev_version_minor());
#if EV_USE_SELECT
    if (have & EVBACKEND_SELECT) {
        stepped_back_on(EVBACKEND_SELECT, "select", 0);
        stepped_back_on(EVBACKEND_SELECT, "select", 1);
        before_the_epoch_on(EVBACKEND_SELECT, "select");
        overrun_sleep_on(EVBACKEND_SELECT, "select");
        sleep_not_taken_on(EVBACKEND_SELECT, "select");
    } else
        OK(0, "select is compiled into this build (EV_USE_SELECT), and ev_supported_backends() names it");
#else
    SKIP("select: the wall clock stepped back -- while the pass waits, in an io collect interval's sleep --, before the epoch, "
         "and the two legs of that sleep's block",
         "select is not compiled into this build: EV_USE_SELECT is 0 -- a host without select(), or Android");
#endif
    if (have & EVBACKEND_KQUEUE) {
        stepped_back_on(EVBACKEND_KQUEUE, "kqueue", 0);
        stepped_back_on(EVBACKEND_KQUEUE, "kqueue", 1);
        before_the_epoch_on(EVBACKEND_KQUEUE, "kqueue");
        overrun_sleep_on(EVBACKEND_KQUEUE, "kqueue");
        sleep_not_taken_on(EVBACKEND_KQUEUE, "kqueue");
    }
#ifdef __linux__
    /* the controls of io_uring's stepped leg: their own timeout ends their wait */
#if EV_USE_SELECT
    if (have & EVBACKEND_SELECT)
        stepped_back_by_a_thread_on(EVBACKEND_SELECT, "select");
#endif
    if (have & EVBACKEND_EPOLL)
        stepped_back_by_a_thread_on(EVBACKEND_EPOLL, "epoll");
    if (have & EVBACKEND_LINUXAIO)
        stepped_back_by_a_thread_on(EVBACKEND_LINUXAIO, "linuxaio");
#if EV_USE_IOURING
    if (have & EVBACKEND_IOURING) { /* a ring: on a thread of its own */
        struct wc_leg g = {EVBACKEND_IOURING, "iouring"};
        pthread_t     leg;
        if (pthread_create(&leg, NULL, wc_leg_main, &g) == 0)
            pthread_join(leg, NULL);
        else
            OK(0, "iouring: the wall clock stepped back by another thread while the pass waits: a thread of its own was "
                  "made");
    }
#endif
#endif
#if EV_USE_SELECT || EV_USE_KQUEUE
    /* the floor, said: this build has a backend to check, and a run in which no leg of it ran -- each one skipped, its
       loop refused -- measured nothing. It exited 1 on "0 run, 0 failed" and not a line more. */
    if (!checks)
        OK(0, "select or kqueue is compiled into this build, and no leg of either ran: every loop asked for was refused");
#endif
    printf("== wallclock: %d run, %d failed, %d skipped ==\n", checks, failures, skips);
#if !EV_USE_SELECT && !EV_USE_KQUEUE
    /* none of their checks can run here, and none is owed: the floor above is for a build with a backend to check */
    printf("== neither select nor kqueue is compiled into this build: no backend makes an interrupted wait again, nothing "
           "of theirs to check ==\n");
#endif
    return failures ? 1 : 0;
}

#else
int
main(void) {
    return 0;
}
#endif
