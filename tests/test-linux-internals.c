/*
 * qev — white-box test of Linux-only loop paths (Linux only).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 *
 * The realtime timerfd (EV_USE_TIMERFD, off by default in qev and qb) wakes the loop when the wall
 * clock is set (TFD_TIMER_CANCEL_ON_SET) -- and also when its own deadline, MAX_BLOCKTIME2 (about
 * seventeen days) ahead, runs out, and once after a fork, where loop_fork feeds it. Its callback
 * used to recompute every periodic on each of those wakes: an interval periodic due but not yet
 * delivered was pushed past its fire, and every rescheduler was asked again, with no clock change
 * at all (Huly QB-1055, the sibling of QB-316). None of those wakes can be produced on demand
 * without setting the system clock or waiting seventeen days, so this test compiles ev.c INTO
 * itself -- it links no qev -- with the timerfd forced on, and calls the callback the way the loop
 * does when the fd turns readable. A wall-clock jump is simulated the same way: by moving the
 * loop's recorded realtime-monotonic offset, which is what a jump changes. The same compile shows
 * that the timerfd is the loop's own and not an fd a non-blocking pass polls for (Huly QB-1277),
 * through a wrapper over the loop's backend poll, and that a blocking pass is still woken by it.
 * Two more of the loop's own fds are read the same way: the inotify fd behind ev_stat, which must
 * be polled while a path is watched and not after the last watch went, a fork included, and the
 * linux aio backend's own epoll fd, which is no fd a poll is for (both Huly QB-1277). And epoll_ctl
 * is renamed to a wrapper that refuses one descriptor with ENOSPC: a pass whose reify kills a
 * descriptor tells it without waiting its timeout, and a killed watcher started again is asked for again
 * (Huly QB-1283). Where linux aio is compiled in, its two wake orders are made here, each seen in its
 * ring -- a cancelled poll's event in the ring as the pass begins, a poll of an older generation
 * completing while the pass sleeps, and again in the wait that follows an io collect interval's sleep --,
 * and its EINVAL fallback on a pseudo-terminal is served, refused,
 * and asked for again when the refused watcher is started again (Huly QB-1283), its embedded epoll set's poll
 * completed for a terminal whose watcher was stopped ends no blocking pass, and is submitted again before the wait
 * goes on; epoll_wait is renamed for that leg too. That answer is the set's own: a pipe's completion
 * beside it, in the ring or in the same wait, and a set whose watcher was left pending into the pass end the pass at
 * once. A watcher started on epoll while the wait runs is
 * added by the next pass's reify. ev.c's raw syscall
 * wrappers are called through the kernel with four and six arguments (Huly QB-1283). And three calls a loop asks once
 * before it counts on them are renamed to wrappers that refuse on demand (Huly QB-1284): epoll_pwait2 refused at the
 * loop's question leaves the loop on epoll_wait whatever the errno, and failing later, once it worked, is an error
 * still; the realtime timerfd whose arming is refused is no timerfd; a ring whose kernel does not keep what
 * overflows its completion queue is no backend. The default loop's second life is held on each road its first can end by,
 * a wall clock set just after the loop read it is the loop's at once, and a linux aio loop asked for a signalfd is told
 * its signals through the pipe (Huly QB-1284).
 *
 * Registered by CMake only on Linux with <sys/timerfd.h>.
 */
#ifdef __linux__

/* the configuration the qev target compiles ev.c with, then the timerfd and the linux aio backend
   forced on, where <linux/aio_abi.h> is there to include (ev.c turns the backend off again without it, io_getevents or
   epoll, and the checks that read its state are compiled only where it stays on) */
#include QB_EV_CONFIG_H
#undef EV_USE_TIMERFD
#define EV_USE_TIMERFD 1
#undef EV_USE_LINUXAIO
#define EV_USE_LINUXAIO HAVE_LINUX_AIO_ABI_H
/* linux-internals-size (QEV_TEST_SIZE_PROFILE): the same checks with ev.c built for size -- EV_FEATURES 0x7c, what ev.h
   makes it under -Os where no configuration pins it (the autotools build, an embedder's) --, where ev.c makes linux
   aio's system calls through its own x86-64 asm block. qev's CMake configuration pins 0x7f, so no other build compiles
   that block (Huly QB-1283: its four- and six-argument wrappers dropped an argument, unseen). */
/* linux-internals-verify (QEV_TEST_VERIFY_PROFILE): the same checks with the loop's own (EV_VERIFY 3: its watcher lists
   and heaps read whole after each start and stop), assertions on in every build type (Huly QB-1309).
   The cases that close a watched descriptor or feed a foreign event are left out: those checks refuse both. */
#ifdef QEV_TEST_VERIFY_PROFILE
#undef NDEBUG
#undef EV_VERIFY
#define EV_VERIFY 3
#endif
#ifdef QEV_TEST_SIZE_PROFILE
#undef EV_FEATURES
#define EV_FEATURES 0x7c
#endif
/* epoll_ctl refuses one chosen descriptor with ENOSPC -- fs.epoll.max_user_watches reached -- for the reify-kill case
   below; every other call is the system's. Declared from the system's header first, then the loop's calls renamed. */
#include <errno.h>
#include <sys/epoll.h>
#include <unistd.h>
static int ctl_refuse_fd = -1, ctl_watched_fd = -1, ctl_calls;
static int ctl_last_op = -1, ctl_last_rc; /* the last call on ctl_watched_fd, a removal included */
static int ctl_refuse_del_fd = -1;        /* its next removal refused, once: the set keeps it */
static int
qev_test_epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev) {
    int rc;
    if (fd == ctl_watched_fd && op != EPOLL_CTL_DEL)
        ++ctl_calls;
    if (fd == ctl_refuse_fd && op != EPOLL_CTL_DEL) {
        errno = ENOSPC;
        return -1;
    }
    if (fd == ctl_refuse_del_fd && op == EPOLL_CTL_DEL) {
        ctl_refuse_del_fd = -2; /* refused: said to the leg */
        errno             = ENOENT;
        return -1;
    }
    rc = epoll_ctl(epfd, op, fd, ev);
    if (fd == ctl_watched_fd) {
        ctl_last_op = op;
        ctl_last_rc = rc;
    }
    return rc;
}
#define epoll_ctl qev_test_epoll_ctl
/* and epoll_wait, for linux aio's embedded set: armed, the first wait that finds nothing writes a line
   to ew_write_fd -- a pseudo-terminal's master, its slave watched in that set -- as it returns */
/* A seccomp filter put on the process once its loops are up, made here (Huly QB-1284): each kind of call below answers
   its errno once that many calls of the kind were let through, and from then on -- a filter stays --, or once only: a
   failure of the call's own. test-loops puts a real filter on a process of its own. */
enum { LF_PWAIT2, LF_EPOLL_WAIT, LF_EPOLL_CREATE, LF_ENTER, LF_RING_TFD, LF_AIO_SUBMIT, LF_AIO_GETEVENTS, LF_GETEVENTS, LF_AIO_SETUP, LF_POLL, LF_KINDS };
static int lf_errno[LF_KINDS], lf_after[LF_KINDS], lf_once[LF_KINDS], lf_seen[LF_KINDS], lf_given[LF_KINDS];
static int lf_refuses(int kind) {
    if (!lf_errno[kind] || lf_seen[kind]++ < lf_after[kind])
        return 0;
    ++lf_given[kind];
    errno = lf_errno[kind];
    if (lf_once[kind])
        lf_errno[kind] = 0;
    return 1;
}
static void lf_set(int kind, int error, int after, int once) {
    lf_errno[kind] = error; lf_after[kind] = after; lf_once[kind] = once;
    lf_seen[kind] = lf_given[kind] = 0;
}
static void lf_clear(void) { int k; for (k = 0; k < LF_KINDS; ++k) lf_errno[k] = 0; }
#include <time.h>
/* the calls that make a backend's kernel state take 40 ms each while mk_slow is set, and io_uring_setup then answers
   mk_ring_errno when that is set: a slow kernel, a slow refusal (Huly QB-1284) */
static int  mk_slow, mk_slowed, mk_ring_errno;
static void mk_wait(void) {
    if (mk_slow) {
        struct timespec ts = {0, 40 * 1000 * 1000};
        ++mk_slowed;
        nanosleep(&ts, 0);
    }
}
static int  ep_sets; /* the epoll sets made since it was last set to 0 */
static int  ep_made(int fd) { ep_sets += fd >= 0; return fd; }
static int  qev_test_epoll_create1(int flags) { mk_wait(); return lf_refuses(LF_EPOLL_CREATE) ? -1 : ep_made(epoll_create1(flags)); }
static int  qev_test_epoll_create(int size) { mk_wait(); return lf_refuses(LF_EPOLL_CREATE) ? -1 : ep_made(epoll_create(size)); }
#define epoll_create1 qev_test_epoll_create1
#define epoll_create  qev_test_epoll_create
#include <poll.h>
static int qev_test_poll(struct pollfd *fds, nfds_t n, int timeout) { return lf_refuses(LF_POLL) ? -1 : poll(fds, n, timeout); }
#define poll qev_test_poll
static int ew_write_fd = -1;
static int ew_foreign; /* the next wait that gives events gives one more first: of a descriptor far out of range */
static int
qev_test_epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout) {
    if (lf_refuses(LF_EPOLL_WAIT))
        return -1;
    int const n = epoll_wait(epfd, events, maxevents, timeout);
    if (n == 0 && ew_write_fd >= 0) {
        int const master = ew_write_fd;
        ew_write_fd      = -1;
        if (write(master, "z\n", 2) != 2)
            ew_write_fd = -2; /* the line was not written: the leg says so */
    }
    if (ew_foreign && n >= 1 && n < maxevents) {
        int k;
        for (k = n; k > 0; --k)
            events[k] = events[k - 1];
        events[0].events   = EPOLLIN;
        events[0].data.u64 = 0x7ffffff0u;
        ew_foreign = 0;
        return n + 1;
    }
    return n;
}
#define epoll_wait qev_test_epoll_wait
/* and three calls a loop asks once before it counts on them, each refused on demand (Huly QB-1284).
   epoll_pwait2: the loop's question is its one call with a timespec of zero -- a wait of nothing goes through
   epoll_wait --, refused with pw_ask_errno, the first pw_ask_times times when that is set; a wait is any other call,
   refused once with pw_wait_errno. */
#include <sys/syscall.h>
#include <sys/timerfd.h>
#if EV_USE_EPOLL_PWAIT2
static int pw_ask_errno, pw_ask_times, pw_wait_errno, pw_asked, pw_waits;
static int
qev_test_epoll_pwait2(int epfd, struct epoll_event *events, int maxevents, const struct timespec *ts, const sigset_t *mask) {
    if (ts && !ts->tv_sec && !ts->tv_nsec) {
        ++pw_asked;
        if (pw_ask_errno && (!pw_ask_times || pw_asked <= pw_ask_times)) {
            errno = pw_ask_errno;
            return -1;
        }
    } else {
        ++pw_waits;
        if (lf_refuses(LF_PWAIT2))
            return -1;
        if (pw_wait_errno) {
            errno         = pw_wait_errno;
            pw_wait_errno = 0;
            return -1;
        }
    }
    return epoll_pwait2(epfd, events, maxevents, ts, mask);
}
#define epoll_pwait2 qev_test_epoll_pwait2
#endif
/* the arming of the realtime timerfd (the one call with TFD_TIMER_CANCEL_ON_SET) answers tfs_errno; with ECANCELED the
   timer is armed first, as the kernel arms it when the wall clock was set since the last arming */
static int tfs_errno, tfs_arms;
/* and the making of a timerfd answers tfc_errno when set */
static int tfc_errno;
/* and the armings of the io_uring backend's own timerfd are counted, the instant of the last one kept */
static int             ur_tfd_arms;
static struct timespec ur_tfd_armed;
static int qev_test_timerfd_create(int clockid, int flags) {
    if (tfc_errno) {
        errno = tfc_errno;
        return -1;
    }
    return timerfd_create(clockid, flags);
}
static int
qev_test_timerfd_settime(int fd, int flags, const struct itimerspec *new_value, struct itimerspec *old_value) {
    if (flags & TFD_TIMER_CANCEL_ON_SET) {
        ++tfs_arms;
        if (tfs_errno) {
            if (tfs_errno == ECANCELED)
                (void) timerfd_settime(fd, flags, new_value, old_value);
            errno = tfs_errno;
            return -1;
        }
    } else if (lf_refuses(LF_RING_TFD)) /* every other timerfd of ev.c is the io_uring backend's own */
        return -1;
    else {
        ++ur_tfd_arms;
        ur_tfd_armed = new_value->it_value;
    }
    return timerfd_settime(fd, flags, new_value, old_value);
}
#define timerfd_settime qev_test_timerfd_settime
#define timerfd_create  qev_test_timerfd_create
/* io_uring_setup's answer loses the feature bits of ur_lost_features, as an older kernel gives it: the sixth word of
   struct io_uring_params. Every syscall() of ev.c passes here; all but that one are the kernel's, untouched. Two
   things are read on the way: the flags the last ring was made with (the third word), and how many times a loop
   entered the kernel for completions (io_uring_enter with IORING_ENTER_GETEVENTS, its fourth argument's first bit). */
static unsigned ur_lost_features, ur_ring_flags;
static int      ur_getevents;
/* and the most a submission asked the kernel to take, since it was last set to 0 */
static long ur_most_asked;
/* and a submission -- io_uring_enter with something to submit and no flag -- is refused EBUSY when its place among the
   submissions made since the plan was set is a bit of the plan: what Linux 5.5 to 5.12 answer while completions that
   overflowed the queue wait for room in it. A submission made again after a refusal takes the next place. */
static unsigned long long ur_busy_plan;
static int                ur_busy_seen, ur_busy_given;
/* or, when this points at a ring's flags, for as long as one of ur_busy_while is up there: stricter than those kernels,
   which bring in what the queue has room for before they refuse (fs/io_uring.c, io_submit_sqes()) */
static const unsigned *ur_busy_flags;
static unsigned        ur_busy_while;
/* and linux aio's question as it comes up -- io_getevents for nothing -- answers EINTR that many times first, as the
   kernel answers it when a signal is pending and it has no event to give (fs/aio.c, io_getevents(); where ev.c makes
   the call through here: not through its own asm block) */
static int aio_asked_interrupted;
/* and io_submit takes that many requests at a time when set, and the cancels are counted, those of a request whose key
   is not the kernel's 0 beside them: io_cancel refuses such a request, one in flight as well (fs/aio.c, io_cancel()) */
#if EV_USE_LINUXAIO
#include <linux/aio_abi.h>
static long aio_takes;
static int  aio_cancels, aio_cancels_keyed;
#endif
static long
qev_test_syscall(long nr, long a, long b, long c, long d, long e, long f) {
    long r;
#ifdef SYS_io_getevents
    if (nr == SYS_io_getevents && b == 0 && c == 0 && aio_asked_interrupted > 0) {
        --aio_asked_interrupted;
        errno = EINTR;
        return -1;
    }
#endif
#ifdef SYS_io_uring_enter
    if (nr == SYS_io_uring_enter && b > ur_most_asked)
        ur_most_asked = b;
    if (nr == SYS_io_uring_enter && lf_refuses(LF_ENTER))
        return -1;
    if (nr == SYS_io_uring_enter && (d & 1) && lf_refuses(LF_GETEVENTS)) /* the form that asks for the backlog, alone */
        return -1;
#endif
#ifdef SYS_io_uring_setup
    if (nr == SYS_io_uring_setup) {
        mk_wait();
        if (mk_ring_errno) {
            errno = mk_ring_errno;
            return -1;
        }
    }
#endif
#ifdef SYS_io_setup
    if (nr == SYS_io_setup)
        mk_wait();
    if (nr == SYS_io_setup && lf_refuses(LF_AIO_SETUP))
        return -1;
#endif
#ifdef SYS_io_submit
    if (nr == SYS_io_submit && lf_refuses(LF_AIO_SUBMIT))
        return -1;
#endif
#if EV_USE_LINUXAIO
    if (nr == SYS_io_submit && aio_takes && b > aio_takes)
        b = aio_takes;
    if (nr == SYS_io_cancel) {
        struct iocb *volatile asked = (struct iocb *) b; /* through a volatile, as below */
        ++aio_cancels;
        aio_cancels_keyed += asked->aio_key != 0;
    }
#endif
#ifdef SYS_io_getevents
    if (nr == SYS_io_getevents && lf_refuses(LF_AIO_GETEVENTS))
        return -1;
#endif
#ifdef SYS_io_uring_enter
    if (nr == SYS_io_uring_enter && b > 0 && !(d & 1)) {
        int const place = ur_busy_seen++;
        if ((place < 64 && (ur_busy_plan >> place & 1)) || (ur_busy_flags && (__atomic_load_n(ur_busy_flags, __ATOMIC_ACQUIRE) & ur_busy_while))) {
            ++ur_busy_given;
            errno = EBUSY;
            return -1;
        }
    }
#endif
    r = syscall(nr, a, b, c, d, e, f);
#ifdef SYS_io_uring_enter
    if (nr == SYS_io_uring_enter && (d & 1))
        ++ur_getevents;
#endif
#ifdef SYS_io_uring_setup
    if (nr == SYS_io_uring_setup && r >= 0) {
        unsigned *volatile made = (unsigned *) b; /* through a volatile, as below */
        ur_ring_flags = made[2];
    }
    if (nr == SYS_io_uring_setup && r >= 0 && ur_lost_features) {
        /* through a volatile: a copy of this function the compiler makes for another call's constant second argument
           does not read that constant as an address */
        unsigned *volatile params = (unsigned *) b;
        params[5] &= ~ur_lost_features;
    }
#endif
    return r;
}
/* one reading of the loop's monotonic clock, the first or the second since wait_for() (below): what a blocking pass
   sizes its wait from, or its wait made again. Every reading is the kernel's, untouched */
static struct timespec nw_read;
static int             nw_watching; /* readings still to come, that one the last */
static int qev_test_clock_gettime(clockid_t id, struct timespec *ts) {
    int const r = clock_gettime(id, ts);
    if (nw_watching && id != CLOCK_REALTIME && id != CLOCK_THREAD_CPUTIME_ID && --nw_watching == 0)
        nw_read = *ts;
    return r;
}
#define clock_gettime qev_test_clock_gettime
#define QEV_TEST_SYSCALL7(nr, a, b, c, d, e, f, ...) \
    qev_test_syscall((long) (nr), (long) (a), (long) (b), (long) (c), (long) (d), (long) (e), (long) (f))
#define syscall(...) QEV_TEST_SYSCALL7(__VA_ARGS__, 0, 0, 0, 0, 0, 0, 0)
#include "../ev.c"
/* the size profile must compile the asm block wherever ev.c would (its own condition): a build that did not would run
   every check through libc's syscall() and witness nothing of it */
#if defined(QEV_TEST_SIZE_PROFILE) && EV_NEED_SYSCALL && defined(__GNUC__) && defined(__linux) && defined(ECB_AMD64) \
    && ECB_AMD64 && !defined(ev_syscall)
#error "linux-internals-size must compile ev.c's syscall asm block (EV_FEATURES without its code bit, x86-64 GCC / Clang)"
#endif

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
/* the pseudo-terminal calls, declared here whatever feature macros the headers above were read with */
extern int   posix_openpt(int flags);
extern int   grantpt(int fd);
extern int   unlockpt(int fd);
extern char *ptsname(int fd);

static int g_fail = 0, g_run = 0, g_skip = 0;
static int g_isolated_fd = -1; /* in a process run_isolated() made: its result pipe's write end; -1 elsewhere */
#define OK(cond, name)   do { ++g_run; if (cond) printf("  PASS  %s\n", (name)); else { printf("  FAIL  %s\n", (name)); ++g_fail; } } while (0)
#define SKIP(name, why)  do { ++g_skip; printf("  SKIP  %s (%s)\n", (name), (why)); } while (0)

static void msleep(int ms) { struct timespec ts = {ms / 1000, (ms % 1000) * 1000L * 1000L}; nanosleep(&ts, NULL); }

/* ---- a case whose pass has to wait (Huly QB-1284) ----
   Some cases hold what a pass does in its WAIT, which a timer 5 to 500 ms away ends. A timer counts from the loop's time:
   a host that stops the thread between its start and the pass for longer than that leaves the pass no wait to make, and
   the case nothing to judge -- one ordinary turn of a busy host's scheduler, for the shortest. The case says which timer
   its pass waits for, just before it (wait_for()), and the proof is the loop's own: the first reading of its clock after
   that, the one the pass sizes its wait from, at the timer's instant or past it. Then, and only then, the case is made
   again, three tries at most, and a line says so. A pass that had a wait and did not make it, or made it too long, is
   judged at once; and a case that had no wait at any of the three is red, in words: it was not judged.

       struct waited w = {0, 0, 0};
       while (waited_again(&w)) { the case, wait_for(&its_timer) before its pass; waited_ok(&w, verdict, name); }  */
struct waited { int tries, judged, lost; };
enum { W_RED, W_GREEN, W_AGAIN };
static ev_tstamp nw_due = -1.; /* the instant of the timer the pass waits for; under 0: none said */
static int       nw_lost;      /* a pass of this try had no wait left */
static void nw_settle(void) {
    if (nw_due >= 0. && !nw_watching && EV_TS_GET(nw_read) >= nw_due)
        nw_lost = 1;
    nw_due      = -1.;
    nw_watching = 0;
}
static void wait_from(ev_timer *t, int reading) {
    nw_settle(); /* a case of several passes: each had its wait, or the try is lost */
    nw_due      = ev_at(t);
    nw_watching = reading;
}
static void wait_for(ev_timer *t) { wait_from(t, 1); }
/* the pass is woken before its timer, and has to wait again: from its second reading, made as it wakes */
static void wait_again_for(ev_timer *t) { wait_from(t, 2); }
static int waited_again(struct waited *w) {
    nw_due      = -1.;
    nw_watching = nw_lost = 0;
    return !w->judged;
}
static int waited_verdict(struct waited *w, int ok) {
    nw_settle();
    ++w->tries;
    if (nw_lost && w->tries < 3)
        return W_AGAIN;
    w->judged = 1;
    w->lost   = nw_lost;
    return ok && !w->lost ? W_GREEN : W_RED;
}
static void waited_ok(struct waited *w, int ok, const char *name) {
    char      said[900];
    int const verdict = waited_verdict(w, ok);
    if (verdict == W_AGAIN) {
        printf("  NOTE  %.200s: try %d of 3: its timer's instant had passed before its pass could wait for it: made again\n", name, w->tries);
        return;
    }
    if (w->lost)
        snprintf(said, sizeof said, "%s: NOT JUDGED -- in each of 3 tries its timer's instant had passed before its pass could wait for it: no wait was left to make", name);
    else if (w->tries > 1)
        snprintf(said, sizeof said, "%s (try %d: no wait was left to its pass before)", name, w->tries);
    else
        snprintf(said, sizeof said, "%s", name);
    OK(verdict == W_GREEN, said);
}
static void w_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; }
/* the helper's own verdicts, the stop made here: 10 ms over a 5 ms timer, where a host puts it. An unstopped try's timer
   is a minute away, and one at once ends its pass */
static void waited_group(void *p) {
    static const struct { int stops, ok, verdict, tries, lost; const char *name; } c[] = {
        {0, 0, W_RED, 1, 0, "a case whose pass had its wait and failed is red at its first try, never made again"},
        {1, 1, W_GREEN, 2, 0, "a case whose timer's instant passed before its pass is made again, and judged at the try that had a wait: green"},
        {2, 0, W_RED, 3, 0, "and red there, when it failed"},
        {3, 1, W_RED, 3, 1, "a case with no wait left in any of three tries is red, whatever it says itself"},
    };
    int *const      expected = (int *) p;
    struct ev_loop *l        = ev_loop_new(EVFLAG_AUTO | EVFLAG_NOENV);
    size_t          i;
    *expected += (int) (sizeof c / sizeof c[0]);
    for (i = 0; i < sizeof c / sizeof c[0]; ++i) {
        struct waited w       = {0, 0, 0};
        int           verdict = W_AGAIN;
        while (l && waited_again(&w)) {
            int const stopped = w.tries < c[i].stops;
            ev_timer  t, at_once;
            ev_now_update(l);
            ev_timer_init(&t, w_timer_cb, stopped ? 0.005 : 60., 0.); ev_timer_start(l, &t);
            ev_timer_init(&at_once, w_timer_cb, 0., 0.); ev_timer_start(l, &at_once);
            if (stopped)
                msleep(10);
            wait_for(&t);
            ev_run(l, EVRUN_ONCE);
            ev_timer_stop(l, &at_once);
            ev_timer_stop(l, &t);
            verdict = waited_verdict(&w, c[i].ok);
        }
        OK(l && verdict == c[i].verdict && w.tries == c[i].tries && w.lost == c[i].lost, c[i].name);
    }
    if (l)
        ev_loop_destroy(l);
}

static int       rs_calls;
static ev_tstamp rs_cb(ev_periodic *w, ev_tstamp now) { (void) w; ++rs_calls; return now + 3600.; }
static int       per_hits;
static void      per_cb(struct ev_loop *l, ev_periodic *w, int r) { (void) l; (void) w; (void) r; ++per_hits; }

/* the timerfd's callback, as the loop invokes it when the fd is readable */
static void timerfd_wakes(struct ev_loop *l) { timerfdcb(l, &l->timerfd_w, EV_READ); }

/* A rescheduled periodic armed, then the timerfd wakes with no clock change: is the rescheduler
   asked again? With jump != 0 the loop's recorded offset is moved first, as a wall-clock set
   moves it, and the rescheduler must then be asked. Returns the calls the wake made, or -1 when
   the loop has no timerfd. */
static int reschedules_on_wake(double jump) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_periodic     p;
    int             calls;
    ev_periodic_init(&p, per_cb, 0., 0., rs_cb);
    ev_periodic_start(l, &p); /* the first periodic creates and arms the timerfd */
    if (!ev_is_active(&l->timerfd_w)) {
        ev_periodic_stop(l, &p);
        ev_loop_destroy(l);
        return -1;
    }
    ev_run(l, EVRUN_NOWAIT);
    rs_calls = 0;
    l->rtmn_diff -= jump;
    timerfd_wakes(l);
    calls = rs_calls;
    ev_periodic_stop(l, &p);
    ev_loop_destroy(l);
    return calls;
}

/* An interval periodic falls due (50 ms out, then hourly) and the timerfd wakes before the pass
   that would deliver it: does that pass still fire it? wake == 0 is the control, no wake. */
static int fires_after_wake(int wake) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_periodic     p;
    ev_tstamp       due;
    int             hits;
    ev_now_update(l);
    due = ev_now(l) + 0.05;
    ev_periodic_init(&p, per_cb, due, 3600., 0);
    ev_periodic_start(l, &p);
    if (ev_periodic_at(&p) > due + 1.)
        nw_lost = 1; /* the instant had passed as it was started: it is due in an hour, and rightly so */
    if (!ev_is_active(&l->timerfd_w)) {
        ev_periodic_stop(l, &p);
        ev_loop_destroy(l);
        return -1;
    }
    per_hits = 0;
    ev_run(l, EVRUN_NOWAIT); /* not due yet */
    msleep(100);             /* now it is, by the wall clock and by the loop's next reading */
    if (wake)
        timerfd_wakes(l);
    ev_run(l, EVRUN_NOWAIT);
    hits = per_hits;
    ev_periodic_stop(l, &p);
    ev_loop_destroy(l);
    return hits;
}

/* ---- the realtime timerfd is the loop's own (Huly QB-1277) ----
   The first periodic creates the timerfd, and it lives as long as the loop. It counted in iocnt --
   ev_io_count, what an embedder reads before it polls, and what ev_run reads before it skips a
   non-blocking poll -- so from the first periodic on, every NOWAIT pass polled the backend, the
   periodic long stopped. It is the loop's own, like the evpipe: a NOWAIT pass learns of a jump
   without it, reading the wall clock MIN_TIMEJUMP/2 after its last read (ev_timer_next names that
   read), and a blocking pass still polls it -- the long sleep relies on it. The polls are counted
   through a wrapper over the loop's backend_poll. */
static void (*real_poll)(struct ev_loop *, ev_tstamp);
static int   polls;
static void  counting_poll(struct ev_loop *l, ev_tstamp t) { ++polls; real_poll(l, t); }
static void  count_polls(struct ev_loop *l) { real_poll = l->backend_poll; l->backend_poll = counting_poll; polls = 0; }
static void  io_noop(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) w; (void) r; }

/* A hundred NOWAIT passes over a loop holding one far periodic -- stopped first when stop != 0 --
   and one quiet pipe when fd != 0. Returns the backend polls they made (-1: no timerfd); *count
   gets ev_io_count before the passes. */
static int nowait_polls(int stop, int fd, unsigned *count) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_periodic     p;
    ev_io           w;
    int             fds[2] = {-1, -1}, n;
    ev_periodic_init(&p, per_cb, ev_now(l) + 3600., 0., 0);
    ev_periodic_start(l, &p);
    if (!ev_is_active(&l->timerfd_w)) {
        ev_periodic_stop(l, &p);
        ev_loop_destroy(l);
        return -1;
    }
    if (stop)
        ev_periodic_stop(l, &p);
    if (fd && pipe(fds) == 0) {
        ev_io_init(&w, io_noop, fds[0], EV_READ);
        ev_io_start(l, &w);
    }
    *count = ev_io_count(l);
    count_polls(l);
    for (n = 0; n < 100; ++n)
        ev_run(l, EVRUN_NOWAIT);
    n = polls;
    l->backend_poll = real_poll;
    if (fds[0] >= 0) {
        ev_io_stop(l, &w);
        close(fds[0]);
        close(fds[1]);
    }
    ev_periodic_stop(l, &p);
    ev_loop_destroy(l);
    return n;
}

/* A blocking pass over a far periodic (and a 2 s guard timer) while the timerfd turns readable
   50 ms in -- re-armed here to that deadline, the way a clock set makes it readable: is the pass
   woken by it, and its callback run? Returns the callback's runs, or -1 with no timerfd; *slept
   gets the pass's length. */
static int       tfd_hits;
static void      counting_tfd_cb(struct ev_loop *l, ev_io *w, int r) { ++tfd_hits; timerfdcb(l, w, r); }
static void      guard_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; }
static int blocking_pass_sees_timerfd(double *slept) {
    struct ev_loop   *l = ev_loop_new(EVFLAG_AUTO);
    ev_periodic       p;
    ev_timer          guard;
    struct itimerspec its = {{0, 0}, {0, 0}};
    struct timespec   rt;
    ev_tstamp         t0;
    int               hits;
    ev_periodic_init(&p, per_cb, ev_now(l) + 3600., 0., 0);
    ev_periodic_start(l, &p);
    if (!ev_is_active(&l->timerfd_w)) {
        ev_periodic_stop(l, &p);
        ev_loop_destroy(l);
        return -1;
    }
    ev_timer_init(&guard, guard_cb, 2., 0.);
    ev_timer_start(l, &guard);
    ev_set_cb(&l->timerfd_w, counting_tfd_cb);
    tfd_hits = 0;
    clock_gettime(CLOCK_REALTIME, &rt);
    its.it_value.tv_sec  = rt.tv_sec + (rt.tv_nsec + 50000000L) / 1000000000L;
    its.it_value.tv_nsec = (rt.tv_nsec + 50000000L) % 1000000000L;
    timerfd_settime(l->timerfd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &its, 0);
    t0 = ev_time();
    ev_run(l, EVRUN_ONCE);
    *slept = ev_time() - t0;
    hits   = tfd_hits;
    ev_timer_stop(l, &guard);
    ev_periodic_stop(l, &p);
    ev_loop_destroy(l);
    return hits;
}

/* The pass qb's gate makes once ev_timer_next is due: the wall clock was set 10 s ahead of what the
   loop recorded (its offset moved, as in reschedules_on_wake) and its last read of it is a second
   old. Does that NOWAIT pass, handed the embedder's reading, reschedule the periodics -- without a
   backend poll, so without the timerfd? Returns the rescheduler's calls (-1: no timerfd); *due says
   whether ev_timer_next named the read before the pass, *polled counts the pass's polls and *next
   whether the next read moved half a second on. */
static int nowait_pass_sees_jump(int *due, int *polled, int *next) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_periodic     p;
    ev_tstamp       now;
    int             calls;
    ev_periodic_init(&p, per_cb, 0., 0., rs_cb);
    ev_periodic_start(l, &p);
    if (!ev_is_active(&l->timerfd_w)) {
        ev_periodic_stop(l, &p);
        ev_loop_destroy(l);
        return -1;
    }
    ev_run(l, EVRUN_NOWAIT);
    rs_calls = 0;
    l->rtmn_diff -= 10.;
    l->now_floor -= 1.;
    now  = ev_clock_now();
    *due = ev_timer_next(l) < now;
    count_polls(l);
    ev_now_set(l, now);
    ev_run(l, EVRUN_NOWAIT);
    *polled         = polls;
    l->backend_poll = real_poll;
    *next           = ev_timer_next(l) > now + 0.4;
    calls           = rs_calls;
    ev_periodic_stop(l, &p);
    ev_loop_destroy(l);
    return calls;
}

/* ---- the inotify fd is polled while a path is watched, and not after the last watch (Huly QB-1277) ----
   The first ev_stat creates the loop's inotify fd, and it lives as long as the loop. Its watcher was
   started then for good: after the last ev_stat stopped it still counted in ev_io_count, and every
   NOWAIT pass of a loop holding anything else polled. It must run while a watch exists -- a change of
   a path on a local filesystem reaches the loop through that fd alone (the stat timer is off there) --
   so it is started with the first watch and stopped with the last (infy_sync). The watchers watch two
   files of their own under /tmp; *a and *b count the callbacks of each. */
#if EV_USE_INOTIFY && EV_STAT_ENABLE
static int  st_a, st_b;
static void st_cb_a(struct ev_loop *l, ev_stat *w, int r) { (void) l; (void) w; (void) r; ++st_a; }
static void st_cb_b(struct ev_loop *l, ev_stat *w, int r) { (void) l; (void) w; (void) r; ++st_b; }
static int  mk_file(char *path) {
    int fd = mkstemp(path), ok;
    if (fd < 0)
        return -1;
    ok = write(fd, "a", 1) == 1;
    close(fd);
    if (!ok)
        unlink(path); /* made here, and failed: removed here */
    return ok ? 0 : -1;
}
static void append(const char *path) {
    FILE *f = fopen(path, "a");
    if (f) {
        fputs("b", f);
        fclose(f);
    }
}
static int infy_on(struct ev_loop *l) { return ev_is_active(&l->fs_w) && ev_io_count(l) == 1; }
static int infy_off(struct ev_loop *l) { return !ev_is_active(&l->fs_w) && ev_io_count(l) == 0; }
#endif
#if (EV_USE_INOTIFY && EV_STAT_ENABLE) || EV_USE_LINUXAIO
/* NOWAIT passes until *hits moves or two seconds went by; returns whether it moved */
static int pump_until(struct ev_loop *l, int *hits) {
    int       before = *hits;
    ev_tstamp t0     = ev_time();
    while (*hits == before && ev_time() - t0 < 2.)
        ev_run(l, EVRUN_NOWAIT);
    return *hits != before;
}
#endif

struct infy_result {
    int ran;          /* 0: the loop made no inotify fd, or no_file */
    int no_file;      /* its two files could not be made under /tmp (a host property: skip, named) */
    int watched;      /* one ev_stat: the watcher runs and counts */
    int delivered;    /* a change of the file reached its callback through NOWAIT passes */
    int stopped;      /* the ev_stat stopped: the watcher stopped, no count */
    int no_poll;      /* and a hundred NOWAIT passes beside a far timer made no poll */
    int balanced;     /* the referenced active count is what it was before the first start */
    int stale_quiet;  /* events queued for a removed watch, read when the watcher restarts, call nobody */
    int restarted;    /* the second ev_stat restarted the watcher, and its own change is delivered */
    int fork_kept;    /* infy_fork with a watch: a new fd, the watcher running, a change delivered */
    int fork_idle;    /* infy_fork with no watch: the watcher stays stopped, the count balanced */
};

static struct infy_result infy_lifecycle(void) {
    struct infy_result res = {0};
#if EV_USE_INOTIFY && EV_STAT_ENABLE
    char               pa[] = "/tmp/qev-qb1277-a-XXXXXX", pb[] = "/tmp/qev-qb1277-b-XXXXXX";
    struct ev_loop    *l    = ev_loop_new(EVFLAG_AUTO);
    ev_stat            a, b;
    ev_timer           far_off;
    int                active0, n;
    int                made_a = mk_file(pa) == 0, made_b = made_a && mk_file(pb) == 0;
    if (!made_a || !made_b) {
        res.no_file = 1;
        ev_loop_destroy(l);
        if (made_a)
            unlink(pa); /* only what this test made: a failed mkstemp leaves a name it may not own */
        return res;
    }
    active0 = *ev_active_count_addr(l);
    ev_stat_init(&a, st_cb_a, pa, 0.);
    ev_stat_start(l, &a);
    if (l->fs_fd < 0) { /* inotify refused: the stat watcher polls, nothing to measure */
        ev_stat_stop(l, &a);
        ev_loop_destroy(l);
        unlink(pa);
        unlink(pb);
        return res;
    }
    res.ran = 1;
    res.watched = infy_on(l);
    append(pa);
    res.delivered = pump_until(l, &st_a);
    ev_stat_stop(l, &a);
    res.stopped = infy_off(l);
    ev_timer_init(&far_off, guard_cb, 3600., 0.);
    ev_timer_start(l, &far_off);
    count_polls(l);
    for (n = 0; n < 100; ++n)
        ev_run(l, EVRUN_NOWAIT);
    res.no_poll        = polls == 0;
    l->backend_poll    = real_poll;
    res.balanced       = *ev_active_count_addr(l) == active0 + 1; /* + the far timer */

    /* a change queued for a, then a stopped before any pass read it: its events, and the IN_IGNORED of
       its removed watch, wait in the fd while the watcher is stopped and are read when b restarts it */
    ev_stat_start(l, &a);
    append(pa);
    ev_stat_stop(l, &a);
    st_a = st_b = 0;
    ev_stat_init(&b, st_cb_b, pb, 0.);
    ev_stat_start(l, &b);
    for (n = 0; n < 50; ++n)
        ev_run(l, EVRUN_NOWAIT);
    res.stale_quiet = st_a == 0 && st_b == 0;
    res.restarted   = infy_on(l);
    append(pb);
    res.restarted = res.restarted && pump_until(l, &st_b);

    infy_fork(l);
    res.fork_kept = l->fs_fd >= 0 && infy_on(l);
    append(pb);
    res.fork_kept = res.fork_kept && pump_until(l, &st_b);
    ev_stat_stop(l, &b);
    infy_fork(l);
    res.fork_idle = l->fs_fd >= 0 && infy_off(l) && *ev_active_count_addr(l) == active0 + 1;

    ev_timer_stop(l, &far_off);
    ev_loop_destroy(l);
    unlink(pa);
    unlink(pb);
#endif
    return res;
}

/* a loop on exactly this backend, whatever LIBEV_FLAGS says, or 0 */
static struct ev_loop *loop_on(unsigned int backend) {
    struct ev_loop *l = ev_loop_new(backend | EVFLAG_NOENV);
    if (l && ev_backend(l) != backend) {
        ev_loop_destroy(l);
        l = 0;
    }
    return l;
}

/* ---- the clock of a loop whose backend was slow to make is fresh as the loop is handed back (Huly QB-1284) ----
   The loop read the time and then made its backend: a 20 ms timer armed as ev_loop_new() returned fired as early as
   the kernel had been slow -- 11.5 ms after the return on a Linux 5.10 that took its time over a ring. The calls that
   make the kernel's side take 40 ms here, on each backend that has one, and a ring refused as slowly hands over to
   epoll. test-loops slows every backend's allocations, through the public interface. The 20 ms are counted from the
   first reading after the return: five tries, one whole is enough, and a clock left behind gives none. */
static void mk_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) r; ++*(int *) w->data; }
static void mk_row(const char *what, unsigned int asked, unsigned int expect, int ring_errno, int calls) {
    ev_tstamp best = 0.;
    int       tries, fired = 0, came_up = 1, slowed = 0;
    char      name[320];
    for (tries = 0; tries < 5 && best < 0.0195 && came_up; ++tries) {
        struct ev_loop *l;
        ev_timer        w;
        ev_tstamp       made;
        mk_slow = 1; mk_slowed = 0; mk_ring_errno = ring_errno;
        l       = ev_loop_new(asked | EVFLAG_NOENV);
        made    = get_clock(); /* the return */
        mk_slow = 0; mk_ring_errno = 0;
        slowed  = mk_slowed;
        came_up = l && ev_backend(l) == expect;
        if (came_up) {
            fired = 0;
            ev_timer_init(&w, mk_cb, 0.020, 0.); w.data = &fired; ev_timer_start(l, &w);
            ev_run(l, 0);
            made = get_clock() - made;
            if (made > best) best = made;
        }
        if (l)
            ev_loop_destroy(l);
    }
    snprintf(name, sizeof name, "%s: a 20 ms timer armed as ev_loop_new() returns fires no sooner, %d call(s) of 40 ms made meanwhile (%.1f ms after the return, the longest of %d tries; QB-1284)",
             what, slowed, best * 1e3, tries);
    OK(came_up && fired == 1 && slowed >= calls && best >= 0.0195, name);
}
static int host_gives_iouring(void);
static int aio_offered(void);
static void slow_backend_group(void *p) {
    int *const expected = (int *) p;
    if (ev_supported_backends() & EVBACKEND_EPOLL) {
        *expected += 1;
        mk_row("epoll, its set slow to make", EVBACKEND_EPOLL, EVBACKEND_EPOLL, 0, 1);
    } else
        SKIP("epoll, its set slow to make", "epoll is not compiled in");
    if (host_gives_iouring()) {
        *expected += 1;
        mk_row("io_uring, its ring slow to make", EVBACKEND_IOURING, EVBACKEND_IOURING, 0, 1);
    } else
        SKIP("io_uring, its ring slow to make", "the kernel, or a filter, gives no ring here");
#if EV_USE_IOURING && EV_USE_EPOLL && defined(SYS_io_uring_setup)
    *expected += 1;
    mk_row("a ring refused as slowly, then epoll", EVBACKEND_IOURING | EVBACKEND_EPOLL, EVBACKEND_EPOLL, ENOSYS, 2);
#endif
#if EV_USE_LINUXAIO && !defined(ev_syscall) /* the size build makes io_setup through ev.c's asm block: nothing to slow */
    if (aio_offered()) {
        *expected += 1;
        mk_row("linux aio, its context and its epoll set slow to make", EVBACKEND_LINUXAIO, EVBACKEND_LINUXAIO, 0, 2);
    } else
        SKIP("linux aio, its context slow to make", "the kernel is older than 4.19, or refuses io_setup a loop's fifteen events");
#endif
}

/* ---- the linux aio backend's own epoll fd is no fd a poll is for (Huly QB-1277) ----
   The backend watches its own epoll set -- the fds aio refuses -- through an ev_io started at loop_init,
   and that ev_io counted: a linux aio loop with nothing but a far timer polled on every NOWAIT pass. The
   fds in that set are the embedder's ev_io watchers, which count for themselves. Returns -1 when the
   kernel offers no linux aio; else *count gets ev_io_count on the fresh loop, *polls_far the polls of a
   hundred NOWAIT passes beside a far timer, *piped whether a quiet pipe then counts 1 and a byte on it
   reaches its callback through NOWAIT passes. */
#if EV_USE_LINUXAIO
static int  aio_hits;
static void aio_cb(struct ev_loop *l, ev_io *w, int r) {
    char    c;
    ssize_t got = read(w->fd, &c, 1); /* the byte the pump wrote */
    (void) l;
    (void) r;
    (void) got;
    ++aio_hits;
}
#endif
static int aio_own_fd(unsigned *count, int *polls_far, int *piped) {
#if EV_USE_LINUXAIO
    struct ev_loop *l = loop_on(EVBACKEND_LINUXAIO);
    ev_timer        far_off;
    ev_io           w;
    int             fds[2], n;
    if (!l)
        return -1;
    *count = ev_io_count(l);
    ev_timer_init(&far_off, guard_cb, 3600., 0.);
    ev_timer_start(l, &far_off);
    count_polls(l);
    for (n = 0; n < 100; ++n)
        ev_run(l, EVRUN_NOWAIT);
    *polls_far      = polls;
    l->backend_poll = real_poll;
    *piped          = 0;
    if (pipe(fds) == 0) {
        ev_io_init(&w, aio_cb, fds[0], EV_READ);
        ev_io_start(l, &w);
        aio_hits = 0;
        *piped   = ev_io_count(l) == 1 && write(fds[1], "x", 1) == 1 && pump_until(l, &aio_hits);
        ev_io_stop(l, &w);
        close(fds[0]);
        close(fds[1]);
    }
    ev_timer_stop(l, &far_off);
    ev_loop_destroy(l);
    return 0;
#else
    (void) count;
    (void) polls_far;
    (void) piped;
    return -1;
#endif
}

/* A descriptor epoll_ctl refuses while a pass reifies -- ENOSPC, on a descriptor that is open, in every build -- is
   killed there, its watcher stopped and told EV_ERROR: that pass has something to invoke and does not then wait its
   timeout (Huly QB-1283: it slept until the 0.5 s timer before telling it). Returns 1 when the kill was
   told, 0 when it was not, -1 with no epoll loop or no pipe; *took is the pass's length. */
static int  rk_told, rk_events;
static void rk_io_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) w; ++rk_told; rk_events |= r; }
static void rk_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; }
static int reify_kill_wait(double *took) {
    struct ev_loop *l = loop_on(EVBACKEND_EPOLL);
    int             fds[2];
    ev_io           w;
    ev_timer        t;
    ev_tstamp       began;
    if (!l)
        return -1;
    if (pipe(fds) != 0) {
        ev_loop_destroy(l);
        return -1;
    }
    rk_told = rk_events = 0;
    ctl_refuse_fd = fds[0];
    began = ev_time();
    ev_now_update(l);
    ev_timer_init(&t, rk_timer_cb, 0.5, 0.); ev_timer_start(l, &t);
    ev_io_init(&w, rk_io_cb, fds[0], EV_READ); ev_io_start(l, &w);
    ev_run(l, EVRUN_ONCE); /* the reify refuses the pipe: killed, its EV_ERROR pending */
    *took = ev_time() - began;
    ctl_refuse_fd = -1;
    ev_io_stop(l, &w);
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
    close(fds[0]);
    close(fds[1]);
    return rk_told == 1 && (rk_events & EV_ERROR);
}

/* Linux aio's QB-1283 checks reach into the loop's aio state, which exists only where ev.c keeps the backend: with
   <linux/aio_abi.h>, io_getevents and epoll (a build without them stopped here). */
#if EV_USE_LINUXAIO
/* the head and tail of a linux aio loop's completion ring, as the kernel leaves them */
static void aio_ring_ends(struct ev_loop *l, unsigned *head, unsigned *tail) {
    struct aio_ring *ring = (struct aio_ring *) l->linuxaio_ctx;
    *head = *(volatile unsigned *) &ring->head;
    *tail = *(volatile unsigned *) &ring->tail;
}

static int  lb_fired;
static void lb_io_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) w; (void) r; }
static void lb_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; ++lb_fired; }

/* Linux aio, order A: a stopped watcher's cancel is made (its pass reifies the stop and
   does not poll), and the event a kernel worker posts for it is waited for IN THE RING -- seen there, white-box --
   before the blocking pass begins. That pass finds it as it starts; it tells nothing: the pass must still wait its
   100 ms timer (Huly QB-1283: it ended at once). Returns -1 with no linux aio loop or no pipe, 0 when the event never
   reached the ring within 2 s (no witness this try), 1 otherwise. */
static int linuxaio_stale_in_ring(double *took) {
    struct ev_loop *l = loop_on(EVBACKEND_LINUXAIO);
    int             fds[2], i;
    unsigned        head, tail;
    ev_io           w;
    ev_timer        t;
    ev_tstamp       began;
    if (!l)
        return -1;
    if (pipe(fds) != 0) {
        ev_loop_destroy(l);
        return -1;
    }
    ev_io_init(&w, lb_io_cb, fds[0], EV_READ); ev_io_start(l, &w);
    ev_run(l, EVRUN_NOWAIT);                 /* its poll submitted */
    ev_io_stop(l, &w);
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL); /* the stop reified: io_cancel made, not polled */
    for (i = 0; i < 2000; ++i) {             /* the worker posts the cancelled poll's event */
        aio_ring_ends(l, &head, &tail);
        if (head != tail)
            break;
        msleep(1);
    }
    if (head == tail) {
        ev_loop_destroy(l);
        close(fds[0]);
        close(fds[1]);
        return 0;
    }
    lb_fired = 0;
    began = ev_time();
    ev_now_update(l);
    ev_timer_init(&t, lb_timer_cb, 0.1, 0.); ev_timer_start(l, &t);
    ev_run(l, EVRUN_ONCE);
    *took = ev_time() - began;
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
    close(fds[0]);
    close(fds[1]);
    return 1;
}

/* the state letter of the process whose /proc/<pid>/stat `fd` was opened on ('S': asleep in a wait), or 0 -- read
   through a descriptor the parent opened before its fork, so the child reads the parent whatever pid namespace /proc
   was mounted for */
static char state_of(int fd) {
    char    buf[512], *close_paren;
    ssize_t got = pread(fd, buf, sizeof buf - 1, 0);
    if (got <= 0)
        return 0;
    buf[got] = '\0';
    close_paren = strrchr(buf, ')');
    return close_paren && close_paren[1] == ' ' ? close_paren[2] : 0;
}

/* Linux aio, order B: a poll armed by one pass and then made of an older generation -- as
   a stopped or changed watcher's poll is -- completes WHILE the next blocking pass sleeps: a child waits until this
   process is asleep in the pass (its /proc state 'S'), then writes the pipe, then waits to be killed after the pass
   (its exit is no signal in the pass). The ring is empty when the pass begins and the event is consumed in it. Its
   event tells nothing: the pass must sleep on to its 300 ms timer (Huly QB-1283: it ended at the wake). Returns -3
   when /proc/self is absent (ENOENT: no /proc, or one mounted for another pid namespace -- a host property, as a
   missing pseudo-terminal is), -2 when it is there but this process's state cannot be read from it (the child could
   not see it asleep), -1 with no linux aio loop, no pipe or no fork, 0 when the ring was not empty as the pass began or
   the event was not consumed in it (no witness this try), 1 otherwise.
   `collect`: the same under an io collect interval of 0.15 s -- ev_run sleeps it before the wait, the
   loop's time left where it was, and the re-wait after the wake is for the time left to a deadline that is the clock
   read as the wait begins, plus the wait (wait_deadline() -- which no other test holds on this backend). The
   loop's time plus the wait lies the sleep's length before the wait's end: with that for a deadline the re-wait finds
   none left, and the pass ends at the wake, its timer unfired. The sleep is an 'S' state too, so the child is first
   told that the WAIT began -- the loop's release callback writes it a byte right before io_getevents --, then sees the
   process asleep, and writes 20 ms into that wait. */
static int  lb_go_fd = -1; /* in the check's process: where the pass tells its watcher child that its wait begins */
static void lb_on_release(struct ev_loop *l) {
    (void) l;
    if (lb_go_fd >= 0) {
        if (write(lb_go_fd, "g", 1) != 1) {
            /* the child then never writes the pipe: no event consumed in the pass, no witness this try */
        }
        lb_go_fd = -1;
    }
}
static int linuxaio_stale_wake_on(double *took, int collect) {
    struct ev_loop *l;
    int             fds[2], go[2] = {-1, -1}, i, witnessed = 1, proc_fd;
    unsigned        head0, tail0, head1, tail1;
    ev_io           w;
    ev_timer        t;
    ev_tstamp       began;
    pid_t           pid, parent;
    if ((proc_fd = open("/proc/self/stat", O_RDONLY | O_CLOEXEC)) < 0)
        return errno == ENOENT ? -3 : -2;
    if (!state_of(proc_fd)) {
        close(proc_fd);
        return -2;
    }
    if (!(l = loop_on(EVBACKEND_LINUXAIO))) {
        close(proc_fd);
        return -1;
    }
    if (pipe(fds) != 0) {
        close(proc_fd);
        ev_loop_destroy(l);
        return -1;
    }
    ev_io_init(&w, lb_io_cb, fds[0], EV_READ); ev_io_start(l, &w);
    ev_run(l, EVRUN_NOWAIT);  /* its poll submitted */
    ++l->anfds[fds[0]].egen; /* and now of an older generation: its event will tell nothing */
    if (collect) {
        if (pipe(go) != 0) {
            close(proc_fd);
            ev_io_stop(l, &w);
            ev_loop_destroy(l);
            close(fds[0]);
            close(fds[1]);
            return -1;
        }
        ev_set_io_collect_interval(l, 0.15);
        ev_set_loop_release_cb(l, lb_on_release, 0);
    }
    parent = getpid();
    pid    = fork();
    if (pid == 0) {
        /* never the holder of a verdict nor an orphan: the result pipe of the process the check runs in closed here
           (it would keep its reader from the EOF of a death in the pass), and this child gone with its parent -- killed
           with it where the kernel takes PR_SET_PDEATHSIG, and leaving once it is gone where a sandbox refuses that:
           asked at every step of both its waits -- a parent that died before it was seen asleep left this child
           reading a dead process's state for the four seconds of the first
           wait */
        if (g_isolated_fd >= 0)
            close(g_isolated_fd);
        (void) prctl(PR_SET_PDEATHSIG, SIGKILL); /* best effort: a sandbox may refuse it */
        if (getppid() != parent)
            _exit(1);
        if (collect) { /* the wait's start, told by the pass: asked for four seconds at most, as the state below */
            char c;
            close(go[1]);
            (void) fcntl(go[0], F_SETFL, O_NONBLOCK);
            for (i = 0; i < 4000 && read(go[0], &c, 1) != 1; ++i) {
                msleep(1);
                if (getppid() != parent)
                    _exit(1);
            }
        }
        for (i = 0; i < 4000 && state_of(proc_fd) != 'S'; ++i) {
            msleep(1);
            if (getppid() != parent)
                _exit(1);
        }
        msleep(20); /* well inside the wait */
        if (write(fds[1], "x", 1) != 1)
            _exit(1);
        for (;;) { /* killed after the pass, or gone once its parent is */
            if (getppid() != parent)
                _exit(0);
            msleep(20);
        }
    }
    if (pid < 0) {
        close(proc_fd);
        ev_io_stop(l, &w);
        ev_loop_destroy(l);
        close(fds[0]);
        close(fds[1]);
        if (collect) {
            close(go[0]);
            close(go[1]);
        }
        return -1;
    }
    if (collect) { /* the reading end is the child's; the release callback writes the other as the wait begins */
        close(go[0]);
        lb_go_fd = go[1];
    }
    lb_fired = 0;
    began = ev_time();
    ev_now_update(l);
    ev_timer_init(&t, lb_timer_cb, 0.3, 0.); ev_timer_start(l, &t);
    aio_ring_ends(l, &head0, &tail0);
    if (head0 != tail0)
        witnessed = 0;
    ev_run(l, EVRUN_ONCE);
    *took = ev_time() - began;
    lb_go_fd = -1;
    if (collect)
        close(go[1]);
    aio_ring_ends(l, &head1, &tail1);
    if (head1 == head0) /* nothing consumed in the pass: the write did not land in it */
        witnessed = 0;
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    close(proc_fd);
    ev_timer_stop(l, &t);
    ev_io_stop(l, &w);
    ev_loop_destroy(l);
    close(fds[0]);
    close(fds[1]);
    return witnessed;
}
static int linuxaio_stale_wake(double *took) { return linuxaio_stale_wake_on(took, 0); }
static int linuxaio_stale_wake_collect(double *took) { return linuxaio_stale_wake_on(took, 1); }

/* a pseudo-terminal pair, the slave not ready (nothing written): 0, or -1 when the host has none */
static int open_pty(int *master, int *slave) {
    const char *name;
    *master = posix_openpt(O_RDWR | O_NOCTTY);
    if (*master < 0 || grantpt(*master) != 0 || unlockpt(*master) != 0 || !(name = ptsname(*master))
        || (*slave = open(name, O_RDWR | O_NOCTTY)) < 0) {
        if (*master >= 0)
            close(*master);
        return -1;
    }
    return 0;
}

/* Linux aio, the EINVAL fallback: a pseudo-terminal's poll registers
   two wait queues, which linux aio refuses (EINVAL) while the terminal is not ready -- this one never is --, and the
   backend hands the descriptor to its epoll (aio_reqprio -1). Served: a line written to the master reaches the watcher
   through that epoll in one pass. Refused (epoll_ctl answering ENOSPC): killed inside the poll, after the wait was
   sized, and the pass tells its EV_ERROR without waiting the 0.5 s timer, in every build -- epoll asked once is the
   evidence (the backend marks the descriptor handed even then, and the next change undoes that with a removal that
   finds nothing). Started again (restart) by its callback, as it is: the next pass asks epoll again, refused, killed
   and told again -- *took is then that pass's length. Returns -1 with no linux aio loop, -2 with no pseudo-terminal,
   -4 when the master of one opened refused the line written to it; ctl_calls is how often epoll_ctl was asked to add
   the slave. */
static int  lf_told, lf_events, lf_restart;
static void lf_io_cb(struct ev_loop *l, ev_io *w, int r) {
    ++lf_told;
    lf_events |= r;
    if ((r & EV_ERROR) && lf_restart) {
        lf_restart = 0;
        ev_io_start(l, w); /* started again as it is: no ev_io_set */
    }
}
static int linuxaio_fallback(int refuse, int restart, double *took, int *handed_to_epoll) {
    struct ev_loop *l = loop_on(EVBACKEND_LINUXAIO);
    int             master, slave;
    ev_io           w;
    ev_timer        t;
    ev_tstamp       began;
    if (!l)
        return -1;
    if (open_pty(&master, &slave) != 0) {
        ev_loop_destroy(l);
        return -2;
    }
    lf_told = lf_events = 0;
    lf_restart     = restart;
    ctl_calls      = 0;
    ctl_watched_fd = slave;
    ctl_refuse_fd  = refuse ? slave : -1;
    ev_io_init(&w, lf_io_cb, slave, EV_READ); ev_io_start(l, &w);
    if (!refuse) {
        ev_run(l, EVRUN_NOWAIT); /* submitted: aio refuses it, the fallback hands it to epoll */
        *handed_to_epoll = l->linuxaio_iocbps[slave]->io.aio_reqprio < 0;
        if (write(master, "x\n", 2) != 2) { /* a line: the slave is readable in canonical mode */
            ctl_refuse_fd = ctl_watched_fd = -1;
            ev_io_stop(l, &w);
            ev_loop_destroy(l);
            close(slave);
            close(master);
            return -4;
        }
    }
    began = ev_time();
    ev_now_update(l);
    ev_timer_init(&t, rk_timer_cb, 0.5, 0.); ev_timer_start(l, &t);
    ev_run(l, EVRUN_ONCE); /* refused: submitted in this pass, after its wait was sized, and killed there */
    *took = ev_time() - began;
    if (restart) { /* started again by its callback: asked again in the next pass */
        began = ev_time();
        ev_now_update(l);
        ev_timer_stop(l, &t);
        ev_timer_set(&t, 0.5, 0.);
        ev_timer_start(l, &t);
        ev_run(l, EVRUN_ONCE);
        *took = ev_time() - began;
    }
    ctl_refuse_fd = ctl_watched_fd = -1;
    ev_io_stop(l, &w);
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
    close(slave);
    close(master);
    return 1;
}

/* Linux aio, the embedded epoll set's poll: a pseudo-terminal aio refuses is watched in the set, and the
   set through its own descriptor's poll. Its watcher is told a line, the line is read, and a non-blocking pass submits
   the set's poll again, the terminal not ready. Three modes.
   ES_AT_START: a second line makes the terminal ready, the set's poll completes -- seen in the ring, white-box --, and
   the watcher is stopped: its reify takes the terminal out of the set. The blocking pass after it finds that completion
   as it begins, and the set's drain feeds nobody: the pass must wait its 0.1 s timer (it ended at once, with nothing to
   invoke).
   ES_RESUBMIT: the same, a second terminal watched in the set and made ready -- a line written to its master by the
   epoll_wait wrapper -- as that drain returns with nothing: the set's poll, one-shot and spent, must be submitted again
   before the wait goes on, and it ends the pass at once, that line told (blind to the set until the next pass, the
   pass waited its 0.5 s timer out).
   ES_MID_WAIT: the watcher stopped, its removal from the set refused once (the epoll_ctl wrapper): the set keeps a
   terminal no watcher wants, as it does a completion posted late, and the line that makes it ready is written by the
   loop's release callback as the wait begins -- the set's poll completes in the wait, its drain feeds nobody, and the
   pass must wait on to its 0.1 s timer.
   Returns -1 with no linux aio loop, -2 with no pseudo-terminal, -4 when a master refused a line, -5 when the first
   terminal was not handed to the set, or not told, or its removal not refused, 0 when the set's completion never
   reached the ring within 2 s (no witness), 1 otherwise; *took is the blocking pass, es_told what each watcher was
   told. */
enum { ES_AT_START, ES_RESUBMIT, ES_MID_WAIT };
static int  es_told[2];
static int  es_line_fd = -1; /* ES_MID_WAIT: where the loop's release callback writes a line, once */
static void es_io_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) r; ++es_told[w->data != 0]; }
static void es_on_release(struct ev_loop *l) {
    (void) l;
    if (es_line_fd >= 0) {
        int const master = es_line_fd;
        es_line_fd       = -1;
        if (write(master, "w\n", 2) != 2)
            es_line_fd = -2;
    }
}
static int linuxaio_epoll_set_stale(int mode, double *took) {
    struct ev_loop *l = loop_on(EVBACKEND_LINUXAIO);
    int             master, slave, master2 = -1, slave2 = -1, i, r = 1;
    int const       second = mode == ES_RESUBMIT;
    unsigned        head = 0, tail = 0;
    char            line[16];
    ev_io           w, w2;
    ev_timer        t;
    ev_tstamp       began;
    if (!l)
        return -1;
    if (open_pty(&master, &slave) != 0) {
        ev_loop_destroy(l);
        return -2;
    }
    if (second && open_pty(&master2, &slave2) != 0) {
        close(slave);
        close(master);
        ev_loop_destroy(l);
        return -2;
    }
    es_told[0] = es_told[1] = 0;
    ev_io_init(&w, es_io_cb, slave, EV_READ); w.data = 0; ev_io_start(l, &w);
    if (second) { ev_io_init(&w2, es_io_cb, slave2, EV_READ); w2.data = &w2; ev_io_start(l, &w2); }
    ev_run(l, EVRUN_NOWAIT); /* submitted: aio refuses them, not ready, and the fallback hands them to the set */
    if (l->linuxaio_iocbps[slave]->io.aio_reqprio >= 0 || (second && l->linuxaio_iocbps[slave2]->io.aio_reqprio >= 0))
        r = -5;
    else if (write(master, "x\n", 2) != 2)
        r = -4;
    for (i = 0; r == 1 && i < 2000 && es_told[0] == 0; ++i) { /* told through the set: its poll's completion, drained */
        ev_run(l, EVRUN_NOWAIT);
        msleep(1);
    }
    if (r == 1 && (es_told[0] != 1 || read(slave, line, sizeof line) <= 0))
        r = -5; /* not told, or its line not read: the terminal stays ready */
    if (r == 1) {
        ev_run(l, EVRUN_NOWAIT); /* the set's poll submitted again, nothing ready in the set */
        if (mode != ES_MID_WAIT && write(master, "y\n", 2) != 2)
            r = -4;
    }
    for (i = 0; r == 1 && mode != ES_MID_WAIT && i < 2000; ++i) { /* the set's poll completes: waited for in the ring */
        aio_ring_ends(l, &head, &tail);
        if (head != tail)
            break;
        msleep(1);
    }
    if (r == 1 && mode != ES_MID_WAIT && head == tail)
        r = 0;
    if (r == 1) {
        if (mode == ES_MID_WAIT)
            ctl_refuse_del_fd = slave;
        ev_io_stop(l, &w); /* its reify, at the next pass, takes the terminal out of the set */
        if (second)
            ew_write_fd = master2;
        if (mode == ES_MID_WAIT) {
            es_line_fd = master;
            ev_set_loop_release_cb(l, es_on_release, 0);
        }
        lb_fired = 0;
        began    = ev_time();
        ev_now_update(l);
        ev_timer_init(&t, lb_timer_cb, second ? 0.5 : 0.1, 0.); ev_timer_start(l, &t);
        wait_for(&t);
        ev_run(l, EVRUN_ONCE);
        *took = ev_time() - began;
        ev_set_loop_release_cb(l, 0, 0);
        if (ew_write_fd == -2 || es_line_fd == -2)
            r = -4;
        else if (mode == ES_MID_WAIT && (ctl_refuse_del_fd != -2 || es_line_fd != -1))
            r = -5; /* its removal was not refused, or no line was written as the wait began */
        ev_timer_stop(l, &t);
    }
    ew_write_fd = es_line_fd = ctl_refuse_del_fd = -1;
    if (ev_is_active(&w))
        ev_io_stop(l, &w);
    if (second)
        ev_io_stop(l, &w2);
    ev_loop_destroy(l);
    close(slave);
    close(master);
    if (second) {
        close(slave2);
        close(master2);
    }
    return r;
}

/* Linux aio, the two terms linuxaio_epoll_tells() rests on. It clears the set's watcher, drains the set,
   and when that drain feeds nothing it submits the set's poll again and the pass waits on: right only when the one
   completion that told IS the set's poll -- exactly one told (`told == 1` as the pass begins, `got == 1` in the wait),
   and the set's watcher was not pending before this parse (`epoll_check`). Three modes, each a blocking pass with a 1 s
   timer, a pipe watched beside a terminal in the set (the terminal told once through the set, its line read, the set's
   poll submitted again first):
   EC_RING: the pipe's byte and the terminal's line both written, both completions waited for in the ring, the line read
   -- the set's drain will feed nothing --, then the pass: it finds the two as it begins, the pipe's tells, and the pass
   ends at once (counting more than one as the set's poll, it waited its 1 s out, the pipe's event pending).
   EC_WAIT: the same written by the loop's release callback as the wait begins, which waits for both completions in the
   ring and reads the line before the wait is made: io_getevents returns one, the ring the other -- two in that wait;
   what making that witness took is taken out of the pass's time, and one that took half a second or more is none.
   EC_PENDING: the set's watcher left pending into the pass -- a no-op invoke-pending callback (libev's pattern for
   pending events handed to another thread), the terminal's line seen in the ring and one non-blocking pass that parses
   it --, the line read, the set's poll submitted again by the pass's reify; the pipe's byte alone in the ring as the
   pass begins: it tells, and the pass ends at once (taking it for the set's poll, the pass drained an empty set,
   submitted the in-flight poll a second time and waited its 1 s out).
   Returns -1 with no linux aio loop, -2 with no pseudo-terminal or pipe, -4 when a write was refused, -5 when the
   terminal was not handed to the set or not told through it, its line not read, or the set's watcher not left pending
   (EC_PENDING), 0 when the completions never reached the ring within 2 s (no witness), 1 otherwise; *took is the
   blocking pass (EC_WAIT: less its witness), ec_pipe_told what the pipe's watcher was told (EC_PENDING: once the
   pending events are invoked). */
enum { EC_RING, EC_WAIT, EC_PENDING };
static int ec_pipe_told, ec_term_told;
static int ec_wait_pipe = -1, ec_wait_master = -1, ec_wait_slave = -1, ec_wait_said; /* EC_WAIT, armed once */
static ev_tstamp ec_wait_spent; /* EC_WAIT: what making the witness took, inside the pass -- taken out of it */
static void ec_io_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) r; ++*(w->data ? &ec_pipe_told : &ec_term_told); }
static void ec_hold_pending(struct ev_loop *l) { (void) l; }
/* completions in a linux aio loop's ring, read or not */
static unsigned aio_ring_count(struct ev_loop *l) {
    struct aio_ring *ring = (struct aio_ring *) l->linuxaio_ctx;
    unsigned const   head = *(volatile unsigned *) &ring->head, tail = *(volatile unsigned *) &ring->tail;
    return tail >= head ? tail - head : ring->nr - head + tail;
}
static int ec_ring_holds(struct ev_loop *l, unsigned n) {
    int i;
    for (i = 0; i < 2000 && aio_ring_count(l) < n; ++i)
        msleep(1);
    return aio_ring_count(l) >= n;
}
static void ec_on_release(struct ev_loop *l) {
    char            line[16];
    ev_tstamp const began = ev_time();
    if (ec_wait_master < 0)
        return;
    if (write(ec_wait_pipe, "p", 1) != 1 || write(ec_wait_master, "w\n", 2) != 2)
        ec_wait_said = -4;
    else if (!ec_ring_holds(l, 2))
        ec_wait_said = 0;
    else
        ec_wait_said = read(ec_wait_slave, line, sizeof line) > 0 ? 1 : -5;
    ec_wait_master = -1;
    /* the witness is made inside the pass, as its wait begins: what that took is the host's (a terminal's line
       delivered late, a sanitizer), never the pass's -- taken out of the pass's time by the leg; and one
       that took half the 1 s timer's or more is no witness, made again: the timer would be judged against a wait that
       no longer bounds it */
    ec_wait_spent = ev_time() - began;
    if (ec_wait_said == 1 && ec_wait_spent >= 0.5)
        ec_wait_said = 0;
}
static int linuxaio_epoll_set_count(int mode, double *took) {
    struct ev_loop *l = loop_on(EVBACKEND_LINUXAIO);
    int             master, slave, fds[2], i, r = 1;
    char            line[16];
    ev_io           w, p;
    ev_timer        t;
    ev_tstamp       began;
    if (!l)
        return -1;
    if (open_pty(&master, &slave) != 0) {
        ev_loop_destroy(l);
        return -2;
    }
    if (pipe(fds) != 0) {
        close(slave);
        close(master);
        ev_loop_destroy(l);
        return -2;
    }
    (void) fcntl(slave, F_SETFL, fcntl(slave, F_GETFL) | O_NONBLOCK); /* a read that finds no line says so */
    ec_pipe_told = ec_term_told = 0;
    ev_io_init(&w, ec_io_cb, slave, EV_READ); w.data = 0; ev_io_start(l, &w);
    ev_io_init(&p, ec_io_cb, fds[0], EV_READ); p.data = &p; ev_io_start(l, &p);
    ev_run(l, EVRUN_NOWAIT); /* submitted: the terminal refused by aio and handed to the set, the pipe's poll in flight */
    if (l->linuxaio_iocbps[slave]->io.aio_reqprio >= 0)
        r = -5;
    else if (write(master, "x\n", 2) != 2)
        r = -4;
    if (r == 1 && mode == EC_PENDING) {
        /* the set's poll completes for the line; one non-blocking pass parses it, its invocation held: still pending */
        if (!ec_ring_holds(l, 1))
            r = 0;
        else {
            ev_set_invoke_pending_cb(l, ec_hold_pending);
            ev_run(l, EVRUN_NOWAIT);
            if (!ev_is_pending(&l->linuxaio_epoll_w) || read(slave, line, sizeof line) <= 0)
                r = -5;
        }
    } else {
        for (i = 0; r == 1 && i < 2000 && ec_term_told == 0; ++i) { /* told through the set: its poll's completion */
            ev_run(l, EVRUN_NOWAIT);
            msleep(1);
        }
        if (r == 1 && (ec_term_told != 1 || read(slave, line, sizeof line) <= 0))
            r = -5;
        if (r == 1)
            ev_run(l, EVRUN_NOWAIT); /* the set's poll submitted again, nothing ready in the set */
    }
    if (r == 1 && mode == EC_RING) {
        if (write(fds[1], "p", 1) != 1 || write(master, "y\n", 2) != 2)
            r = -4;
        else if (!ec_ring_holds(l, 2))
            r = 0;
        else if (read(slave, line, sizeof line) <= 0)
            r = -5;
    } else if (r == 1 && mode == EC_PENDING) {
        if (write(fds[1], "p", 1) != 1)
            r = -4;
        else if (!ec_ring_holds(l, 1))
            r = 0;
    } else if (r == 1) {
        ec_wait_pipe   = fds[1];
        ec_wait_slave  = slave;
        ec_wait_said   = -6;
        ec_wait_spent  = 0.;
        ec_wait_master = master;
        ev_set_loop_release_cb(l, ec_on_release, 0);
    }
    if (r == 1) {
        lb_fired = 0;
        began    = ev_time();
        ev_now_update(l);
        ev_timer_init(&t, lb_timer_cb, 1., 0.); ev_timer_start(l, &t);
        ev_run(l, EVRUN_ONCE);
        *took = ev_time() - began - (mode == EC_WAIT ? ec_wait_spent : 0.); /* the pass alone */
        ev_set_loop_release_cb(l, 0, 0);
        if (mode == EC_WAIT && ec_wait_said != 1)
            r = ec_wait_said == -6 ? -5 : ec_wait_said; /* the callback never ran, or could not make its witness */
        if (mode == EC_PENDING) {
            ev_set_invoke_pending_cb(l, ev_invoke_pending);
            ev_invoke_pending(l); /* what the pass left pending: the pipe's watcher among it */
        }
        ev_timer_stop(l, &t);
    }
    ec_wait_master = -1;
    ev_set_loop_release_cb(l, 0, 0);
    ev_set_invoke_pending_cb(l, ev_invoke_pending);
    ev_io_stop(l, &w);
    ev_io_stop(l, &p);
    ev_loop_destroy(l);
    close(slave);
    close(master);
    close(fds[0]);
    close(fds[1]);
    return r;
}
#endif

/* epoll, a watcher started while the wait runs -- as another thread starts one under EV_RELEASE_CB; here from the
   loop's release callback. The pipe it watches holds a byte, and a watcher stopped on it before left it
   in the kernel's set, its removal deferred: its stale event comes with the descriptor's old mask, empty -- the start
   is the next reify's to make --, and the backend answers it with the removal, the kernel's mask left empty, and waits
   on, to its 0.1 s timer (upstream's pass ended at that event, by accident). The next pass's reify then ADDs the
   descriptor, and the started watcher is told. Returns -1 with no epoll loop or no pipe; *took is the pass, *emask the
   descriptor's kernel mask after it, *removed whether its last epoll_ctl was a removal that succeeded, *added whether
   the next pass's was an ADD that did, *told what the two watchers were told. */
static int    rs_told;
static ev_io *rs_start; /* started by the release callback, once */
static void   rs_io_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) w; (void) r; ++rs_told; }
static void   rs_on_release(struct ev_loop *l) {
    if (rs_start) {
        ev_io_start(l, rs_start);
        rs_start = 0;
    }
}
static int started_while_waiting(double *took, int *emask, int *removed, int *added, int *told) {
    struct ev_loop *l = loop_on(EVBACKEND_EPOLL);
    int             fds[2];
    ev_io           old, started;
    ev_timer        t;
    ev_tstamp       began;
    if (!l)
        return -1;
    if (pipe(fds) != 0) {
        ev_loop_destroy(l);
        return -1;
    }
    if (write(fds[1], "x", 1) != 1) {
        ev_loop_destroy(l);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    rs_told = 0;
    ev_io_init(&old, rs_io_cb, fds[0], EV_READ); ev_io_start(l, &old);
    ev_run(l, EVRUN_NOWAIT); /* told: the byte stays, the pipe readable */
    ev_io_stop(l, &old);     /* its removal deferred: the descriptor stays in the kernel's set */
    ev_io_init(&started, rs_io_cb, fds[0], EV_READ);
    rs_start       = &started;
    ctl_watched_fd = fds[0];
    ctl_last_op    = -1;
    ev_set_loop_release_cb(l, rs_on_release, 0);
    began = ev_time();
    ev_now_update(l);
    ev_timer_init(&t, rk_timer_cb, 0.1, 0.); ev_timer_start(l, &t);
    wait_for(&t);
    ev_run(l, EVRUN_ONCE);
    *took = ev_time() - began;
    ev_set_loop_release_cb(l, 0, 0);
    *emask      = l->anfds[fds[0]].emask;
    *removed    = ctl_last_op == EPOLL_CTL_DEL && ctl_last_rc == 0;
    ctl_last_op = -1;
    ev_run(l, EVRUN_NOWAIT); /* the reify of the start */
    *added         = ctl_last_op == EPOLL_CTL_ADD && ctl_last_rc == 0;
    *told          = rs_told;
    ctl_watched_fd = -1;
    rs_start       = 0;
    if (ev_is_active(&started))
        ev_io_stop(l, &started);
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
    close(fds[0]);
    close(fds[1]);
    return 1;
}

/* The host probes ask the kernel directly, never through the loop's own calls -- a defect there would make probe and
   loop agree, and read as the host's. */

#if EV_USE_LINUXAIO || EV_USE_IOURING
/* the running kernel's version from uname(2), major << 16 | minor << 8 (as ev_linux_version spells it), or 0 */
static unsigned kernel_version(void) {
    struct utsname u;
    unsigned       major = 0, minor = 0;
    if (uname(&u) != 0 || sscanf(u.release, "%u.%u", &major, &minor) != 2)
        return 0;
    return major << 16 | minor << 8;
}
#endif

/* whether this build keeps linux aio and the kernel offers it to a loop -- 4.19 or later (its poll, and epoll within
   it) and an io_setup granted for the fifteen events a new loop asks (linuxaio_nr_events at its first iteration) --:
   there a linux aio loop must come up (one event asked, a loop refused its fifteen read
   as a defect) */
static int aio_offered(void) {
#if EV_USE_LINUXAIO
    aio_context_t ctx = 0;
    if (kernel_version() < 0x041300 || syscall(SYS_io_setup, 15, &ctx) != 0)
        return 0;
    syscall(SYS_io_destroy, ctx);
    return 1;
#else
    return 0;
#endif
}

/* The timerfd and inotify groups make their loops with ev_loop_new(EVFLAG_AUTO), which honours LIBEV_FLAGS -- the
   variation a run of the suite may use. What the environment asks of those loops is read here as ev.c reads it, never from a
   loop, whose defect would then read as the user's choice: EVFLAG_NOTIMERFD and
   EVFLAG_NOINOTIFY decline the fd, named; a backend this host cannot give makes no loop at all (the
   groups crashed on the NULL loop). */
static unsigned env_flags(void) {
    const char *s = enable_secure() ? 0 : getenv("LIBEV_FLAGS");
    return s ? (unsigned) atoi(s) : 0U;
}
static int env_loop_comes_up(void) {
    struct ev_loop *l  = ev_loop_new(EVFLAG_AUTO);
    int             up = l != 0;
    if (l)
        ev_loop_destroy(l);
    return up;
}
static int noenv_loop_comes_up(void) {
    struct ev_loop *l  = ev_loop_new(EVFLAG_AUTO | EVFLAG_NOENV);
    int             up = l != 0;
    if (l)
        ev_loop_destroy(l);
    return up;
}

/* whether the host makes a timerfd, where this build keeps the loop's */
static int host_makes_timerfd(void) {
#if EV_USE_TIMERFD
    int fd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
#else
    return 0;
#endif
}

/* whether the host makes an inotify fd, where this build keeps the loop's */
static int host_makes_inotify(void) {
#if EV_USE_INOTIFY && EV_STAT_ENABLE
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
#else
    return 0;
#endif
}

#if EV_USE_LINUXAIO
#include <sys/socket.h>
/* Linux aio, a request queued by a pass that makes no poll (EVRUN_NOPOLL; Huly QB-1284). linuxaio_poll() alone submits
   the queue, so what that pass reified is still queued when the program stops, closes, changes or opens again behind
   it. Two descriptors queued so, a quiet pipe watched beside them (a non-blocking pass over no descriptor polls
   nothing), then:
   AQ_CLOSED: the first is stopped and its stop reified, the second then stopped, both closed, and a pass polls: nothing
   was left to submit for them, where io_submit refused the closed number and the loop's assertion ended the process;
   AQ_LET_GO: stopped, a pass polls, then closed: the peer sees the end of the stream, where a poll for no event held
   the file open;
   AQ_CHANGED: the first asks for writing instead, and is told; the second is started again as it was, a pass polls,
   it is stopped and closed: the peer sees the end, where the second of two polls in flight held the file open;
   AQ_REUSED: both closed and their numbers given to new pairs, the first's stop reified before: the first's byte is
   told once; the second is stopped and closed, and its peer sees the end.
   Returns 1 when it held, 2 when the two were not queued as the case begins (no witness), 3 when a request of theirs
   was left in the queue or was there twice, 4 when a peer did not see the end within 2 s, 5 when a watcher was not told
   what it asked for, once; -1 with no linux aio loop, pipe or socket. Each in a process of its own. */
enum { AQ_CLOSED, AQ_LET_GO, AQ_CHANGED, AQ_REUSED, AQ_MODES };
static int  aq_mode, aq_told, aq_events;
static void aq_cb(struct ev_loop *l, ev_io *w, int r) {
    char c;
    ++aq_told;
    aq_events |= r;
    if (r & EV_READ && read(w->fd, &c, 1) != 1)
        aq_told += 100; /* told with nothing to read */
    if (r & EV_WRITE)
        ev_io_stop(l, w);
}
static int aq_sees_end(int peer) {
    struct pollfd p = {peer, POLLIN, 0};
    char          c;
    return poll(&p, 1, 2000) == 1 && read(peer, &c, 1) == 0;
}
/* the pair closed, and a new one made whose first end has the same number */
static int aq_reuse(int *pair) {
    int const number = pair[0];
    int       fresh[2];
    close(pair[0]);
    close(pair[1]);
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, fresh) != 0)
        return 0;
    if (fresh[1] == number) { /* its ends are alike: the one with the number is watched */
        pair[0] = fresh[1];
        pair[1] = fresh[0];
        return 1;
    }
    if (fresh[0] != number) {
        if (dup2(fresh[0], number) != number)
            return 0;
        close(fresh[0]);
    }
    pair[0] = number;
    pair[1] = fresh[1];
    return 1;
}
static int queue_unpolled_on(struct ev_loop *l) {
    static ev_io q, wa, wb; /* active as the loop is destroyed, which takes them out */
    int          quiet[2], a[2], b[2], queued, i;
    if (pipe(quiet) != 0 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, a) != 0 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, b) != 0)
        return -1; /* the process ends, and its descriptors with it */
    ev_io_init(&q, lb_io_cb, quiet[0], EV_READ); ev_io_start(l, &q);
    ev_run(l, EVRUN_NOWAIT);
    ev_io_init(&wa, aq_cb, a[0], EV_READ); ev_io_start(l, &wa);
    ev_io_init(&wb, aq_cb, b[0], EV_READ); ev_io_start(l, &wb);
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    if (l->linuxaio_submitcnt != 2)
        return 2;
    aq_told = aq_events = 0;
    if (aq_mode == AQ_CLOSED) {
        ev_io_stop(l, &wa);
        ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL); /* the second's request takes the first's place in the queue */
        ev_io_stop(l, &wb);
        ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
        queued = l->linuxaio_submitcnt;
        close(a[0]);
        close(b[0]);
        ev_run(l, EVRUN_NOWAIT);
        return queued == 0 ? 1 : 3;
    }
    if (aq_mode == AQ_LET_GO) {
        ev_io_stop(l, &wa);
        ev_io_stop(l, &wb);
        ev_run(l, EVRUN_NOWAIT);
        close(a[0]);
        close(b[0]);
        return aq_sees_end(a[1]) && aq_sees_end(b[1]) ? 1 : 4;
    }
    ev_io_stop(l, &wa);
    ev_io_stop(l, &wb);
    if (aq_mode == AQ_CHANGED)
        ev_io_set(&wa, a[0], EV_WRITE);
    else {
        ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL); /* both stops reified; the first's number started again after it */
        ev_io_set(&wb, b[0], EV_READ);
        ev_io_start(l, &wb);
        ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL); /* the second queued again, then stopped with no pass before it closes */
        ev_io_stop(l, &wb);
        if (!aq_reuse(a) || !aq_reuse(b))
            return -1;
        ev_io_set(&wa, a[0], EV_READ);
    }
    ev_io_set(&wb, b[0], EV_READ);
    ev_io_start(l, &wa);
    ev_io_start(l, &wb);
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    queued = l->linuxaio_submitcnt;
    ev_run(l, EVRUN_NOWAIT);
    if (aq_mode == AQ_REUSED && write(a[1], "x", 1) != 1)
        return -1;
    for (i = 0; i < 2000 && !aq_told; ++i) {
        ev_run(l, EVRUN_NOWAIT);
        if (!aq_told)
            msleep(1);
    }
    for (i = 0; i < 20; ++i)
        ev_run(l, EVRUN_NOWAIT); /* and not told again */
    ev_io_stop(l, &wb);
    ev_run(l, EVRUN_NOWAIT);
    close(b[0]);
    if (!aq_sees_end(b[1]))
        return 4;
    if (aq_told != 1 || aq_events != (aq_mode == AQ_CHANGED ? EV_WRITE : EV_READ))
        return 5;
    return queued == 2 ? 1 : 3;
}
static int linuxaio_queue_unpolled(double *took) {
    struct ev_loop *l = loop_on(EVBACKEND_LINUXAIO);
    int const       r = l ? queue_unpolled_on(l) : -1;
    (void) took;
    if (l)
        ev_loop_destroy(l); /* the process leaves by exit(): a leak checker would name the loop */
    return r;
}

#ifndef ev_syscall
/* The key a request is queued under is its place there, and io_cancel takes a request whose key is the kernel's 0
   alone. Three pipes' requests queued, the first taken out by a stop and queued again; then submitted one at a time,
   the second refused once with ak_error: EINVAL (its descriptor handed to epoll), EAGAIN (a new context, every request
   armed again) or EBADF (its watcher killed). The three stopped after it: one cancel for each request the kernel took
   and still holds, none for another. Started again, each is told its byte, once. The keys are read after every step.
   Returns 1 when it held, 2 when the queue or the refusal was not what the case needs (no witness), 3 when a key was
   wrong in the queue, 4 when one was wrong after the refusal, 5 when a cancel was asked under a key, or for a request
   the kernel does not hold, or was not asked, 6 when a pipe was not told once; -1 with no linux aio loop or pipe. */
static int  ak_error, ak_told[3];
static void ak_cb(struct ev_loop *l, ev_io *w, int r) {
    char c;
    (void) l;
    if (!(r & EV_ERROR) && read(w->fd, &c, 1) == 1)
        ++ak_told[(int) (intptr_t) w->data];
}
/* whether every queued request has its place for key, and every other one 0 */
static int ak_hold(struct ev_loop *l) {
    int i, keyed = 0;
    for (i = 0; i < l->linuxaio_iocbpmax; ++i)
        keyed += l->linuxaio_iocbps[i]->io.aio_key != 0;
    for (i = 0; i < l->linuxaio_submitcnt; ++i)
        if (l->linuxaio_submits[i]->aio_key != (unsigned) i + 1U)
            return 0;
    return keyed == l->linuxaio_submitcnt;
}
static int queue_keys_on(struct ev_loop *l) {
    static ev_io q, w[3]; /* active as the loop is destroyed, which takes them out */
    int          quiet[2], p[3][2], i;
    if (pipe(quiet) != 0 || pipe(p[0]) != 0 || pipe(p[1]) != 0 || pipe(p[2]) != 0)
        return -1; /* the process ends, and its descriptors with it */
    ev_io_init(&q, lb_io_cb, quiet[0], EV_READ); ev_io_start(l, &q);
    ev_run(l, EVRUN_NOWAIT);
    for (i = 0; i < 3; ++i) {
        ev_io_init(&w[i], ak_cb, p[i][0], EV_READ);
        w[i].data = (void *) (intptr_t) i;
        ev_io_start(l, &w[i]);
    }
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    if (l->linuxaio_submitcnt != 3)
        return 2;
    if (!ak_hold(l))
        return 3;
    ev_io_stop(l, &w[0]);
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    if (l->linuxaio_submitcnt != 2 || !ak_hold(l))
        return 3;
    ev_io_start(l, &w[0]);
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    if (l->linuxaio_submitcnt != 3 || !ak_hold(l))
        return 3;
    aio_cancels = aio_cancels_keyed = 0;
    aio_takes = 1;
    lf_set(LF_AIO_SUBMIT, ak_error, 1, 1);
    ev_run(l, EVRUN_NOWAIT);
    aio_takes = 0;
    if (lf_given[LF_AIO_SUBMIT] != 1)
        return 2;
    if (!ak_hold(l))
        return 4;
    for (i = 0; i < 3; ++i)
        ev_io_stop(l, &w[i]);
    ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
    if (!ak_hold(l))
        return 4;
    if (aio_cancels != (ak_error == EAGAIN ? 0 : 2) || aio_cancels_keyed)
        return 5;
    for (i = 0; i < 3; ++i)
        ev_io_start(l, &w[i]);
    ev_run(l, EVRUN_NOWAIT);
    for (i = 0; i < 3; ++i)
        if (write(p[i][1], "x", 1) != 1)
            return -1;
    for (i = 0; i < 2000 && ak_told[0] + ak_told[1] + ak_told[2] < 3; ++i) {
        ev_run(l, EVRUN_NOWAIT);
        msleep(1);
    }
    ev_run(l, EVRUN_NOWAIT);
    return !ak_hold(l) ? 4 : ak_told[0] == 1 && ak_told[1] == 1 && ak_told[2] == 1 ? 1 : 6;
}
static int linuxaio_queue_keys(double *took) {
    struct ev_loop *l = loop_on(EVBACKEND_LINUXAIO);
    int const       r = l ? queue_keys_on(l) : -1;
    (void) took;
    if (l)
        ev_loop_destroy(l);
    return r;
}
#endif
#endif

#if !EV_USE_LINUXAIO
enum { AQ_CLOSED, AQ_LET_GO, AQ_CHANGED, AQ_REUSED, AQ_MODES };
static int aq_mode;
static int linuxaio_queue_unpolled(double *took) { (void) took; return -1; }
static int lb_fired, lf_told, lf_events;
static int linuxaio_stale_in_ring(double *took) { (void) took; return -1; }
static int linuxaio_stale_wake(double *took) { (void) took; return -1; }
static int linuxaio_stale_wake_collect(double *took) { (void) took; return -1; }
static int linuxaio_fallback(int refuse, int restart, double *took, int *handed_to_epoll) {
    (void) refuse;
    (void) restart;
    (void) took;
    (void) handed_to_epoll;
    return -1;
}
enum { ES_AT_START, ES_RESUBMIT, ES_MID_WAIT };
static int es_told[2];
static int linuxaio_epoll_set_stale(int mode, double *took) {
    (void) mode;
    (void) took;
    return -1;
}
enum { EC_RING, EC_WAIT, EC_PENDING };
static int ec_pipe_told;
static int linuxaio_epoll_set_count(int mode, double *took) {
    (void) mode;
    (void) took;
    return -1;
}
#endif

/* io_uring's ring teardown queues task work on every thread that used the ring, and it interrupts the wait that thread
   is in when it arrives, 10 to 50 ms later, if the kernel does not restart it: io_getevents and epoll_wait return
   EINTR, and the pass of every backend that returns on EINTR ends there, as libev's does (measured: 17 short passes
   of order A in 300 runs under LIBEV_FLAGS=128, each with one EINTR; none in 300 without). So by construction the
   MAIN thread never uses a ring: every check that may make one -- a loop made with EVFLAG_AUTO, an io_uring loop under
   LIBEV_FLAGS=128 -- runs on a thread of its own, joined before the next check. A wait that helper
   asserts after its rings -- the timerfd group's blocking pass -- is then an io_uring loop's, whose wait is poll(2),
   which the kernel restarts. Should the thread not be made, the checks run here, said. */
struct on_own_thread_call {
    void (*fn)(void *);
    void *arg;
};
static void *on_own_thread_main(void *p) {
    struct on_own_thread_call *c = (struct on_own_thread_call *) p;
    c->fn(c->arg);
    return NULL;
}
static void on_own_thread(void (*fn)(void *), void *arg, const char *what) {
    struct on_own_thread_call c = {fn, arg};
    pthread_t                 t;
    if (pthread_create(&t, NULL, on_own_thread_main, &c) != 0) {
        printf("  NOTE  %s: no thread of its own could be made, run on this one\n", what);
        fn(arg);
        return;
    }
    pthread_join(t, NULL);
}

/* Orders A and B assert a WAIT, and each try runs in a process of its own besides: a crash in the loop then reads as
   a FAIL, never as a skip, and a try inherits nothing of the ones before it. The process hands back what the check
   returned, the pass's length and whether its timer fired, then leaves by exit() -- its sanitizers' checks and its
   coverage run --, and the status it leaves with is read: -6 when it ended without saying (it died, or could not
   write), -8 when it said, then did not end cleanly (g_isolated_status), -7 when no pipe or no process could be made
   for it. SIGCHLD is put to its default while the child runs, so that its status can be read even
   where it was ignored at exec (its children then reaped by the kernel), and the read is made again when a signal
   interrupts it. */
struct isolated_pass {
    int    r, fired;
    double took;
};
static int g_isolated_status;
static int run_isolated(int (*check)(double *), double *took) {
    struct isolated_pass res = {-1, 0, 0.};
    int                  fds[2], status = 0;
    ssize_t              got;
    pid_t                pid;
    struct sigaction     dfl, chld;
    if (pipe(fds) != 0)
        return -7;
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(SIGCHLD, &dfl, &chld);
    pid = fork();
    if (pid == 0) {
        close(fds[0]);
        g_isolated_fd = fds[1];
        res.r         = check(&res.took);
        res.fired     = lb_fired;
        exit(write(fds[1], &res, sizeof res) == (ssize_t) sizeof res ? 0 : 1);
    }
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        sigaction(SIGCHLD, &chld, NULL);
        return -7;
    }
    do
        got = read(fds[0], &res, sizeof res);
    while (got < 0 && errno == EINTR);
    close(fds[0]);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    sigaction(SIGCHLD, &chld, NULL);
    if (got != (ssize_t) sizeof res)
        return -6;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        g_isolated_status = status;
        return -8;
    }
    *took    = res.took;
    lb_fired = res.fired;
    return res.r;
}
/* how a process run_isolated() made ended, for a FAIL line */
static const char *isolated_ending(char *buf, size_t n) {
    if (WIFSIGNALED(g_isolated_status))
        snprintf(buf, n, "killed by signal %d", WTERMSIG(g_isolated_status));
    else
        snprintf(buf, n, "exit status %d", WEXITSTATUS(g_isolated_status));
    return buf;
}

/* Order B's verdict, for its plain leg and for the one under an io collect interval: the check in a
   process of its own, five tries for a witness, its loop asked again when refused once while the kernel offers linux
   aio; a host property skips it by name, anything else that keeps the witness from being made fails. `held` is what
   the pass must do; `expected` counts the check unless the host skips it. */
static void order_b_verdict(int (*check)(double *), const char *leg, const char *held, int *expected) {
    double took = 0.;
    char   name[420], ending[64];
    int    r, tries;
    for (tries = 0, r = 0; tries < 5 && r == 0; ++tries)
        r = run_isolated(check, &took);
    if (r == -1 && aio_offered()) {
        printf("  NOTE  %s: its loop refused once, asked again\n", leg);
        for (tries = 0, r = 0; tries < 5 && r == 0; ++tries)
            r = run_isolated(check, &took);
    }
    if (r == -1 && !aio_offered())
        r = -5; /* the kernel no longer offers linux aio: a host state, asked once */
    if (r == -3 || r == -5) {
        snprintf(name, sizeof name, "%s: a stale poll completing mid-sleep", leg);
        SKIP(name, r == -3 ? "/proc/self is absent -- no /proc, or one mounted for another pid namespace: the child cannot see this process asleep in the pass"
                           : "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
        return;
    }
    *expected += 1;
    if (r > 0) {
        snprintf(name, sizeof name, "%s: %s (%.3f s, QB-1283)", leg, held, took);
        OK(took >= 0.25 && lb_fired == 1, name);
        return;
    }
    if (r == -6)
        snprintf(name, sizeof name, "%s: the process the check ran in ended without a verdict (it died, or could not write it)", leg);
    else if (r == -7)
        snprintf(name, sizeof name, "%s: no pipe or no process of its own could be made for the check", leg);
    else if (r == -8)
        snprintf(name, sizeof name, "%s: the process the check ran in gave its verdict, then did not end cleanly (%s)", leg, isolated_ending(ending, sizeof ending));
    else if (r == -2)
        snprintf(name, sizeof name, "%s: /proc is there but this process's state cannot be read from it, so the child cannot see it asleep in the pass: no witness", leg);
    else if (r < 0)
        snprintf(name, sizeof name, "%s: no linux aio loop, pipe or fork, where the kernel offers it", leg);
    else
        snprintf(name, sizeof name, "%s: in five tries the ring was never empty as the pass began with the event consumed in it: no witness", leg);
    OK(0, name);
}

/* ev.c's raw syscall wrappers -- on x86-64 with GCC or Clang an asm block -- hand the kernel every argument they are
   given: ev_syscall4 declared three (r10, the fourth, never loaded) and the asm never named r9, the sixth, as an input.
   No caller used either; the first would have handed the kernel what the register held (Huly QB-1283, found reading
   them). Each is called through the kernel twice, so that a register left holding whatever it held cannot pass by
   luck: ev_syscall4 registers a pipe with epoll_ctl -- read back through libc's epoll_wait with the
   data its event names -- and is refused EFAULT for an event at an unmapped address; ev_syscall6 waits with
   epoll_pwait and a signal mask -- the kernel's sigset size, probed through libc's syscall(): one
   event, its data -- and is refused EINVAL for one octet more. Which half holds which register, the wrapper a function
   of its own: r10 is no argument register, and a throwaway syscall() before each call leaves in it the
   address of a VALID event of other data -- unloaded, four's first half reads that data back and its second is not
   refused EFAULT; r8 and r9 hold the function's own fifth and sixth arguments when unloaded -- r9 the
   mask's address, refused as a size by six's first half; r8 the timeout, 0, a mask the kernel takes with any
   size: six's second half is not refused. The asm block is compiled only where ev.c favours size (EV_FEATURES
   without its code bit): the build linux-internals-size makes. Returns -1 with no epoll set or no pipe; *six is -2 when
   the kernel -- or a filter -- refuses every signal-mask size this check knows (a host property: that check skipped,
   named, four run all the same). */
#if EV_NEED_SYSCALL
static size_t kernel_sigset_size(int ep) {
    uint64_t           mask[2] = {0, 0};
    struct epoll_event got;
    if (syscall(SYS_epoll_pwait, ep, &got, 1, 0, mask, (size_t) 8) >= 0)
        return 8;
    if (syscall(SYS_epoll_pwait, ep, &got, 1, 0, mask, (size_t) 16) >= 0)
        return 16; /* _NSIG 128: MIPS */
    return 0;
}
/* r10 left holding the address of a valid event of other data, r8 and r9 values no check asks for: glibc's syscall()
   loads all six (getppid takes none) */
static struct epoll_event poison_event = {EPOLLIN, {.u64 = 0x5a17bad0ULL}};
static void poison_registers(void) {
    syscall(SYS_getppid, 0x5a1UL, 0x5a2UL, 0x5a3UL, (unsigned long) &poison_event, 0xdead0005UL, 0xdead0006UL);
}
static int syscall_wrappers(int *four, int *six) {
    int                ep4 = epoll_create1(EPOLL_CLOEXEC), ep6 = epoll_create1(EPOLL_CLOEXEC);
    int                fds[2] = {-1, -1}, r = -1;
    struct epoll_event ev, got;
    uint64_t           mask[2] = {0, 0}; /* no signal: room for the kernel's sigset wherever it runs */
    size_t             kss     = 0;
    *four = *six = 0;
    if (ep4 < 0 || ep6 < 0 || pipe(fds) != 0)
        goto out;
    r   = 0;
    kss = kernel_sigset_size(ep6);
    memset(&ev, 0, sizeof ev);
    ev.events   = EPOLLIN;
    ev.data.u64 = 0x5a17c0de4ULL;
    if (write(fds[1], "x", 1) != 1) {
        r = -1;
        goto out;
    }
    poison_registers();
    if (ev_syscall4(SYS_epoll_ctl, ep4, EPOLL_CTL_ADD, fds[0], &ev) == 0) {
        memset(&got, 0, sizeof got);
        if (epoll_wait(ep4, &got, 1, 0) == 1 && got.data.u64 == 0x5a17c0de4ULL) {
            poison_registers();
            errno = 0;
            *four = ev_syscall4(SYS_epoll_ctl, ep4, EPOLL_CTL_ADD, fds[1], (struct epoll_event *) 8) < 0
                    && errno == EFAULT;
        }
    }
    ev.data.u64 = 0x5a17c0de6ULL;
    if (!kss)
        *six = -2;
    else if (epoll_ctl(ep6, EPOLL_CTL_ADD, fds[0], &ev) == 0) {
        memset(&got, 0, sizeof got);
        poison_registers();
        if (ev_syscall6(SYS_epoll_pwait, ep6, &got, 1, 0, mask, kss) == 1 && got.data.u64 == 0x5a17c0de6ULL) {
            poison_registers();
            errno = 0;
            *six = ev_syscall6(SYS_epoll_pwait, ep6, &got, 1, 0, mask, kss + 1) < 0 && errno == EINVAL;
        }
    }
out:
    if (fds[0] >= 0) {
        close(fds[0]);
        close(fds[1]);
    }
    if (ep4 >= 0)
        close(ep4);
    if (ep6 >= 0)
        close(ep6);
    return r;
}
#endif

/* a fallback leg, its loop asked once more where the kernel still offers linux aio, the second ask said
   in a NOTE line */
static int fallback_leg(int refuse, int restart, double *took, int *handed, const char *leg) {
    int r = linuxaio_fallback(refuse, restart, took, handed);
    if (r == -1 && aio_offered()) {
        printf("  NOTE  linux aio, the EINVAL fallback %s: its loop refused once, asked again\n", leg);
        r = linuxaio_fallback(refuse, restart, took, handed);
    }
    return r;
}

/* epoll, a killed watcher started again: its EV_ERROR callback starts it again with ev_io_start alone --
   the same descriptor, the same events. The backend must be asked again at the next pass: still refused (ENOSPC), the
   watcher is killed and told again in that pass; no longer refused, it is watched, and a byte on the pipe reaches it.
   Until fd_kill asked for it the reify saw nothing that changed, and the watcher stayed active and silent for good.
   Returns -1 with no epoll loop or no pipe. */
static int  ra_told, ra_errors, ra_reads, ra_restart;
static void ra_io_cb(struct ev_loop *l, ev_io *w, int r) {
    ++ra_told;
    if (r & EV_ERROR) {
        ++ra_errors;
        if (ra_restart)
            ev_io_start(l, w); /* started again as it is: no ev_io_set */
    } else if (r & EV_READ)
        ++ra_reads;
}
static int restart_after_kill(int still_refused, double *took) {
    struct ev_loop *l = loop_on(EVBACKEND_EPOLL);
    int             fds[2];
    ev_io           w;
    ev_timer        t;
    ev_tstamp       began;
    if (!l)
        return -1;
    if (pipe(fds) != 0) {
        ev_loop_destroy(l);
        return -1;
    }
    ra_told = ra_errors = ra_reads = 0;
    ra_restart    = 1;
    ctl_refuse_fd = fds[0];
    ev_io_init(&w, ra_io_cb, fds[0], EV_READ); ev_io_start(l, &w);
    ev_run(l, EVRUN_NOWAIT); /* refused at the reify: killed, told, started again by its callback */
    ra_restart = 0;
    if (!still_refused) {
        ctl_refuse_fd = -1; /* the watch limit freed */
        if (write(fds[1], "x", 1) != 1) {
            ev_io_stop(l, &w);
            ev_loop_destroy(l);
            close(fds[0]);
            close(fds[1]);
            return -1;
        }
    }
    began = ev_time();
    ev_now_update(l);
    ev_timer_init(&t, rk_timer_cb, 0.5, 0.); ev_timer_start(l, &t);
    ev_run(l, EVRUN_ONCE); /* asked again */
    *took = ev_time() - began;
    ctl_refuse_fd = -1;
    ev_io_stop(l, &w);
    ev_timer_stop(l, &t);
    ev_loop_destroy(l);
    close(fds[0]);
    close(fds[1]);
    return 1;
}

/* ---- a call the loop asks once before it counts on it (Huly QB-1284) ----
   A loop asks the kernel for epoll_pwait2 once, as it comes up, and took every answer but ENOSYS for "the call is
   there": a seccomp filter older than the call answers EPERM, or the errno it was written with, the loop believed it
   had the call, and its first blocking wait failed -- which ends the process. The call serves only if it WORKED at
   that question; refused, whatever the errno, the loop waits through epoll_wait in whole milliseconds. Interrupted by
   a signal, it is asked again, sixteen times at most. A call that
   worked there and fails at a wait with an errno of its own is the error it was; refused later, it is given up then
   (the group after this one). The same rule for the realtime timerfd, which a loop counted
   on from timerfd_create on, its arming never read -- refused, the loop slept MAX_BLOCKTIME2 with nothing to wake it
   when the wall clock is set --, and for io_uring's ring, taken for a backend without asking whether the kernel keeps
   what overflows its completion queue (IORING_FEAT_NODROP: without it such a completion is dropped, and its watcher
   never told again). test-loops refuses the calls themselves, with a seccomp filter. */
static int         rq_ticks, rq_syserrs;
static const char *rq_syserr_last;
static void        rq_tick_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; ++rq_ticks; }
static void        rq_syserr_cb(const char *msg) EV_NOEXCEPT { ++rq_syserrs; rq_syserr_last = msg; }
/* blocking passes over a 20 ms timer, ten at most: whether it fired; the first `waits` of them have a wait to make */
static int rq_timer_fires(struct ev_loop *l, int waits) {
    ev_timer t;
    int      i;
    rq_ticks = 0;
    ev_now_update(l); /* armed from now, not from the loop's last pass */
    ev_timer_init(&t, rq_tick_cb, 0.02, 0.); ev_timer_start(l, &t);
    for (i = 0; i < 10 && !rq_ticks; ++i) {
        if (i < waits)
            wait_for(&t);
        ev_run(l, EVRUN_ONCE);
    }
    ev_timer_stop(l, &t);
    return rq_ticks == 1;
}
/* the timeout a blocking pass over a periodic an hour away hands its backend: the poll is not made */
static ev_tstamp rq_waittime;
static void      rq_record_poll(struct ev_loop *l, ev_tstamp t) { (void) l; rq_waittime = t; }
/* What the kernel says when asked without a loop: epoll_pwait2 on a set of its own (through the wrapper, which hands
   the kernel a call nobody asked it to refuse); a ring that keeps what overflows its completion queue, an
   io_uring_enter of nothing, a monotonic timerfd and a timerfd_settime that disarms it. */
static int host_gives_epoll_pwait2(void) {
#if EV_USE_EPOLL_PWAIT2
    struct timespec    zero = {0, 0};
    struct epoll_event e[1];
    int const          fd = epoll_create1(0), r = fd >= 0 ? epoll_pwait2(fd, e, 1, &zero, 0) : -1;
    if (fd >= 0)
        close(fd);
    return r >= 0;
#else
    return 0;
#endif
}
static int host_gives_iouring(void) {
#if EV_USE_IOURING && defined(SYS_io_uring_setup) && defined(SYS_io_uring_enter)
    unsigned          params[30]; /* struct io_uring_params: 120 octets; features is its sixth word */
    struct itimerspec its;
    int               ring, tfd, ok;
    memset(params, 0, sizeof params);
    memset(&its, 0, sizeof its);
    ring = (int) syscall(SYS_io_uring_setup, 64, params);
    if (ring < 0)
        return 0;
    tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    ok  = (params[5] & 2u /* IORING_FEAT_NODROP */) && syscall(SYS_io_uring_enter, ring, 0, 0, 0, 0, 0) == 0 && tfd >= 0
          && timerfd_settime(tfd, 0, &its, 0) == 0;
    if (tfd >= 0)
        close(tfd);
    close(ring);
    return ok;
#else
    return 0;
#endif
}
static void refused_calls_group(void *p) {
    int *const      expected = (int *) p;
    struct ev_loop *l;
    char            name[400];

#if EV_USE_EPOLL_PWAIT2
    l = host_gives_epoll_pwait2() ? loop_on(EVBACKEND_EPOLL) : 0;
    if (!host_gives_epoll_pwait2())
        SKIP("epoll_pwait2 refused at the loop's question", "the kernel has no epoll_pwait2 (Linux < 5.11), or a filter refuses it here");
    else if (!l) {
        *expected += 1;
        OK(0, "epoll_pwait2 refused at the loop's question: no epoll loop comes up, where the kernel gives epoll and the call");
    } else {
        static const struct { int error; const char *name; } errors[] = {{EPERM, "EPERM"}, {ENOSYS, "ENOSYS"}, {EACCES, "EACCES"}, {EINVAL, "EINVAL"}};
        struct waited control = {0, 0, 0}, w = {0, 0, 0};
        size_t        e;
        int           waits, fired;
        *expected += 5 + (int) (sizeof errors / sizeof errors[0]);
        while (waited_again(&control)) {
            pw_waits = 0;
            fired    = rq_timer_fires(l, 1);
            waited_ok(&control, l->epoll_have_pwait2 == 1 && l->backend_mintime == 1e-6 && fired && pw_waits >= 1,
                      "control: where the kernel gives epoll_pwait2 the loop has it, its minimum wait is a microsecond, and a blocking pass over a 20 ms timer waits through it");
        }
        /* once it worked, a wait through it that fails is an error: said, the call kept, the next wait through it */
        while (waited_again(&w)) {
            ev_set_syserr_cb(rq_syserr_cb);
            rq_syserrs = 0; rq_syserr_last = "";
            pw_wait_errno = EBADF;
            waits         = pw_waits;
            fired         = rq_timer_fires(l, 2); /* the one that fails, and the next */
            pw_wait_errno = 0; /* the plant taken back: left unmet, it would answer a wait of the next case */
            ev_set_syserr_cb(0);
            snprintf(name, sizeof name, "epoll_pwait2 worked at the loop's question and one later wait through it fails EBADF: an error as it was (ev_syserr %d time(s), \"%s\"), the loop keeps the call (%d) and waits through it again (%d more calls)",
                     rq_syserrs, rq_syserr_last, l->epoll_have_pwait2, pw_waits - waits);
            waited_ok(&w, rq_syserrs == 1 && !strcmp(rq_syserr_last, "(libev) epoll_wait") && l->epoll_have_pwait2 == 1 && pw_waits - waits >= 2 && fired, name);
        }
        ev_loop_destroy(l);
        for (e = 0; e < sizeof errors / sizeof errors[0]; ++e) {
            int asked, have = -1, ok = 0;
            ev_tstamp mintime = 0.;
            ev_set_syserr_cb(rq_syserr_cb);
            rq_syserrs   = 0;
            pw_ask_errno = errors[e].error;
            pw_asked = pw_waits = 0;
            l            = loop_on(EVBACKEND_EPOLL);
            pw_ask_errno = 0;
            asked        = pw_asked;
            if (l) {
                have    = l->epoll_have_pwait2;
                mintime = l->backend_mintime;
                ok      = rq_timer_fires(l, 0);
                ev_loop_destroy(l);
            }
            ev_set_syserr_cb(0);
            snprintf(name, sizeof name, "epoll_pwait2 refused %s at the loop's question (asked %d time(s)): the loop does not have it (%d), keeps the millisecond for its minimum wait (%g s), and a blocking pass over a 20 ms timer waits through epoll_wait (%d call(s) of epoll_pwait2, %d error(s)) and fires it (QB-1284)",
                     errors[e].name, asked, have, mintime, pw_waits, rq_syserrs);
            OK(asked == 1 && have == 0 && mintime == 1e-3 && ok && pw_waits == 0 && rq_syserrs == 0, name);
        }
        /* a signal pending at the question does not cost the loop the call; one at every call, a filter's answer, ends it */
        for (e = 0; e < 2; ++e) {
            int asked, have = -1, ok = 0;
            ev_tstamp mintime = 0.;
            pw_ask_errno = EINTR;
            pw_ask_times = e ? 1000 : 2; /* a loop that asks for ever is answered in the end: a red row, no hang */
            pw_asked = pw_waits = 0;
            l            = loop_on(EVBACKEND_EPOLL);
            pw_ask_errno = pw_ask_times = 0;
            asked        = pw_asked;
            if (l) {
                have    = l->epoll_have_pwait2;
                mintime = l->backend_mintime;
                ok      = rq_timer_fires(l, 0);
                ev_loop_destroy(l);
            }
            snprintf(name, sizeof name, e ? "epoll_pwait2 interrupted at every call of the loop's question: asked sixteen times and no more (%d), the loop does not have it (%d), and its 20 ms timer fires through epoll_wait (minimum wait %g s)"
                                          : "epoll_pwait2 interrupted twice by a signal at the loop's question: asked again (%d calls), the loop has it (%d), and its 20 ms timer fires (minimum wait %g s)",
                     asked, have, mintime);
            OK(e ? asked == 16 && have == 0 && mintime == 1e-3 && ok && pw_waits == 0 : asked == 3 && have == 1 && mintime == 1e-6 && ok, name);
        }
        /* the loop made next is asked again, and has it */
        l = loop_on(EVBACKEND_EPOLL);
        OK(l && l->epoll_have_pwait2 == 1, "the question is each loop's own: the next loop, not refused, has epoll_pwait2");
        if (l)
            ev_loop_destroy(l);
    }
#else
    SKIP("epoll_pwait2 refused at the loop's question", "epoll_pwait2 is not compiled in: this libc does not declare it (glibc < 2.35)");
#endif

    /* the realtime timerfd: a far periodic creates it; the wait a blocking pass then asks of its backend says whether
       the loop counts on it (an hour, the periodic's) or not (MAX_BLOCKTIME) */
    if ((env_flags() & EVFLAG_NOTIMERFD) || !host_makes_timerfd())
        SKIP("the realtime timerfd refused its arming", "LIBEV_FLAGS declines the timerfd, or the host makes none");
    else {
        static const struct { int error; const char *name; int kept; } answers[] = {
            {0, "is armed", 1}, {EPERM, "is refused its arming EPERM", 0}, {EINVAL, "is refused its arming EINVAL", 0},
            {ENOSYS, "is refused its arming ENOSYS", 0}, {ECANCELED, "is armed and told ECANCELED, the wall clock set since", 1}};
        size_t a;
        *expected += (int) (sizeof answers / sizeof answers[0]);
        for (a = 0; a < sizeof answers / sizeof answers[0]; ++a) {
            ev_periodic per;
            int         fd = -3, active = -1, arms = -1;
            rq_waittime = -1.;
            l           = ev_loop_new(EVBACKEND_EPOLL | EVFLAG_NOENV);
            if (l) {
                tfs_errno = answers[a].error;
                tfs_arms  = 0;
                ev_periodic_init(&per, per_cb, ev_now(l) + 3600., 0., 0);
                ev_periodic_start(l, &per);
                arms            = tfs_arms;
                tfs_errno       = 0;
                fd              = l->timerfd;
                active          = ev_is_active(&l->timerfd_w);
                l->backend_poll = rq_record_poll;
                ev_run(l, EVRUN_ONCE);
                ev_periodic_stop(l, &per);
                ev_loop_destroy(l);
            }
            snprintf(name, sizeof name, "the realtime timerfd %s: the loop %s (its descriptor %d, its watcher active %d, armed %d time(s)), and a blocking pass over a periodic an hour away asks its backend for %.3f s (QB-1284)",
                     answers[a].name, answers[a].kept ? "counts on it" : "has none", fd, active, arms, rq_waittime);
            if (answers[a].kept)
                OK(fd >= 0 && active == 1 && rq_waittime > 3000., name);
            else
                OK(fd == -1 && active == 0 && arms == 1 && rq_waittime > 0. && rq_waittime <= MAX_BLOCKTIME, name);
        }
    }

#if EV_USE_IOURING
    if (!host_gives_iouring())
        SKIP("a ring whose kernel does not keep what overflows its completion queue", "the kernel, or a filter, gives no such ring here, or refuses its io_uring_enter or its timerfd");
    else {
        struct ev_loop *alone, *either;
        unsigned        got;
        *expected += 2;
        l = loop_on(EVBACKEND_IOURING);
        OK(l != 0, "where the kernel gives a ring that keeps its overflow, takes an io_uring_enter of nothing and a timerfd_settime, a loop asked for io_uring gets it");
        if (l)
            ev_loop_destroy(l);
        ur_lost_features = 2u; /* IORING_FEAT_NODROP */
        alone            = ev_loop_new(EVBACKEND_IOURING | EVFLAG_NOENV);
        either           = ev_loop_new(EVBACKEND_IOURING | EVBACKEND_EPOLL | EVFLAG_NOENV);
        ur_lost_features = 0;
        got              = either ? ev_backend(either) : 0;
        snprintf(name, sizeof name, "a ring given without IORING_FEAT_NODROP (a kernel older than 5.5) is no backend: a loop asked for io_uring alone gets none (%s), one asked for io_uring or epoll gets epoll (backend %u), where the same request with the feature gets io_uring (QB-1284)",
                 alone ? "a loop" : "none", got);
        OK(!alone && got == EVBACKEND_EPOLL, name);
        if (alone)
            ev_loop_destroy(alone);
        if (either)
            ev_loop_destroy(either);
    }
#else
    SKIP("a ring whose kernel does not keep what overflows its completion queue", "io_uring is not compiled in");
#endif

#if EV_USE_LINUXAIO && !defined(ev_syscall)
    if (!aio_offered())
        SKIP("linux aio's question interrupted by a signal", "the kernel is older than 4.19, or refuses io_setup a loop's fifteen events");
    else {
        int left;
        *expected += 1;
        aio_asked_interrupted = 2;
        l                     = loop_on(EVBACKEND_LINUXAIO);
        left                  = aio_asked_interrupted;
        aio_asked_interrupted = 0;
        snprintf(name, sizeof name, "linux aio's io_getevents for nothing answers EINTR twice as the backend comes up, a signal pending: no refusal, it is asked again and the loop is linux aio's (%s, %d of the two answers left; QB-1284)",
                 l ? "it is" : "no loop", left);
        OK(l != 0 && left == 0, name);
        if (l)
            ev_loop_destroy(l);
    }
#else
    SKIP("linux aio's question interrupted by a signal", EV_USE_LINUXAIO ? "ev.c makes linux aio's calls through its own asm block in this build: the wrapper does not see them" : "linux aio is not compiled in");
#endif
}

/* ---- io_uring: a loop that spins non-blocking passes enters the kernel for what waits on it (Huly QB-1284) ----
   A ring made with COOP_TASKRUN gets no interrupt for a completion: the kernel leaves it as work for the loop's
   thread to run when that thread next enters the kernel, and says so in the ring (IORING_SQ_TASKRUN). A quiet
   non-blocking pass makes no system call, so a loop that spins on such passes enters the kernel only when it reads
   that flag -- one io_uring_enter(GETEVENTS), and the drain that follows tells the descriptor in the same pass --;
   without it the descriptor is told at the scheduler's next tick, milliseconds later (qev QB-81). The non-blocking
   pass has this in its own code since it was split from the blocking one.
   Another thread makes a watched pipe readable while this one spins. The witness is a pass that BEGINS with the flag
   up: it must enter once and tell the pipe before it returns. A pass told with the flag never seen up witnesses
   nothing -- the thread was off its processor when the pipe was written, or was taken off it right after, and the
   kernel ran the work as it came back, which a loaded host does half the time --, and the case is made again, sixty
   times at most. A pass that began with the flag up and told nothing is the defect, at once.
   Sixty tries without one such pass say nothing of the loop -- one processor for both threads, where the writer runs
   only while the spinner is off it, or a tool that runs one thread at a time -- and the case is a skip there.
   Returns 1 for a witness, 0 for the defect, -1 with no io_uring loop, no pipe or no thread, -2 when the ring was made
   without COOP_TASKRUN (a kernel before 5.19: its completions interrupt), -4 when sixty tries witnessed nothing;
   *tries, *quiet (the entries for completions a hundred passes over the quiet pipe made: none) and *entered say how. */
static int   tr_told;
static void  tr_io_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) w; (void) r; ++tr_told; }
static void *tr_writer(void *p) {
    msleep(5);
    return write(*(int *) p, "x", 1) == 1 ? p : NULL;
}
static int spinning_loop_enters_for_task_work(int *tries, int *quiet, int *entered) {
    int verdict = -4;
    *quiet = *entered = 0;
    for (*tries = 1; *tries <= 60 && verdict == -4; ++*tries) {
        struct ev_loop *l = loop_on(EVBACKEND_IOURING);
        int             fds[2], i;
        ev_io           w;
        pthread_t       t;
        ev_tstamp       until;
        if (!l)
            return -1;
        if (!(ur_ring_flags & (1u << 8))) { /* IORING_SETUP_COOP_TASKRUN */
            ev_loop_destroy(l);
            return -2;
        }
        if (pipe(fds) != 0) {
            ev_loop_destroy(l);
            return -1;
        }
        tr_told = 0;
        ev_io_init(&w, tr_io_cb, fds[0], EV_READ); ev_io_start(l, &w);
        ev_run(l, EVRUN_NOWAIT); /* its poll submitted */
        ur_getevents = 0;
        for (i = 0; i < 100; ++i)
            ev_run(l, EVRUN_NOWAIT);
        *quiet += ur_getevents;
        if (pthread_create(&t, NULL, tr_writer, &fds[1]) != 0) {
            ev_io_stop(l, &w);
            ev_loop_destroy(l);
            close(fds[0]);
            close(fds[1]);
            return -1;
        }
        until = ev_time() + 5.;
        while (!tr_told && ev_time() < until) {
            int const up     = (*l->iouring_sq_flags & IORING_SQ_TASKRUN) != 0;
            int const before = ur_getevents;
            ev_run(l, EVRUN_NOWAIT);
            if (up) {
                *entered = ur_getevents - before;
                if (!tr_told)
                    verdict = 0; /* it began with work waiting on it and told nothing */
                else if (*entered >= 1)
                    verdict = 1;
                break; /* told without an entry: the kernel ran the work between the read above and the pass */
            }
        }
        pthread_join(t, NULL);
        ev_io_stop(l, &w);
        ev_loop_destroy(l);
        close(fds[0]);
        close(fds[1]);
    }
    --*tries;
    return verdict;
}
static void spinning_loop_group(void *p) {
    int *const expected = (int *) p;
    int        tries = 0, quiet = 0, entered = 0;
    char       name[400];
    int const  r = host_gives_iouring() ? spinning_loop_enters_for_task_work(&tries, &quiet, &entered) : -3;
    if (r == -3)
        SKIP("a spinning io_uring loop enters the kernel for what waits on it", "the kernel, or a filter, gives no ring here");
    else if (r == -2)
        SKIP("a spinning io_uring loop enters the kernel for what waits on it", "the ring is made without COOP_TASKRUN here (Linux before 5.19): its completions interrupt the loop");
    else {
        *expected += 1;
        OK(quiet == 0, "non-blocking io_uring passes over a quiet pipe never enter the kernel for completions");
        if (r == -4)
            SKIP("a non-blocking io_uring pass that begins with work waiting on its thread enters the kernel for it",
                 "in sixty tries no pass began with IORING_SQ_TASKRUN up: the kernel ran the work first every time (one processor for both threads, or a tool that runs one thread at a time)");
        else {
            *expected += 1;
            snprintf(name, sizeof name, "a non-blocking io_uring pass that begins with work waiting on its thread (IORING_SQ_TASKRUN up: a pipe another thread made readable) enters the kernel for it and tells the pipe before it returns (%d entr%s, witnessed at try %d of 60 at most%s; QB-1284)",
                     entered, entered == 1 ? "y" : "ies", tries, r == -1 ? "; no io_uring loop, pipe or thread" : r == 0 ? "; that pass told nothing" : "");
            OK(r == 1, name);
        }
    }
}

/* ---- io_uring: a submission refused while completions that overflowed wait (Huly QB-1284) ----
   The ring has 64 submission entries and a completion queue of 128. Linux 5.5 to 5.12 refuse a submission (EBUSY) while
   completions that found the queue full wait for room in it: the kernel brings them in only as the queue is read. The
   backend took any refusal but EINTR for fatal, so a loop with more descriptors ready at one reify than its queues hold
   ended its process there. It reads the queue, asks for what the kernel holds back, reads that too, and submits again;
   a refusal with nothing to read is not that one, stays the error it was, and is not answered by another submission.
   A newer kernel never refuses so, and this one is asked: the refusal is made here, at the wrapper every syscall() of
   ev.c passes through, by the place of a submission among those made since the plan was set, or in one case for as long
   as the ring's flag says that completions are held back. One pass over 300
   descriptors that are ready makes five submissions -- four from the reify, each time the submission ring is full,
   and the pass's own for the rest -- and the fourth is made with the queue full and completions waiting behind it,
   the very state the older kernels refuse. Where the refusal is met decides what must follow: under a reify, the pass
   that follows must not wait on what the reading told (ev_run cuts its wait, and the loop's own timerfd watcher is fed
   for the descriptors armed again with no event to feed); in a blocking pass's own submission, that pass ends without
   sleeping, or, told nothing, waits as it would have, its timerfd armed again when the reading took the expiry. */
#include <sys/resource.h>
#define BZ_MAX 300
static struct ev_io bz_w[BZ_MAX];
static int          bz_fds[BZ_MAX][2], bz_hits[BZ_MAX], bz_n;
static void         bz_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) r; ++*(int *) w->data; }
/* count more pipes watched for reading, each with a byte in it when ready; 0 when one cannot be made */
static int bz_watch(struct ev_loop *l, int count, int ready) {
    int i;
    for (i = 0; i < count && bz_n < BZ_MAX; ++i, ++bz_n) {
        if (pipe(bz_fds[bz_n]) != 0)
            return 0;
        if (ready && write(bz_fds[bz_n][1], "x", 1) != 1) {
            close(bz_fds[bz_n][0]);
            close(bz_fds[bz_n][1]);
            return 0;
        }
        bz_hits[bz_n] = 0;
        ev_io_init(&bz_w[bz_n], bz_cb, bz_fds[bz_n][0], EV_READ);
        bz_w[bz_n].data = &bz_hits[bz_n];
        ev_io_start(l, &bz_w[bz_n]);
    }
    return i == count;
}
static void bz_end(struct ev_loop *l) {
    int i;
    for (i = 0; i < bz_n; ++i) {
        ev_io_stop(l, &bz_w[i]);
        close(bz_fds[i][0]);
        close(bz_fds[i][1]);
    }
    bz_n = 0;
    ev_loop_destroy(l);
}
static int bz_least(int from, int to) {
    int i, least = bz_hits[from];
    for (i = from + 1; i < to; ++i)
        if (bz_hits[i] < least)
            least = bz_hits[i];
    return least;
}
static int  bz_syserr_errno;
static void bz_syserr_cb(const char *msg) EV_NOEXCEPT { bz_syserr_errno = errno; ++rq_syserrs; rq_syserr_last = msg; }
/* a fresh io_uring loop, errors counted, no refusal planned. Its own timerfd's poll is still to be submitted: a
   non-blocking pass over no descriptor of the program's polls nothing, so it leaves with the first submission. */
static struct ev_loop *bz_loop(void) {
    struct ev_loop *l = loop_on(EVBACKEND_IOURING);
    if (l) {
        ev_run(l, EVRUN_NOWAIT);
        ev_set_syserr_cb(bz_syserr_cb);
        rq_syserrs = 0; rq_syserr_last = ""; bz_syserr_errno = 0;
        ur_busy_plan = 0; ur_busy_seen = ur_busy_given = 0;
        bz_n = 0;
    }
    return l;
}
static void bz_plan(unsigned long long plan) { ur_busy_plan = plan; ur_busy_seen = ur_busy_given = 0; }
#if EV_USE_IOURING
static int  bz_errors;
static void bz_error_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) w; bz_errors += (r & EV_ERROR) != 0; }
/* The polls of the descriptors [from, to) cancelled behind the loop's back: a POLL_REMOVE each, submitted through the
   loop's own ring with the descriptor's generation left as it is, so that each poll ends -ECANCELED at the generation
   the loop expects -- a completion that has the loop arm the descriptor again and feeds no event, as the kernel's own
   cancellation of a poll whose submitting thread exited (qev QB-744). Two completions a descriptor, none read here. */
static void bz_cancel_polls(struct ev_loop *l, int from, int to) {
    int i;
    for (i = from; i < to; ++i) {
        int const            fd  = bz_fds[i][0];
        struct io_uring_sqe *sqe = iouring_get_sqe(l);
        if (!sqe)
            return; /* a submission ring that never empties: the loop said so */
        memset(sqe, 0, sizeof *sqe);
        sqe->opcode    = IORING_OP_POLL_REMOVE;
        sqe->fd        = fd;
        sqe->addr      = (uint64_t) ((uint32_t) fd | ((uint64_t) (uint32_t) l->anfds[fd].egen << 32));
        sqe->user_data = USERDATA_REMOVE;
        submit_sqe(l, sqe);
    }
    while (l->iouring_to_submit > 0)
        (void) iouring_enter_submit(l, l->iouring_to_submit, "(test) io_uring_enter (cancel)");
}
#endif
static void refused_submission_group(void *p) {
    int *const      expected = (int *) p;
    struct ev_loop *l;
    struct rlimit   rl;
    char            name[480];
    int             i, ok, least, given, seen, errors;
    struct waited   w = {0, 0, 0}, spent = {0, 0, 0};

    if (!host_gives_iouring()) {
        SKIP("io_uring: a submission refused while completions that overflowed wait", "the kernel, or a filter, gives no ring here");
        return;
    }
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || (rlim_t) (2 * BZ_MAX + 64) > rl.rlim_cur) {
        SKIP("io_uring: a submission refused while completions that overflowed wait", "not enough descriptors for 300 pipes");
        return;
    }
    *expected += 9;

    /* the queue read after a refusal holds only completions that tell nothing -- four polls cancelled behind the
       loop's back and of an older generation since: their removes' own answers and their cancelled polls --: the
       blocking pass refused in its own submission is not cut for them, and waits for its 50 ms timer */
    while (waited_again(&w)) {
        l  = bz_loop();
        ok = l && bz_watch(l, 4, 0);
        {
            ev_timer  t;
            ev_tstamp began = 0., took = -1.;
            if (ok) {
                ev_run(l, EVRUN_NOWAIT);
                bz_cancel_polls(l, 0, 4);
                for (i = 0; i < 4; ++i)
                    ++l->anfds[bz_fds[i][0]].egen;
                ok = bz_watch(l, 1, 0);
                rq_ticks = 0;
                began = ev_time();
                ev_now_update(l);
                ev_timer_init(&t, rq_tick_cb, 0.05, 0.); ev_timer_start(l, &t);
                bz_plan(1ULL << 0);
                wait_for(&t);
                ev_run(l, EVRUN_ONCE);
                took = ev_time() - began;
                ev_timer_stop(l, &t);
            }
            given = ur_busy_given; errors = rq_syserrs;
            snprintf(name, sizeof name, "io_uring: a blocking pass whose own submission is refused EBUSY (%d refusal(s)) and whose queue held only completions that tell nothing is not cut short: it waits for its 50 ms timer (%.3f s, fired %d time(s)), no error (%d; QB-1284)",
                     given, took, rq_ticks, errors);
            waited_ok(&w, ok && given == 1 && errors == 0 && took >= 0.04 && rq_ticks == 1, name);
        }
        ev_set_syserr_cb(0);
        bz_plan(0);
        if (l)
            bz_end(l);
    }

    /* and holds the timerfd's expiry: armed for an earlier pass's deadline, 10 ms away, and expired between the two. It
       tells nothing either, and it is spent: the pass arms the timerfd again, for its own deadline, and submits its poll,
       before it waits. Left to poll(2)'s timeout the wait ended whole milliseconds rounded up. Read from the calls, not
       from the time: one arming, for the instant of the 60 ms timer, and three submissions -- the refused one, the same
       again, the timerfd's poll. */
    while (waited_again(&spent)) {
        ev_timer early, late;
        double   due = 0., off = -1.; /* the 60 ms timer's instant, and the arming's distance from it */
        l  = bz_loop();
        ok = l && bz_watch(l, 1, 1);
        if (ok) {
            ev_now_update(l);
            ev_timer_init(&early, rq_tick_cb, 0.01, 0.); ev_timer_start(l, &early);
            wait_for(&early);
            ev_run(l, EVRUN_ONCE); /* the ready pipe ends it at once; the timerfd is armed for the 10 ms */
            ev_timer_stop(l, &early);
            ev_io_stop(l, &bz_w[0]);
            msleep(20);
            ok = bz_watch(l, 1, 0); /* what the next pass has to submit */
            rq_ticks = 0;
            ev_now_update(l);
            ev_timer_init(&late, rq_tick_cb, 0.06, 0.); ev_timer_start(l, &late);
            due = late.at;
            bz_plan(1ULL << 0);
            ur_tfd_arms = 0;
            wait_for(&late);
            ev_run(l, EVRUN_ONCE);
            off = EV_TS_GET(ur_tfd_armed) - due;
            ev_timer_stop(l, &late);
        }
        given = ur_busy_given; seen = ur_busy_seen; errors = rq_syserrs;
        snprintf(name, sizeof name, "io_uring: a blocking pass whose own submission is refused EBUSY (%d refusal(s)) and whose queue held the timerfd's expiry for an earlier deadline arms it again before it waits (%d arming(s), %.6f s from its own 60 ms timer's instant) and submits its poll (%d submissions), the timer fired %d time(s), no error (%d; QB-1284)",
                 given, ur_tfd_arms, off, seen, rq_ticks, errors);
        waited_ok(&spent, ok && given == 1 && seen == 3 && ur_tfd_arms == 1 && off > -0.001 && off < 0.001 && rq_ticks == 1 && errors == 0, name);
        ev_set_syserr_cb(0);
        bz_plan(0);
        if (l)
            bz_end(l);
    }

    /* once, under the reify: the fourth submission of the pass that arms 300 ready descriptors */
    l  = bz_loop();
    ok = l && bz_watch(l, 300, 1);
    if (ok) {
        bz_plan(1ULL << 3);
        for (i = 0; i < 30; ++i)
            ev_run(l, EVRUN_NOWAIT);
    }
    given = ur_busy_given; errors = rq_syserrs; least = ok ? bz_least(0, 300) : -1;
    ev_set_syserr_cb(0);
    bz_plan(0);
    if (l)
        bz_end(l);
    snprintf(name, sizeof name, "io_uring: the fourth submission of a reify over 300 ready descriptors refused EBUSY once (%d refusal(s)) -- the queue full, completions behind it -- is made again once the queue was read: no error (%d), and thirty non-blocking passes tell every descriptor at least five times (the least told: %d; QB-1284)",
             given, errors, least);
    OK(ok && given == 1 && errors == 0 && least >= 5, name);

    /* four times in one pass: three submissions of its reify and its own, each made again */
    l  = bz_loop();
    ok = l && bz_watch(l, 300, 1);
    if (ok) {
        bz_plan(1ULL << 1 | 1ULL << 3 | 1ULL << 5 | 1ULL << 7);
        for (i = 0; i < 30; ++i)
            ev_run(l, EVRUN_NOWAIT);
    }
    given = ur_busy_given; errors = rq_syserrs; least = ok ? bz_least(0, 300) : -1;
    ev_set_syserr_cb(0);
    bz_plan(0);
    if (l)
        bz_end(l);
    snprintf(name, sizeof name, "io_uring: four submissions of one pass refused EBUSY, three under its reify and its own (%d refusal(s)), each with completions to read: each is made again, no error (%d), every descriptor told at least five times in thirty passes (the least told: %d; QB-1284)",
             given, errors, least);
    OK(ok && given == 4 && errors == 0 && least >= 5, name);

    /* refused not by its place but for as long as the ring says that the kernel holds completions back: reading what the
       queue has is not enough, the submission made again is taken only once the rest was asked for. The flag is Linux
       5.8's; the kernel is seen to raise it first, by the answers of a hundred polls cancelled, more than the queue holds */
    {
        int const says = !kernel_version() || kernel_version() >= (5u << 16 | 8u << 8);
        int       held = 0;
        l = bz_loop();
        if (l && bz_watch(l, 100, 0)) {
            ev_run(l, EVRUN_NOWAIT);
            bz_cancel_polls(l, 0, 100);
            held = (__atomic_load_n(l->iouring_sq_flags, __ATOMIC_ACQUIRE) & IORING_SQ_CQ_OVERFLOW) != 0;
        }
        ev_set_syserr_cb(0);
        if (l)
            bz_end(l);
        if (!held && !says)
            SKIP("io_uring: every submission refused for as long as the kernel holds completions back", "the kernel does not say that it does (Linux < 5.8)");
        else {
            ++*expected;
            l  = bz_loop();
            ok = l && bz_watch(l, 300, 1);
            if (ok) {
                ur_busy_while = IORING_SQ_CQ_OVERFLOW;
                ur_busy_flags = l->iouring_sq_flags;
                for (i = 0; i < 30; ++i)
                    ev_run(l, EVRUN_NOWAIT);
            }
            ur_busy_flags = 0; /* before the ring goes */
            given = ur_busy_given; errors = rq_syserrs; seen = ur_busy_seen; least = ok ? bz_least(0, 300) : -1;
            ev_set_syserr_cb(0);
            if (l)
                bz_end(l);
            snprintf(name, sizeof name, "io_uring: every submission refused EBUSY for as long as the kernel holds completions back (%d refusal(s), %d submission(s), the flag seen: %d): what it holds is asked for and read before the submission is made again, no error (%d), and thirty non-blocking passes tell 300 ready descriptors at least five times each (the least told: %d; QB-1284)",
                     given, seen, held, errors, least);
            OK(ok && held && given >= 1 && errors == 0 && least >= 5, name);
        }
    }

    /* nothing to read: the error it was, once, and no submission made again for it */
    l  = bz_loop();
    ok = l && bz_watch(l, 1, 0);
    if (ok) {
        bz_plan(1ULL << 0);
        ev_run(l, EVRUN_NOWAIT);
    }
    given = ur_busy_given; errors = rq_syserrs; seen = ur_busy_seen;
    snprintf(name, sizeof name, "io_uring: a submission refused EBUSY with nothing in the queue to read is the error it was -- reported once (%d, \"%s\", errno %d), and not made again (%d submission(s) in that pass; QB-1284)",
             errors, rq_syserr_last, bz_syserr_errno, seen);
    OK(ok && given == 1 && errors == 1 && bz_syserr_errno == EBUSY && !strcmp(rq_syserr_last, "(libev) io_uring_enter (submit)") && seen == 1, name);
    ev_set_syserr_cb(0);
    bz_plan(0);
    if (l)
        bz_end(l);

    /* refused, read, made again, refused again with nothing more to read: one error, three submissions, no fourth */
    l  = bz_loop();
    ok = l && bz_watch(l, 70, 1);
    if (ok) {
        bz_plan(1ULL << 1 | 1ULL << 2);
        ev_run(l, EVRUN_NOWAIT);
    }
    given = ur_busy_given; errors = rq_syserrs; seen = ur_busy_seen;
    snprintf(name, sizeof name, "io_uring: a submission refused EBUSY, made again once the queue was read, and refused again with nothing left to read, is the error it was -- once (%d, errno %d) -- after three submissions in all (%d), never a fourth (QB-1284)",
             errors, bz_syserr_errno, seen);
    OK(ok && given == 2 && errors == 1 && bz_syserr_errno == EBUSY && seen == 3, name);
    ev_set_syserr_cb(0);
    bz_plan(0);
    if (l)
        bz_end(l);

    /* a blocking pass refused in its own submission: ready descriptors fill the reify's three submissions to the
       last entry -- 192 less what the loop has to submit already, its timerfd's poll --, eight quiet ones are the
       pass's own -- refused. The reading tells the ready ones, nothing else can end the wait: the pass ends without
       sleeping, its 0.5 s timer unfired, and the ready ones are invoked by it. */
    l  = bz_loop();
    {
        ev_timer  t;
        ev_tstamp began = 0., took = -1.;
        int const ready = l ? 192 - (int) l->iouring_to_submit : 0;
        int       own = -1;
        ok = l && bz_watch(l, ready, 1) && bz_watch(l, 8, 0);
        if (ok) {
            rq_ticks = 0;
            ev_now_update(l);
            ev_timer_init(&t, rq_tick_cb, 0.5, 0.); ev_timer_start(l, &t);
            bz_plan(1ULL << 3);
            began = ev_time();
            ev_run(l, EVRUN_ONCE);
            took = ev_time() - began;
            ev_timer_stop(l, &t);
            for (own = 0, i = ready; i < ready + 8; ++i)
                own += bz_hits[i]; /* the eight of the pass's own submission: quiet, told nothing */
        }
        given = ur_busy_given; errors = rq_syserrs; least = ok ? bz_least(0, ready) : -1;
        snprintf(name, sizeof name, "io_uring: a blocking pass whose own submission -- eight quiet descriptors -- is refused EBUSY (%d refusal(s)) ends without sleeping once the queue it read told %d ready descriptors (%.3f s of its 0.5 s timer, the timer fired %d time(s)), every one of them invoked by that pass (the least told: %d, the eight: %d), no error (%d; QB-1284)",
                 given, ready, took, rq_ticks, least, own, errors);
        OK(ok && given == 1 && errors == 0 && took >= 0. && took < 0.25 && rq_ticks == 0 && least == 1 && own == 0, name);
    }
    ev_set_syserr_cb(0);
    bz_plan(0);
    if (l)
        bz_end(l);

    /* under the reify of a blocking pass, a reading that feeds no event: a hundred quiet descriptors whose polls were
       cancelled -- 200 completions, more than the queue holds, each poll's one telling the loop to arm its descriptor
       again. The reify that arms seventy more quiet descriptors is refused its submission and reads them: the hundred
       are left for the next reify, nothing is pending, and nothing can wake the pass but its 0.5 s timer. It must not
       wait: it ends at once, and the pass after it arms the hundred again -- a byte on each is told. */
    l  = bz_loop();
    ok = l && bz_watch(l, 100, 0);
    {
        ev_timer  t;
        ev_tstamp began = 0., took = -1.;
        int       wrote = 0;
        if (ok) {
            ev_run(l, EVRUN_NOWAIT); /* the hundred polls submitted */
            bz_cancel_polls(l, 0, 100);
            ok = bz_watch(l, 70, 0);
        }
        if (ok) {
            rq_ticks = 0;
            ev_now_update(l);
            ev_timer_init(&t, rq_tick_cb, 0.5, 0.); ev_timer_start(l, &t);
            bz_plan(1ULL << 0);
            began = ev_time();
            ev_run(l, EVRUN_ONCE);
            took = ev_time() - began;
            ev_timer_stop(l, &t);
            bz_plan(0);
            ev_run(l, EVRUN_NOWAIT); /* the hundred armed again */
            for (i = 0; i < 100; ++i)
                wrote += write(bz_fds[i][1], "x", 1) == 1;
            for (i = 0; i < 5; ++i)
                ev_run(l, EVRUN_NOWAIT);
        }
        given = ur_busy_given; errors = rq_syserrs; least = ok ? bz_least(0, 100) : -1;
        snprintf(name, sizeof name, "io_uring: a blocking pass whose reify is refused its submission EBUSY and reads a hundred cancelled polls -- descriptors to arm again, no event to feed -- does not wait on them (%.3f s of its 0.5 s timer, the timer fired %d time(s)), and the next pass arms them: a byte on each (%d written) is told (the least told: %d), no error (%d; QB-1284)",
                 took, rq_ticks, wrote, least, errors);
        OK(ok && errors == 0 && took >= 0. && took < 0.25 && rq_ticks == 0 && wrote == 100 && least >= 1, name);
    }
    ev_set_syserr_cb(0);
    bz_plan(0);
    if (l)
        bz_end(l);

#ifdef QEV_TEST_VERIFY_PROFILE
    (void) bz_error_cb;
    SKIP("io_uring: a watched descriptor closed under a refused submission", "the loop's own checks stop the program on a watcher whose descriptor is closed");
    --*expected;
#else
    /* and one that kills a descriptor whose change that reify has still to make: watched for reading, its poll left
       unsubmitted by a pass that makes no poll, a second watcher started on it behind 130 quiet descriptors, and closed.
       The reify's first submission has the poll of the closed descriptor answered EBADF, the second is refused and reads
       it: both watchers are stopped and told EV_ERROR, by that pass -- it must not wait its 0.5 s timer first. */
    l  = bz_loop();
    {
        ev_timer  t;
        ev_tstamp began = 0., took = -1.;
        ev_io     reads, writes;
        int       pair[2];
        ok = l && socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair) == 0;
        bz_errors = 0;
        if (ok) {
            ev_io_init(&reads, bz_error_cb, pair[0], EV_READ); ev_io_start(l, &reads);
            ev_run(l, EVRUN_NOWAIT | EVRUN_NOPOLL);
            ok = bz_watch(l, 130, 0);
            ev_io_init(&writes, bz_error_cb, pair[0], EV_WRITE); ev_io_start(l, &writes);
            close(pair[0]);
        }
        if (ok) {
            rq_ticks = 0;
            ev_now_update(l);
            ev_timer_init(&t, rq_tick_cb, 0.5, 0.); ev_timer_start(l, &t);
            bz_plan(1ULL << 1);
            began = ev_time();
            ev_run(l, EVRUN_ONCE);
            took = ev_time() - began;
            ev_timer_stop(l, &t);
            close(pair[1]);
        }
        given = ur_busy_given; errors = rq_syserrs;
        snprintf(name, sizeof name, "io_uring: a blocking pass whose reify is refused its submission EBUSY (%d refusal(s)) and reads that a descriptor it has still to change is closed stops its two watchers and tells them EV_ERROR (%d told) without waiting (%.3f s of its 0.5 s timer, the timer fired %d time(s)), no error of its own (%d; QB-1284)",
                 given, bz_errors, took, rq_ticks, errors);
        OK(ok && given == 1 && errors == 0 && took >= 0. && took < 0.25 && rq_ticks == 0 && bz_errors == 2, name);
    }
    ev_set_syserr_cb(0);
    bz_plan(0);
    if (l)
        bz_end(l);
#endif
}

/* ---- a call refused once the loop is up (Huly QB-1284) ----
   A seccomp filter put on a process after its loops came up refuses a call the loop chose as it came up, where the
   call worked: epoll_pwait2, io_uring_enter or the timerfd_settime of io_uring's timerfd, linux aio's io_submit or
   io_getevents, the realtime timerfd's arming. The call fails with an errno it does not have, the loop took that for
   fatal, and the process ended at that pass. The loop now goes on through the oldest path's calls: epoll_wait for
   epoll_pwait2 -- whole milliseconds from there on --, an epoll loop for io_uring and for linux aio, no timerfd for the
   realtime one. When the filter refuses those too the loop ends as it did; and an errno the call does have is still
   the error it was, the call kept. The refusals are made at the calls themselves (lf_set()), after some that were let
   through. */
#define LF_TIMERS 6
static ev_timer lf_t[LF_TIMERS];
static int      lf_order[LF_TIMERS], lf_fired;
static void     lf_timer_cb(struct ev_loop *l, ev_timer *w, int r) {
    (void) l; (void) r;
    if (lf_fired < LF_TIMERS)
        lf_order[lf_fired] = (int) (w - lf_t);
    ++lf_fired;
}
/* six timers two milliseconds apart, then blocking passes for two seconds at most: whether each fired once, in order */
static int lf_timers_in_order(struct ev_loop *l) {
    ev_tstamp began;
    int       i;
    ev_now_update(l);
    lf_fired = 0;
    for (i = 0; i < LF_TIMERS; ++i) {
        ev_timer_init(&lf_t[i], lf_timer_cb, 0.002 * (i + 1), 0.);
        ev_timer_start(l, &lf_t[i]);
    }
    for (began = ev_time(); lf_fired < LF_TIMERS && ev_time() - began < 2.;)
        ev_run(l, EVRUN_ONCE);
    for (i = 0; i < LF_TIMERS; ++i) {
        ev_timer_stop(l, &lf_t[i]);
        if (lf_fired != LF_TIMERS || lf_order[i] != i)
            return 0;
    }
    return 1;
}
/* a fresh loop on that backend alone, one pass made, errors counted, nothing refused; 0 when the host gives none */
static struct ev_loop *lf_loop(unsigned backend) {
    struct ev_loop *l = ev_loop_new(backend | EVFLAG_NOENV);
    lf_clear();
    bz_n = 0;
    if (l) {
        ev_run(l, EVRUN_NOWAIT);
        ev_set_syserr_cb(bz_syserr_cb);
        rq_syserrs = 0; rq_syserr_last = ""; bz_syserr_errno = 0;
    }
    return l;
}
static void lf_end(struct ev_loop *l) {
    ev_set_syserr_cb(0);
    lf_clear();
    if (l)
        bz_end(l);
}
/* one byte on that pipe, then blocking passes until its watcher is told once more -- the condition, not a time:
   sixty-four passes at most, each over a half-second timer armed afresh --: how long it took; -1 when it was not */
static ev_tstamp lf_told_within(struct ev_loop *l, int pipe_no) {
    ev_timer        t;
    ev_tstamp const began = ev_time();
    int const       hits  = bz_hits[pipe_no];
    ev_tstamp       took  = -1.;
    int             passes;
    if (write(bz_fds[pipe_no][1], "x", 1) != 1)
        return -1.;
    ev_now_update(l);
    ev_timer_init(&t, rq_tick_cb, 0.5, 0.); ev_timer_start(l, &t);
    for (passes = 0; passes < 64; ++passes) {
        ev_timer_stop(l, &t);
        ev_now_update(l);
        ev_timer_set(&t, 0.5, 0.); ev_timer_start(l, &t);
        ev_run(l, EVRUN_ONCE);
        if (bz_hits[pipe_no] > hits) {
            took = ev_time() - began;
            break;
        }
    }
    ev_timer_stop(l, &t);
    return took;
}
static const struct { int error; const char *name; } lf_filters[] = {{EPERM, "EPERM"}, {ENOSYS, "ENOSYS"}};
/* the descriptors this process has open (the one that lists them among them, each time) */
#include <dirent.h>
#include <sys/socket.h>
static int lf_open_fds(void) {
    DIR           *d = opendir("/proc/self/fd");
    struct dirent *e;
    int            n = 0;
    if (!d)
        return -1;
    while ((e = readdir(d)))
        if (e->d_name[0] != '.')
            ++n;
    closedir(d);
    return n;
}
/* A handler of the pass that met the refusal closes a descriptor the loop watches, and a socket takes its number,
   watched by another watcher, before the backend's next poll: what the old watcher was told since its descriptor was
   closed, and what the new one is told. */
static struct {
    ev_io old_w, new_w;
    int   old_fd, sv[2], old_hits, old_hits_at_close, new_calls, new_hits, done;
} lr;
static void lr_old_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) w; (void) r; ++lr.old_hits; }
static void lr_new_cb(struct ev_loop *l, ev_io *w, int r) {
    char c;
    (void) l; (void) r;
    ++lr.new_calls;
    if (recv(w->fd, &c, 1, MSG_DONTWAIT) == 1)
        ++lr.new_hits;
}
static void lr_trigger_cb(struct ev_loop *l, ev_io *w, int r) {
    char c;
    (void) r;
    if (read(w->fd, &c, 1) != 1 || lr.done)
        return;
    lr.done = 1;
    ev_io_stop(l, &lr.old_w);
    lr.old_hits_at_close = lr.old_hits;
    close(lr.old_fd);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, lr.sv) != 0) {
        lr.sv[0] = lr.sv[1] = -1;
        return;
    }
    ev_io_init(&lr.new_w, lr_new_cb, lr.sv[0], EV_READ);
    ev_io_start(l, &lr.new_w);
}
#if EV_USE_LINUXAIO && !defined(ev_syscall)
/* passes over a 2 ms timer until the refusal was met: io_getevents is made only by a blocking pass that finds nothing in
   the ring, and a host that takes its time runs six timers in one pass or two -- waited for, not assumed */
static void lf_pass_until_refused(struct ev_loop *l, int kind) {
    int i;
    for (i = 0; i < 50 && !lf_given[kind]; ++i) {
        ev_timer t;
        lf_after[kind] = 0;
        ev_now_update(l);
        ev_timer_init(&t, rq_tick_cb, 0.002, 0.); ev_timer_start(l, &t);
        ev_run(l, EVRUN_ONCE);
        ev_timer_stop(l, &t);
    }
}
#endif
static void late_refusal_group(void *p) {
    int *const      expected = (int *) p;
    struct ev_loop *l;
    char            name[560];
    size_t          f;
    int             ok, in_order, i;
    ev_tstamp       took;

#if EV_USE_EPOLL_PWAIT2
    if (!host_gives_epoll_pwait2())
        SKIP("epoll_pwait2 refused once the loop is up", "the kernel has no epoll_pwait2 (Linux < 5.11), or a filter refuses it here");
    else {
        struct waited w = {0, 0, 0};
        *expected += 3;
        for (f = 0; f < sizeof lf_filters / sizeof lf_filters[0]; ++f) {
            int good = 0;
            l  = lf_loop(EVBACKEND_EPOLL);
            ok = l && l->epoll_have_pwait2 == 1 && bz_watch(l, 2, 0);
            in_order = 0; took = -1.;
            if (ok) {
                /* three waits through the call first, counted: a blocking pass over a 1 ms timer makes one at least */
                pw_waits = 0;
                for (i = 0; i < 50 && pw_waits < 3; ++i) {
                    ev_timer t;
                    ev_now_update(l);
                    ev_timer_init(&t, rq_tick_cb, 0.001, 0.); ev_timer_start(l, &t);
                    ev_run(l, EVRUN_ONCE);
                    ev_timer_stop(l, &t);
                }
                good = pw_waits;
                lf_set(LF_PWAIT2, lf_filters[f].error, 0, 0);
                in_order = lf_timers_in_order(l);
                took     = lf_told_within(l, 0);
            }
            snprintf(name, sizeof name, "epoll_pwait2 refused %s after %d waits through it: the loop gives the call up (%d) for epoll_wait and its millisecond (minimum wait %g s), having asked it once more (%d times in all) and been refused %d -- never again --; six timers two milliseconds apart fire in order (%d), a pipe written then is told (in %.3f s, the quiet one %d time(s)), no error (%d; QB-1284)",
                     lf_filters[f].name, good, l ? l->epoll_have_pwait2 : -1, l ? (double) l->backend_mintime : 0., pw_waits, lf_given[LF_PWAIT2], in_order, took, ok ? bz_hits[1] : -1, rq_syserrs);
            OK(ok && l->epoll_have_pwait2 == 0 && l->backend_mintime == 1e-3 && good >= 3 && pw_waits == good + 1 && lf_given[LF_PWAIT2] == 1 && in_order && took >= 0. && bz_hits[1] == 0 && rq_syserrs == 0, name);
            lf_end(l);
        }
        /* epoll_wait refused as well: nothing older to wait through, and the loop ends as it did -- the error */
        while (waited_again(&w)) {
            l  = lf_loop(EVBACKEND_EPOLL);
            ok = l && l->epoll_have_pwait2 == 1;
            if (ok) {
                ev_timer t;
                lf_set(LF_PWAIT2, EPERM, 0, 0);
                lf_set(LF_EPOLL_WAIT, EPERM, 0, 0);
                ev_now_update(l);
                ev_timer_init(&t, rq_tick_cb, 0.005, 0.); ev_timer_start(l, &t);
                wait_for(&t);
                ev_run(l, EVRUN_ONCE);
                ev_timer_stop(l, &t);
            }
            snprintf(name, sizeof name, "epoll_pwait2 and epoll_wait both refused EPERM once the loop is up: nothing older to wait through, the wait is the error it was (ev_syserr %d time(s), \"%s\", errno %d; QB-1284)",
                     rq_syserrs, rq_syserr_last, bz_syserr_errno);
            waited_ok(&w, ok && rq_syserrs == 1 && !strcmp(rq_syserr_last, "(libev) epoll_wait") && bz_syserr_errno == EPERM, name);
            lf_end(l);
        }
    }
#else
    SKIP("epoll_pwait2 refused once the loop is up", "epoll_pwait2 is not compiled in: this libc does not declare it (glibc < 2.35)");
#endif

#if EV_USE_IOURING && EV_USE_EPOLL
    if (!host_gives_iouring())
        SKIP("io_uring refused one of its calls once the loop is up", "the kernel, or a filter, gives no ring here");
    else {
        *expected += 14;
        /* io_uring_enter, then the timerfd's arming, refused in the passes of a quiet loop over six timers */
        for (f = 0; f < 3; ++f) {
            int const       kind   = f < 2 ? LF_ENTER : LF_RING_TFD;
            int const       error  = f < 2 ? lf_filters[f].error : EPERM;
            const char     *what   = f < 2 ? "io_uring_enter" : "the timerfd_settime of io_uring's timerfd";
            uintptr_t       ring   = 0;
            int             active = -1, after = -2, ring_fd = -2, tfd = -2;
            unsigned        back   = 0;
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && bz_watch(l, 3, 0);
            in_order = 0; took = -1.;
            if (ok) {
                ev_run(l, EVRUN_NOWAIT);
                ring   = l->backend_fd;
                active = l->activecnt;
                /* which pass makes the third call is the kernel's timing: six timers and a pipe while the calls may
                   still pass, then -- the next call refused at the latest -- six timers and the pipe again, and four
                   passes for a refusal the last of them noted to be carried out */
                lf_set(kind, error, 2, 0);
                in_order = lf_timers_in_order(l);
                took     = lf_told_within(l, 0);
                lf_after[kind] = 0;
                in_order = lf_timers_in_order(l) && in_order;
                if (took >= 0.) {
                    ev_tstamp const more = lf_told_within(l, 0);
                    took = more < 0. ? -1. : more > took ? more : took;
                }
                for (i = 0; i < 4; ++i)
                    ev_run(l, EVRUN_NOWAIT);
                after = l->activecnt; back = ev_backend(l); ring_fd = l->iouring_fd; tfd = l->iouring_tfd;
            }
            snprintf(name, sizeof name, "%s refused %s after two calls: the loop goes on as an epoll loop (backend %u, the ring's descriptor %d and its timerfd %d released, another backend descriptor: %d), its count of active watchers kept (%d, %d); six timers two milliseconds apart fire in order, twice (%d), a pipe written after each six is told (the slower in %.3f s, the quiet ones %d time(s)), refused %d time(s), no error (%d; QB-1284)",
                     what, error == EPERM ? "EPERM" : "ENOSYS", back, ring_fd, tfd, ok && l->backend_fd != ring, active, after, in_order, took, ok ? bz_hits[1] + bz_hits[2] : -1, lf_given[kind], rq_syserrs);
            OK(ok && back == EVBACKEND_EPOLL && ring_fd == -1 && tfd == -1 && l->backend_fd != ring && active == after && in_order && took >= 0. && bz_hits[1] + bz_hits[2] == 0 && lf_given[kind] >= 1 && rq_syserrs == 0, name);
            lf_end(l);
        }
        /* under a reify: seventy ready descriptors started at once fill the submission ring, and its flush is refused.
           A descriptor epoll refuses -- /dev/null has no poll of its own -- is armed in the ring before that. */
        {
            ev_io     dn;
            ev_timer  t;
            int const dn_fd = open("/dev/null", O_RDONLY);
            int       dn_hits = 0, dn_before = -1, active = -1, after = -2;
            ev_tstamp began;
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && dn_fd >= 0;
            took = -1.;
            if (ok) {
                ev_io_init(&dn, bz_cb, dn_fd, EV_READ);
                dn.data = &dn_hits;
                ev_io_start(l, &dn);
                ev_run(l, EVRUN_NOWAIT);
                ev_run(l, EVRUN_NOWAIT);
                dn_before = dn_hits;
                lf_set(LF_ENTER, EPERM, 0, 0);
                ok     = bz_watch(l, 70, 1);
                active = l->activecnt;
                ev_now_update(l);
                ev_timer_init(&t, rq_tick_cb, 0.5, 0.); ev_timer_start(l, &t);
                rq_ticks = 0;
                began    = ev_time();
                for (i = 0; i < 3; ++i)
                    ev_run(l, EVRUN_ONCE);
                took = ev_time() - began;
                ev_timer_stop(l, &t);
                after = l->activecnt;
                ev_io_stop(l, &dn);
            }
            snprintf(name, sizeof name, "io_uring_enter refused EPERM under the reify that arms seventy ready descriptors -- its full submission ring's flush --: the pass that follows does not wait (three passes in %.3f s of a 0.5 s timer, fired %d time(s)), the loop is an epoll loop (backend %u), every one of the seventy is told (the least told: %d), and so is a descriptor epoll refuses, armed in the ring before (/dev/null: %d time(s) before, %d after); active watchers %d, %d; no error (%d; QB-1284)",
                     took, rq_ticks, l ? ev_backend(l) : 0, ok ? bz_least(0, 70) : -1, dn_before, dn_hits - dn_before, active, after, rq_syserrs);
            OK(ok && took >= 0. && took < 0.25 && rq_ticks == 0 && ev_backend(l) == EVBACKEND_EPOLL && bz_least(0, 70) >= 1 && dn_before >= 1 && dn_hits > dn_before && active == after && rq_syserrs == 0, name);
            lf_end(l);
            if (dn_fd >= 0)
                close(dn_fd);
        }
        /* the timerfd's arming alone refused, eight entries waiting in the submission ring: the ring is emptied and
           nothing is counted to submit, so that the reify that follows, with more changes than the ring holds, asks
           the kernel for no more than the ring's entries at its flush -- io_uring_enter itself is let through */
        {
            ev_timer t;
            unsigned ring = 0, counted = 99;
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && bz_watch(l, 8, 0);
            took = -1.;
            if (ok) {
                ring = l->iouring_sq_ring_entries;
                lf_set(LF_RING_TFD, EPERM, 0, 0);
                ev_now_update(l);
                ev_timer_init(&t, rq_tick_cb, 0.5, 0.); ev_timer_start(l, &t);
                ev_run(l, EVRUN_ONCE); /* eight polls to submit, the arming refused before they are: no wait */
                ev_timer_stop(l, &t);
                counted       = l->iouring_to_submit;
                ur_most_asked = 0;
                ok            = bz_watch(l, 70, 0); /* the next reify fills the ring and flushes it */
                took          = lf_told_within(l, 40);
            }
            snprintf(name, sizeof name, "the arming of io_uring's timerfd refused EPERM with eight entries in the submission ring: the ring emptied, nothing is counted to submit (%u), and the reify of seventy more descriptors asks the kernel for no more than the ring's %u entries at its flush (the most asked: %ld); the loop goes on as an epoll loop (backend %u), a pipe written is told (in %.3f s), no error (%d; QB-1284)",
                     counted, ring, ur_most_asked, l ? ev_backend(l) : 0, took, rq_syserrs);
            OK(ok && counted == 0 && ring > 0 && ur_most_asked > 0 && ur_most_asked <= (long) ring && ev_backend(l) == EVBACKEND_EPOLL && took >= 0. && rq_syserrs == 0, name);
            lf_end(l);
        }
        /* in a blocking pass's own submission: eight quiet descriptors, nothing to wake the pass but its timer */
        {
            ev_timer  t;
            ev_tstamp began, first = -1.;
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && bz_watch(l, 8, 0);
            took = -1.;
            if (ok) {
                lf_set(LF_ENTER, ENOSYS, 0, 0);
                ev_now_update(l);
                ev_timer_init(&t, rq_tick_cb, 0.5, 0.); ev_timer_start(l, &t);
                rq_ticks = 0;
                began    = ev_time();
                ev_run(l, EVRUN_ONCE); /* refused: polls the ring once and ends */
                ev_run(l, EVRUN_ONCE); /* the change: no wait */
                first = ev_time() - began;
                ev_timer_stop(l, &t);
                took = lf_told_within(l, 5);
            }
            snprintf(name, sizeof name, "io_uring_enter refused ENOSYS in a blocking pass's own submission, eight quiet descriptors: that pass and the next end without sleeping (%.3f s of a 0.5 s timer, fired %d time(s)), the loop is an epoll loop (backend %u), and a pipe written then is told (in %.3f s), no error (%d; QB-1284)",
                     first, rq_ticks, l ? ev_backend(l) : 0, took, rq_syserrs);
            OK(ok && first >= 0. && first < 0.25 && rq_ticks == 0 && ev_backend(l) == EVBACKEND_EPOLL && took >= 0. && rq_syserrs == 0, name);
            lf_end(l);
        }
        /* an errno the call has is the error it was, the backend kept: EBADF from io_uring_enter, EINVAL from the
           timerfd's arming, once each */
        for (f = 0; f < 2; ++f) {
            ev_timer t;
            struct waited w = {0, 0, 0};
            while (waited_again(&w)) {
                l  = lf_loop(EVBACKEND_IOURING);
                ok = l && bz_watch(l, 1, 0);
                if (ok) {
                    lf_set(f ? LF_RING_TFD : LF_ENTER, f ? EINVAL : EBADF, 0, 1);
                    ev_now_update(l);
                    ev_timer_init(&t, rq_tick_cb, 0.005, 0.); ev_timer_start(l, &t);
                    wait_for(&t);
                    ev_run(l, EVRUN_ONCE);
                    ev_timer_stop(l, &t);
                }
                snprintf(name, sizeof name, "%s: an error as it was (ev_syserr %d time(s), \"%s\", errno %d), and the loop is an io_uring loop still (backend %u, its poll %s; QB-1284)",
                         f ? "the arming of io_uring's timerfd fails EINVAL once, an errno timerfd_settime has" : "io_uring_enter fails EBADF once, an errno the call has", rq_syserrs, rq_syserr_last,
                         bz_syserr_errno, l ? ev_backend(l) : 0, l && l->backend_poll == iouring_poll ? "its own" : "another");
                waited_ok(&w, ok && rq_syserrs == 1 && !strcmp(rq_syserr_last, f ? "(libev) io_uring timerfd_settime" : "(libev) io_uring_enter (submit)") && bz_syserr_errno == (f ? EINVAL : EBADF)
                       && ev_backend(l) == EVBACKEND_IOURING && l->backend_poll == iouring_poll, name);
                lf_end(l);
            }
        }
        /* no epoll set to go on with: the loop ends as it did, the error at every pass, and is still the ring's --
           until the set can be made */
        {
            uintptr_t ring = 0;
            int       first = -1, second = -1, same_fd = 0;
            unsigned  back = 0;
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && bz_watch(l, 1, 0);
            took = -1.;
            if (ok) {
                ring = l->backend_fd;
                lf_set(LF_ENTER, EPERM, 0, 0);
                lf_set(LF_EPOLL_CREATE, EPERM, 0, 0);
                ev_run(l, EVRUN_NOWAIT); /* refused */
                ev_run(l, EVRUN_NOWAIT); /* no epoll set: the error */
                first = rq_syserrs;
                ev_run(l, EVRUN_NOWAIT); /* and again */
                second  = rq_syserrs;
                back    = ev_backend(l);
                same_fd = l->backend_fd == ring;
                lf_errno[LF_EPOLL_CREATE] = 0;
                took = lf_told_within(l, 0);
            }
            snprintf(name, sizeof name, "io_uring_enter refused EPERM and no epoll set to be made (epoll_create refused EPERM): the loop ends as it did, the error at each pass (%d, then %d; \"%s\", errno %d), an io_uring loop still (backend %u, its descriptor kept: %d); once a set can be made it goes on as an epoll loop (backend %u) and a pipe written is told (in %.3f s; QB-1284)",
                     first, second, rq_syserr_last, bz_syserr_errno, back, same_fd, l ? ev_backend(l) : 0, took);
            OK(ok && first == 1 && second == 2 && !strcmp(rq_syserr_last, "(libev) io_uring refused, and no epoll set to go on with") && bz_syserr_errno == EPERM && back == EVBACKEND_IOURING && same_fd
                   && ev_backend(l) == EVBACKEND_EPOLL && took >= 0. && rq_syserrs == 2, name);
            lf_end(l);
        }
        /* a fork under the filter: the child's loop gets no ring -- its questions are refused -- and goes on as epoll */
        {
            int active = -1, after = -2;
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && bz_watch(l, 2, 0);
            took = -1.;
            ep_sets = -1;
            if (ok) {
                ev_run(l, EVRUN_NOWAIT);
                active = l->activecnt;
                ep_sets = 0;
                lf_set(LF_ENTER, EPERM, 0, 0);
                ev_loop_fork(l);
                took  = lf_told_within(l, 1);
                after = l->activecnt;
            }
            snprintf(name, sizeof name, "ev_loop_fork under a filter that refuses io_uring_enter: no ring comes up again, the loop goes on as an epoll loop (backend %u, the ring's descriptor %d), one set made for it (%d), its count of active watchers kept (%d, %d), a pipe written is told (in %.3f s, the quiet one %d time(s)), no error (%d; QB-1284)",
                     l ? ev_backend(l) : 0, l ? l->iouring_fd : -2, ep_sets, active, after, took, ok ? bz_hits[0] : -1, rq_syserrs);
            OK(ok && ev_backend(l) == EVBACKEND_EPOLL && l->iouring_fd == -1 && ep_sets == 1 && active == after && took >= 0. && bz_hits[0] == 0 && rq_syserrs == 0, name);
            lf_end(l);
        }
        /* a descriptor closed by a handler of the pass that met the refusal, its number taken by a socket before the
           backend's next poll: the old pipe, a byte in it still, is told to nobody; the socket is told when written */
        {
            ev_io trig, more;
            int   a[2] = {-1, -1}, q[2] = {-1, -1}, x[2] = {-1, -1}, more_hits = 0, noted = 0, reused = 0, quiet = -1;
            memset(&lr, 0, sizeof lr);
            lr.sv[0] = lr.sv[1] = -1;
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && pipe(a) == 0 && pipe(q) == 0 && pipe(x) == 0;
            if (ok) {
                lr.old_fd = a[0];
                ev_io_init(&lr.old_w, lr_old_cb, a[0], EV_READ); ev_io_start(l, &lr.old_w);
                ev_io_init(&trig, lr_trigger_cb, q[0], EV_READ); ev_io_start(l, &trig);
                ev_run(l, EVRUN_NOWAIT); /* both armed in the ring */
                lf_set(LF_ENTER, EPERM, 0, 0);
                ev_io_init(&more, bz_cb, x[0], EV_READ); /* a third descriptor to arm: the submission that is refused */
                more.data = &more_hits;
                ev_io_start(l, &more);
                ok = write(a[1], "x", 1) == 1 && write(q[1], "x", 1) == 1;
                ev_run(l, EVRUN_NOWAIT); /* refused, noted; the trigger's handler closes a[0], a socket takes its number */
                noted  = l->backend_poll == iouring_poll_refused;
                reused = lr.sv[0] == a[0];
                for (i = 0; i < 3; ++i)
                    ev_run(l, EVRUN_NOWAIT); /* the change, the set filled */
                quiet = lr.new_calls;
                ok    = ok && lr.sv[1] >= 0 && write(lr.sv[1], "y", 1) == 1;
                for (i = 0; i < 3; ++i)
                    ev_run(l, EVRUN_NOWAIT);
                ev_io_stop(l, &trig); ev_io_stop(l, &more); ev_io_stop(l, &lr.new_w);
            }
            snprintf(name, sizeof name, "io_uring_enter refused EPERM in a pass one of whose handlers closes a watched descriptor, a socket taking its number before the backend's next poll (noted %d, the number taken again %d): the loop goes on as an epoll loop (backend %u), the socket's watcher is told nothing of the old pipe's byte (%d call(s) before the socket is written) and told once it is written (%d), the old watcher never again (%d time(s) at the close, %d after), no error (%d; QB-1284)",
                     noted, reused, l ? ev_backend(l) : 0, quiet, lr.new_hits, lr.old_hits_at_close, lr.old_hits, rq_syserrs);
            OK(ok && noted && reused && ev_backend(l) == EVBACKEND_EPOLL && quiet == 0 && lr.new_hits == 1 && lr.old_hits == lr.old_hits_at_close && rq_syserrs == 0, name);
            lf_end(l);
            for (i = 0; i < 2; ++i) {
                if (i && a[i] >= 0) close(a[i]); /* a[0] was closed by the handler */
                if (q[i] >= 0) close(q[i]);
                if (x[i] >= 0) close(x[i]);
                if (lr.sv[i] >= 0) close(lr.sv[i]);
            }
            if (!lr.done && a[0] >= 0)
                close(a[0]);
        }
        /* the loop ended between the refusal and the poll that makes the change: its descriptors counted. Then the
           descriptors a loop holds after the change, beside those of a loop born on epoll. */
        {
            ev_io w;
            int   a[2] = {-1, -1}, hits = 0, before = -1, noted = 0, held = -1, left = -1, born = -1, road = -1, left2 = -1;
            unsigned back = 0;
            ok = pipe(a) == 0;
            if (ok) {
                before = lf_open_fds();
                l      = lf_loop(EVBACKEND_IOURING);
                ok     = l != 0;
            } else
                l = 0;
            if (ok) {
                ev_io_init(&w, bz_cb, a[0], EV_READ);
                w.data = &hits;
                ev_io_start(l, &w);
                lf_set(LF_ENTER, EPERM, 0, 0);
                ev_run(l, EVRUN_NOWAIT); /* its poll's submission refused: noted, and no pass more */
                noted = l->backend_poll == iouring_poll_refused;
                held  = lf_open_fds() - before;
                ev_io_stop(l, &w);
            }
            lf_end(l);
            left = lf_open_fds() - before;
            snprintf(name, sizeof name, "an io_uring loop ended between the refusal and the poll that would make it an epoll loop (noted %d): it held its ring and its timerfd (%d descriptors), no epoll set yet, and ev_loop_destroy leaves none (%d; QB-1284)",
                     noted, held, left);
            OK(ok && noted && held == 2 && left == 0, name);

            l = ok ? lf_loop(EVBACKEND_EPOLL) : 0;
            if (l) {
                ev_io_init(&w, bz_cb, a[0], EV_READ);
                w.data = &hits;
                ev_io_start(l, &w);
                for (i = 0; i < 3; ++i)
                    ev_run(l, EVRUN_NOWAIT);
                born = lf_open_fds() - before;
                ev_io_stop(l, &w);
            }
            lf_end(l);
            l = ok ? lf_loop(EVBACKEND_IOURING) : 0;
            if (l) {
                ev_io_init(&w, bz_cb, a[0], EV_READ);
                w.data = &hits;
                ev_io_start(l, &w);
                lf_set(LF_ENTER, EPERM, 0, 0);
                for (i = 0; i < 3; ++i)
                    ev_run(l, EVRUN_NOWAIT);
                back = ev_backend(l);
                road = lf_open_fds() - before;
                ev_io_stop(l, &w);
            }
            lf_end(l);
            left2 = lf_open_fds() - before;
            snprintf(name, sizeof name, "an io_uring loop that became an epoll loop (backend %u) holds as many descriptors as a loop born on epoll (%d and %d), and ev_loop_destroy leaves none (%d; QB-1284)",
                     back, road, born, left2);
            OK(ok && back == EVBACKEND_EPOLL && born >= 1 && road == born && left2 == 0, name);
            if (a[0] >= 0) close(a[0]);
            if (a[1] >= 0) close(a[1]);
        }
#if EV_EMBED_ENABLE
        /* embedded in an epoll loop: the embedder watches the ring's descriptor, and moves to the epoll set's */
        {
            struct ev_loop *outer = ev_loop_new(EVBACKEND_EPOLL | EVFLAG_NOENV);
            ev_embed        emb;
            ev_tstamp       again = -1.;
            int             moved = 0;
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && outer && bz_watch(l, 2, 0);
            took = -1.;
            if (ok) {
                ev_embed_init(&emb, 0, l);
                ev_embed_start(outer, &emb);
                ev_run(outer, EVRUN_NOWAIT);
                lf_set(LF_ENTER, EPERM, 0, 0);
                took  = lf_told_within(outer, 0); /* through the ring: the poll armed before; its re-arming is refused */
                again = lf_told_within(outer, 0); /* through the epoll set, and the embedder's moved watcher */
                moved = emb.io.fd == (int) (uintptr_t) l->backend_fd;
                ev_embed_stop(outer, &emb);
            }
            snprintf(name, sizeof name, "io_uring_enter refused EPERM in a loop embedded in another: the embedded loop goes on as an epoll loop (backend %u), its embedder's watcher moves to the epoll set's descriptor (%d), and a pipe of the embedded loop is told through the embedder's passes, before (in %.3f s) and after (in %.3f s), no error (%d; QB-1284)",
                     l ? ev_backend(l) : 0, moved, took, again, rq_syserrs);
            OK(ok && ev_backend(l) == EVBACKEND_EPOLL && moved && took >= 0. && again >= 0. && rq_syserrs == 0, name);
            lf_end(l);
            if (outer)
                ev_loop_destroy(outer);
        }
#else
        --*expected;
        SKIP("io_uring_enter refused in a loop embedded in another", "ev_embed is not compiled in (EV_FEATURES)");
#endif
    }
#else
    SKIP("io_uring refused one of its calls once the loop is up", "io_uring, or epoll, is not compiled in");
#endif

#if EV_USE_LINUXAIO && !defined(ev_syscall)
    if (!aio_offered())
        SKIP("linux aio refused one of its calls once the loop is up", "the kernel is older than 4.19, or refuses io_setup a loop's fifteen events");
    else {
        *expected += 3;
        for (f = 0; f < 2; ++f) {
            int const kind   = f ? LF_AIO_GETEVENTS : LF_AIO_SUBMIT;
            int       active = -1, after = -2;
            l  = lf_loop(EVBACKEND_LINUXAIO);
            ok = l && ev_backend(l) == EVBACKEND_LINUXAIO && bz_watch(l, 3, 0);
            in_order = 0; took = -1.;
            if (ok) {
                ev_run(l, EVRUN_NOWAIT);
                active = l->activecnt;
                /* io_getevents is made at every blocking pass; io_submit when a descriptor told is armed again: the
                   first of the three writes below is let through, the second refused */
                lf_set(kind, lf_filters[f].error, f ? 2 : 1, 0);
                in_order = lf_timers_in_order(l);
                if (f) /* before the pipe is written: once it is readable, every pass finds its event in the ring */
                    lf_pass_until_refused(l, kind);
                took     = lf_told_within(l, 0);
                for (i = 0; i < 2; ++i) {
                    ev_tstamp const more = lf_told_within(l, 0);
                    if (more < 0. || took < 0.)
                        took = -1.;
                    else if (more > took)
                        took = more;
                }
                lf_pass_until_refused(l, kind);
                after = l->activecnt;
            }
            snprintf(name, sizeof name, "linux aio's %s refused %s after %s: the loop goes on as an epoll loop (backend %u), its count of active watchers kept (%d, %d); six timers two milliseconds apart fire in order (%d), a pipe written three times is told each time (the slowest in %.3f s, the quiet ones %d time(s)), refused %d time(s), no error (%d; QB-1284)",
                     f ? "io_getevents" : "io_submit", lf_filters[f].name, f ? "two calls" : "one call", l ? ev_backend(l) : 0, active, after, in_order, took, ok ? bz_hits[1] + bz_hits[2] : -1, lf_given[kind], rq_syserrs);
            OK(ok && ev_backend(l) == EVBACKEND_EPOLL && active == after && in_order && took >= 0. && bz_hits[1] + bz_hits[2] == 0 && lf_given[kind] == 1 && rq_syserrs == 0, name);
            lf_end(l);
        }
        {
            ev_timer t;
            struct waited w = {0, 0, 0};
            while (waited_again(&w)) {
                l  = lf_loop(EVBACKEND_LINUXAIO);
                ok = l && ev_backend(l) == EVBACKEND_LINUXAIO && bz_watch(l, 1, 0);
                if (ok) {
                    lf_set(LF_AIO_GETEVENTS, EFAULT, 0, 1);
                    ev_now_update(l);
                    ev_timer_init(&t, rq_tick_cb, 0.005, 0.); ev_timer_start(l, &t);
                    wait_for(&t);
                    ev_run(l, EVRUN_ONCE);
                    ev_timer_stop(l, &t);
                }
                snprintf(name, sizeof name, "linux aio's io_getevents fails EFAULT once, an errno the call has: an error as it was (ev_syserr %d time(s), \"%s\", errno %d), and the loop is a linux aio loop still (backend %u; QB-1284)",
                         rq_syserrs, rq_syserr_last, bz_syserr_errno, l ? ev_backend(l) : 0);
                waited_ok(&w, ok && rq_syserrs == 1 && !strcmp(rq_syserr_last, "(libev) linuxaio io_getevents") && bz_syserr_errno == EFAULT && ev_backend(l) == EVBACKEND_LINUXAIO, name);
                lf_end(l);
            }
        }
    }
#else
    SKIP("linux aio refused one of its calls once the loop is up", EV_USE_LINUXAIO ? "ev.c makes linux aio's calls through its own asm block in this build: the wrapper does not see them" : "linux aio is not compiled in");
#endif

    /* the realtime timerfd across ev_loop_fork, the child unable to make it again or to arm it (Huly QB-1284): the
       fork's own wake found the arming refused and took a reference back for a watcher that was not started -- the
       loop's count of active watchers one too high for good, and a run that never ended. The loop is left as one that
       never had a timerfd: its count as before the fork, none once its periodic is stopped. */
    if ((env_flags() & EVFLAG_NOTIMERFD) || !host_makes_timerfd())
        SKIP("the realtime timerfd not made again after a fork", "LIBEV_FLAGS declines the timerfd, or the host makes none");
    else {
        static const struct { int create; int error; const char *what; } rows[] = {
            {1, EPERM, "timerfd_create refused EPERM"}, {1, ENOSYS, "timerfd_create refused ENOSYS"}, {1, EMFILE, "timerfd_create refused EMFILE"},
            {0, EPERM, "its arming refused EPERM"},     {0, ENOSYS, "its arming refused ENOSYS"},     {0, EMFILE, "its arming refused EMFILE"}};
        size_t r;
        *expected += (int) (sizeof rows / sizeof rows[0]);
        for (r = 0; r < sizeof rows / sizeof rows[0]; ++r) {
            ev_periodic per;
            int         had = -3, fd = -3, active = -1, cnt = -1, cnt_after = -2, cnt_end = -2;
            l = ev_loop_new(EVBACKEND_EPOLL | EVFLAG_NOENV);
            if (l) {
                ev_periodic_init(&per, per_cb, ev_now(l) + 3600., 0., 0);
                ev_periodic_start(l, &per);
                had = l->timerfd;
                cnt = l->activecnt;
                if (rows[r].create) tfc_errno = rows[r].error; else tfs_errno = rows[r].error;
                ev_loop_fork(l);
                ev_run(l, EVRUN_NOWAIT);
                ev_run(l, EVRUN_NOWAIT);
                tfc_errno = tfs_errno = 0;
                fd        = l->timerfd;
                active    = ev_is_active(&l->timerfd_w);
                cnt_after = l->activecnt;
                ev_periodic_stop(l, &per);
                cnt_end = l->activecnt;
                ev_loop_destroy(l);
            }
            snprintf(name, sizeof name, "ev_loop_fork with %s in the child: the loop has no timerfd (it had descriptor %d; now %d, its watcher active %d), its count of active watchers is what it was (%d, %d), and none once its periodic is stopped (%d): its run ends (QB-1284)",
                     rows[r].what, had, fd, active, cnt, cnt_after, cnt_end);
            OK(had >= 0 && fd == -1 && active == 0 && cnt == cnt_after && cnt_end == 0, name);
        }
    }

    /* the realtime timerfd: its arming refused at a wake, the loop up and counting on it */
    if ((env_flags() & EVFLAG_NOTIMERFD) || !host_makes_timerfd())
        SKIP("the realtime timerfd refused its arming once the loop is up", "LIBEV_FLAGS declines the timerfd, or the host makes none");
    else {
        ev_periodic per;
        int         before = -3, fd = -3, active = -1, cnt = -1, cnt_after = -2;
        *expected += 1;
        rq_waittime = -1.;
        l           = ev_loop_new(EVBACKEND_EPOLL | EVFLAG_NOENV);
        if (l) {
            ev_periodic_init(&per, per_cb, ev_now(l) + 3600., 0., 0);
            ev_periodic_start(l, &per);
            before    = l->timerfd;
            cnt       = l->activecnt;
            tfs_errno = EPERM;
            ev_feed_event(l, &l->timerfd_w, EV_CUSTOM); /* a wake: the wall clock set, or its own deadline */
            ev_run(l, EVRUN_NOWAIT);
            tfs_errno       = 0;
            fd              = l->timerfd;
            active          = ev_is_active(&l->timerfd_w);
            cnt_after       = l->activecnt;
            l->backend_poll = rq_record_poll;
            ev_run(l, EVRUN_ONCE);
            ev_periodic_stop(l, &per);
            ev_loop_destroy(l);
        }
        snprintf(name, sizeof name, "the realtime timerfd armed as the loop came up (descriptor %d) and refused its arming EPERM at a later wake: the loop has none from there on (its descriptor %d, its watcher active %d, active watchers %d then %d), and a blocking pass over a periodic an hour away asks its backend for %.3f s (QB-1284)",
                 before, fd, active, cnt, cnt_after, rq_waittime);
        OK(before >= 0 && fd == -1 && active == 0 && cnt == cnt_after && rq_waittime > 0. && rq_waittime <= MAX_BLOCKTIME, name);
    }
}

/* ---- io_uring: the entry that asks for the backlog is refused (Huly QB-1284) ----
   More completions at once than the queue holds: the kernel keeps the rest, and gives them when the loop enters it for
   them (IORING_ENTER_GETEVENTS). That entry's answer was not read. Refused -- the one form of the call a filter can
   tell apart --, with handlers that stop their watchers (nothing is submitted again that would meet a refusal): the
   backlog stayed in the kernel, the ring's descriptor stayed readable, and the blocking pass went round until its
   deadline, pass after pass: 128 of the descriptors told for good and a processor burnt. The refusal is noted there as
   anywhere, the pass ends, and the loop goes on as an epoll loop: every descriptor still watched is armed again and
   told. One second of blocking passes: every descriptor told, the backend, and the passes made for it with their calls
   to the kernel -- poll, io_uring_enter, epoll_pwait2, epoll_wait --: some tens, where a loop that goes round makes them
   by the hundred thousand. The processor time is printed, not judged: on a loaded host one count took from 0.0001 s to
   0.07 s of it, now and then the end of the refused ring alone 0.03 s. */
static int  gb_told;
static void gb_cb(struct ev_loop *l, ev_io *w, int r) { (void) r; ++gb_told; ev_io_stop(l, w); }
static void getevents_refused_group(void *p) {
    int *const expected = (int *) p;
    static const int sizes[] = {129, 300, 1000};
    static const struct { int error; const char *name; } answers[] = {{0, "let through"}, {EPERM, "refused EPERM"}, {ENOSYS, "refused ENOSYS"}};
    struct rlimit rl;
    size_t        s, a;
    char          name[420];

    if (!host_gives_iouring()) {
        SKIP("io_uring: the entry that asks for the backlog refused", "the kernel, or a filter, gives no ring here");
        return;
    }
    for (s = 0; s < sizeof sizes / sizeof sizes[0]; ++s)
        for (a = 0; a < sizeof answers / sizeof answers[0]; ++a) {
            int const        n = sizes[s];
            struct ev_loop  *l;
            ev_io           *ws;
            int             *fds, i, made = 0;
            ev_timer         t;
            struct timespec  c0, c1;
            ev_tstamp        began;
            double           cpu = -1.;
            unsigned         back = 0;
            int              calls = 0; /* and passes */
            snprintf(name, sizeof name, "io_uring: %d ready descriptors whose handlers stop their watchers, the entry that asks for the backlog %s", n, answers[a].name);
            if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || (rlim_t) (2 * n + 64) > rl.rlim_cur) {
                SKIP(name, "not enough descriptors");
                continue;
            }
            ++*expected;
            l   = lf_loop(EVBACKEND_IOURING);
            ws  = (ev_io *) calloc((size_t) n, sizeof *ws);
            fds = (int *) calloc((size_t) (2 * n), sizeof *fds);
            for (i = 0; l && ws && fds && i < n && pipe(fds + 2 * i) == 0 && write(fds[2 * i + 1], "x", 1) == 1; ++i) {
                ev_io_init(&ws[i], gb_cb, fds[2 * i], EV_READ);
                ev_io_start(l, &ws[i]);
                ++made;
            }
            gb_told = 0;
            if (made == n) {
                if (answers[a].error)
                    lf_set(LF_GETEVENTS, answers[a].error, 0, 0);
                lf_set(LF_POLL, EPERM, 1 << 30, 0); /* these four are let through: their calls are counted */
                lf_set(LF_ENTER, EPERM, 1 << 30, 0);
                lf_set(LF_PWAIT2, EPERM, 1 << 30, 0);
                lf_set(LF_EPOLL_WAIT, EPERM, 1 << 30, 0);
                ev_now_update(l);
                ev_timer_init(&t, rq_tick_cb, 1., 0.); ev_timer_start(l, &t);
                rq_ticks = 0;
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c0);
                for (began = ev_time(); gb_told < n && !rq_ticks && ev_time() - began < 3.; ++calls)
                    ev_run(l, EVRUN_ONCE);
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1);
                cpu  = (double) (c1.tv_sec - c0.tv_sec) + (double) (c1.tv_nsec - c0.tv_nsec) * 1e-9;
                back = ev_backend(l);
                ev_timer_stop(l, &t);
            }
            calls += lf_seen[LF_POLL] + lf_seen[LF_ENTER] + lf_seen[LF_PWAIT2] + lf_seen[LF_EPOLL_WAIT];
            printf("        %d descriptors, the entry %s: %d told, backend %u, %d pass(es) and call(s), %.4f s of processor time, refused %d time(s), %d error(s)\n",
                   n, answers[a].name, gb_told, back, calls, cpu, answers[a].error ? lf_given[LF_GETEVENTS] : 0, rq_syserrs);
            OK(made == n && gb_told == n && calls >= 1 && calls <= 200 && rq_syserrs == 0
                   && back == (answers[a].error ? (unsigned) EVBACKEND_EPOLL : (unsigned) EVBACKEND_IOURING)
                   && (answers[a].error ? lf_given[LF_GETEVENTS] >= 1 : 1),
               name);
            for (i = 0; i < made; ++i) {
                ev_io_stop(l, &ws[i]);
                close(fds[2 * i]);
                close(fds[2 * i + 1]);
            }
            lf_end(l);
            free(ws);
            free(fds);
        }

    /* the same entry refused in a pass whose completions tell nothing: 300 quiet descriptors stopped at once -- a
       removal each and the poll it cancels, more than the queue holds, none of them for a watcher -- under a blocking
       pass over a 0.2 s timer. The refusal is noted and that pass ends; where it went on, the ring stayed readable and
       nothing told ended the wait: the entry asked again, refused, for the whole of the timer's time. Told by the count
       of the refusals, which no load moves. */
    for (a = 1; a < sizeof answers / sizeof answers[0]; ++a) {
        struct ev_loop *l;
        ev_timer        t;
        ev_tstamp       began = 0., took = -1.;
        int             ok, i;
        size_t          at;
        struct waited   w = {0, 0, 0};
        snprintf(name, sizeof name, "io_uring: 300 descriptors stopped at once, the entry that asks for the backlog %s in the blocking pass that follows", answers[a].name);
        at = strlen(name);
        if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || rl.rlim_cur < 2 * 300 + 64) {
            SKIP(name, "not enough descriptors");
            continue;
        }
        ++*expected;
        while (waited_again(&w)) {
            l  = lf_loop(EVBACKEND_IOURING);
            ok = l && bz_watch(l, 300, 0);
            if (ok) {
                ev_run(l, EVRUN_NOWAIT); /* their polls in flight */
                for (i = 0; i < 300; ++i)
                    ev_io_stop(l, &bz_w[i]);
                lf_set(LF_GETEVENTS, answers[a].error, 0, 0);
                rq_ticks = 0;
                began = ev_time();
                ev_now_update(l);
                ev_timer_init(&t, rq_tick_cb, 0.2, 0.); ev_timer_start(l, &t);
                wait_for(&t);
                while (!rq_ticks && ev_time() - began < 3.)
                    ev_run(l, EVRUN_ONCE);
                took = ev_time() - began;
                ev_timer_stop(l, &t);
            }
            snprintf(name + at, sizeof name - at, ": refused %d time(s), the loop goes on as an epoll loop (backend %u) and its 0.2 s timer fires (%.3f s, %d time(s)), no error (%d; QB-1284)",
                     lf_given[LF_GETEVENTS], l ? ev_backend(l) : 0, took, rq_ticks, rq_syserrs);
            waited_ok(&w, ok && lf_given[LF_GETEVENTS] == 1 && ev_backend(l) == EVBACKEND_EPOLL && rq_ticks == 1 && took >= 0.19 && rq_syserrs == 0, name);
            lf_end(l);
        }
    }

    /* the two refusals in one submission: refused EBUSY, as Linux 5.5 to 5.12 answer while the queue is full, it reads the
       queue and asks for the backlog, and that entry is refused. The change is noted there and leaves nothing to
       submit: the submission is not made again -- it was, over an empty ring: the kernel took none, an error --, and
       the loop goes on as an epoll loop. In a blocking pass's own submission, under a reify whose flush it is, and with
       a queue that held nothing. Every ready descriptor is told, and the 0.2 s timer fires. A blocking pass asks for the
       backlog once more before it ends, refused again: two refusals at most. */
    {
        static const struct { const char *where; unsigned long long plan; int ready, quiet; } shapes[] = {
            {"in a blocking pass's own submission", 1ULL << 3, 191, 8},
            {"under a reify over 300 ready descriptors", 1ULL << 3, 300, 0},
            {"with nothing in the queue to read", 1ULL << 0, 0, 1},
        };
        for (s = 0; s < sizeof shapes / sizeof shapes[0]; ++s)
            for (a = 1; a < sizeof answers / sizeof answers[0]; ++a) {
                struct waited w = {0, 0, 0};
                size_t        at;
                snprintf(name, sizeof name, "io_uring: a submission refused EBUSY %s, then the entry that asks for the backlog %s", shapes[s].where, answers[a].name);
                at = strlen(name);
                if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || rl.rlim_cur < 2 * 300 + 64) {
                    SKIP(name, "not enough descriptors");
                    continue;
                }
                ++*expected;
                while (waited_again(&w)) {
                    struct ev_loop *l     = lf_loop(EVBACKEND_IOURING);
                    int const       ready = shapes[s].ready == 191 && l ? 192 - (int) l->iouring_to_submit : shapes[s].ready;
                    int const       ok    = l && bz_watch(l, ready, 1) && bz_watch(l, shapes[s].quiet, 0);
                    ev_timer        t;
                    ev_tstamp       began = 0., took = -1.;
                    int             least = -1;
                    if (ok) {
                        lf_set(LF_GETEVENTS, answers[a].error, 0, 0);
                        bz_plan(shapes[s].plan);
                        rq_ticks = 0;
                        began    = ev_time();
                        ev_now_update(l);
                        ev_timer_init(&t, rq_tick_cb, 0.2, 0.); ev_timer_start(l, &t);
                        wait_for(&t);
                        while (!rq_ticks && ev_time() - began < 3.)
                            ev_run(l, EVRUN_ONCE);
                        took = ev_time() - began;
                        ev_timer_stop(l, &t);
                        least = ready ? bz_least(0, ready) : 1;
                    }
                    snprintf(name + at, sizeof name - at, " (%d and %d refusal(s)): the loop goes on as an epoll loop (backend %u), its ready descriptors told (the least: %d), its 0.2 s timer fired (%.3f s, %d time(s)), no error (%d; QB-1284)",
                             ur_busy_given, lf_given[LF_GETEVENTS], l ? ev_backend(l) : 0, least, took, rq_ticks, rq_syserrs);
                    waited_ok(&w, ok && ur_busy_given == 1 && lf_given[LF_GETEVENTS] >= 1 && lf_given[LF_GETEVENTS] <= 2 && ev_backend(l) == EVBACKEND_EPOLL && least >= 1 && rq_ticks == 1 && took >= 0.19 && rq_syserrs == 0, name);
                    bz_plan(0);
                    lf_end(l);
                }
            }
    }

    /* an errno of the call's own, one member of each list no other case holds, planted once: the error it was, and
       the loop on its backend still */
    {
        static const struct { int kind, error; unsigned backend; const char *call, *said; } own[] = {
#if EV_USE_EPOLL_PWAIT2
            {LF_PWAIT2, EINVAL, EVBACKEND_EPOLL, "epoll_pwait2 fails EINVAL", "(libev) epoll_wait"},
            {LF_PWAIT2, EFAULT, EVBACKEND_EPOLL, "epoll_pwait2 fails EFAULT", "(libev) epoll_wait"},
#endif
            {LF_ENTER, ENOMEM, EVBACKEND_IOURING, "io_uring_enter fails ENOMEM", "(libev) io_uring_enter (submit)"},
            {LF_ENTER, EFAULT, EVBACKEND_IOURING, "io_uring_enter fails EFAULT", "(libev) io_uring_enter (submit)"},
            {LF_RING_TFD, EFAULT, EVBACKEND_IOURING, "the arming of io_uring's timerfd fails EFAULT", "(libev) io_uring timerfd_settime"},
#if EV_USE_LINUXAIO && !defined(ev_syscall)
            {LF_AIO_SUBMIT, EFAULT, EVBACKEND_LINUXAIO, "linux aio's io_submit fails EFAULT", "(libev) linuxaio io_submit"},
            {LF_AIO_GETEVENTS, EINVAL, EVBACKEND_LINUXAIO, "linux aio's io_getevents fails EINVAL", "(libev) linuxaio io_getevents"},
#endif
        };
        for (s = 0; s < sizeof own / sizeof own[0]; ++s) {
            struct waited w = {0, 0, 0};
            while (waited_again(&w)) {
                struct ev_loop *l  = lf_loop(own[s].backend);
                int const       ok = l && ev_backend(l) == own[s].backend && (own[s].kind != LF_PWAIT2 || host_gives_epoll_pwait2()) && bz_watch(l, 1, 0);
                ev_timer        t;
                if (!ok) {
                    *expected -= w.tries != 0; /* counted at a try that was lost */
                    SKIP(own[s].call, "no such loop, or no such call, here");
                    lf_end(l);
                    break;
                }
                *expected += w.tries == 0;
                lf_set(own[s].kind, own[s].error, 0, 1);
                ev_now_update(l);
                ev_timer_init(&t, rq_tick_cb, 0.005, 0.); ev_timer_start(l, &t);
                wait_for(&t);
                ev_run(l, EVRUN_ONCE);
                ev_timer_stop(l, &t);
                snprintf(name, sizeof name, "%s once, an errno the call has: an error as it was (ev_syserr %d time(s), \"%s\", errno %d), the loop on its backend still (%u; QB-1284)",
                         own[s].call, rq_syserrs, rq_syserr_last, bz_syserr_errno, ev_backend(l));
                waited_ok(&w, rq_syserrs == 1 && !strcmp(rq_syserr_last, own[s].said) && bz_syserr_errno == own[s].error && ev_backend(l) == own[s].backend, name);
                lf_end(l);
            }
        }
    }
    /* io_uring: the timerfd expires before the pass's deadline -- armed for an earlier pass's, 10 ms away, under a pass
       that waits 60 ms -- and its arming again is refused: noted there, the pass ends, and the 60 ms timer fires under
       the epoll loop the loop has become */
    {
        struct waited w = {0, 0, 0};
        while (waited_again(&w)) {
            struct ev_loop *l = lf_loop(EVBACKEND_IOURING);
            ev_timer        early, late;
            ev_tstamp       began = 0., took = -1.;
            int             ok    = l && bz_watch(l, 1, 1);
            *expected += w.tries == 0;
            if (ok) {
                ev_now_update(l);
                ev_timer_init(&early, rq_tick_cb, 0.01, 0.); ev_timer_start(l, &early);
                wait_for(&early);
                ev_run(l, EVRUN_ONCE); /* the ready pipe ends it at once; the timerfd is armed for the 10 ms */
                ev_timer_stop(l, &early);
                ev_io_stop(l, &bz_w[0]);
                rq_ticks = 0;
                began = ev_time();
                ev_now_update(l);
                ev_timer_init(&late, rq_tick_cb, 0.06, 0.); ev_timer_start(l, &late);
                lf_set(LF_RING_TFD, EPERM, 0, 0);
                wait_again_for(&late); /* a host that wakes the thread 50 ms late leaves nothing to arm the timerfd for */
                while (!rq_ticks && ev_time() - began < 2.)
                    ev_run(l, EVRUN_ONCE);
                took = ev_time() - began;
                ev_timer_stop(l, &late);
            }
            snprintf(name, sizeof name, "io_uring: the timerfd expires before the pass's deadline and its arming again is refused EPERM (%d refusal(s)): the loop goes on as an epoll loop (backend %u) and the 60 ms timer fires in its time (%.3f s, %d time(s)), no error (%d; QB-1284)",
                     lf_given[LF_RING_TFD], l ? ev_backend(l) : 0, took, rq_ticks, rq_syserrs);
            waited_ok(&w, ok && lf_given[LF_RING_TFD] == 1 && ev_backend(l) == EVBACKEND_EPOLL && rq_ticks == 1 && took >= 0.05 && rq_syserrs == 0, name);
            lf_end(l);
        }
    }

    /* epoll: an event of a descriptor out of range, first in a wait -- a foreign or corrupted one --, is passed over,
       and the event after it in the same wait is told in that pass */
    {
        struct ev_loop *l  = lf_loop(EVBACKEND_EPOLL);
        int const       ok = l && bz_watch(l, 1, 1);
        int             first = -1, second = -1;
        ++*expected;
        if (ok) {
            ev_run(l, EVRUN_NOWAIT);
            first      = bz_hits[0];
            ew_foreign = 1;
            ev_run(l, EVRUN_NOWAIT);
            second = bz_hits[0];
        }
        snprintf(name, sizeof name, "epoll: an event of a descriptor out of range comes first in a wait (given: %d): the ready descriptor after it is told in that same pass (%d time(s) before, %d after), no error (%d; QB-1284)",
                 ok && !ew_foreign, first, second, rq_syserrs);
        OK(ok && !ew_foreign && first == 1 && second == 2 && rq_syserrs == 0, name);
        ew_foreign = 0;
        lf_end(l);
    }

    /* a refused call is met wherever the backend makes it: poll(2) on the ring at a blocking pass with nothing in the
       queue ended the process; the loop goes on as an epoll loop */
    for (a = 1; a < sizeof answers / sizeof answers[0]; ++a) {
        struct waited w = {0, 0, 0};
        while (waited_again(&w)) {
            struct ev_loop *l    = lf_loop(EVBACKEND_IOURING);
            int const       ok   = l && bz_watch(l, 1, 0);
            ev_tstamp       took = -1.;
            *expected += w.tries == 0;
            if (ok) {
                ev_run(l, EVRUN_NOWAIT);
                lf_set(LF_POLL, answers[a].error, 0, 0);
                (void) rq_timer_fires(l, 1); /* blocking passes over a 20 ms timer, nothing in the queue: poll(2) is made */
                took = lf_told_within(l, 0);
            }
            snprintf(name, sizeof name, "io_uring: poll(2) on the ring %s at a blocking pass: the loop goes on as an epoll loop (backend %u), a pipe written is told (in %.3f s), refused %d time(s), no error (%d; QB-1284)",
                     answers[a].name, l ? ev_backend(l) : 0, took, lf_given[LF_POLL], rq_syserrs);
            waited_ok(&w, ok && ev_backend(l) == EVBACKEND_EPOLL && took >= 0. && lf_given[LF_POLL] == 1 && rq_syserrs == 0, name);
            lf_end(l);
        }
    }
#if EV_USE_LINUXAIO && !defined(ev_syscall)
    if (!aio_offered())
        SKIP("linux aio: io_setup refused in a forked child, and its question interrupted without end", "the kernel is older than 4.19, or refuses io_setup a loop's fifteen events");
    else {
        struct ev_loop *l;
        int             left;
        /* the child of a linux aio loop that gets no context goes on as an epoll loop: it ended the process */
        for (a = 1; a < sizeof answers / sizeof answers[0]; ++a) {
            int       active = -1, ok;
            ev_tstamp took = -1.;
            ++*expected;
            l  = lf_loop(EVBACKEND_LINUXAIO);
            ok = l && ev_backend(l) == EVBACKEND_LINUXAIO && bz_watch(l, 2, 0);
            ep_sets = -1;
            if (ok) {
                ev_run(l, EVRUN_NOWAIT);
                active = l->activecnt;
                ep_sets = 0;
                lf_set(LF_AIO_SETUP, answers[a].error, 0, 0);
                ev_loop_fork(l);
                took = lf_told_within(l, 1);
            }
            snprintf(name, sizeof name, "linux aio: io_setup %s in the child of ev_loop_fork: the loop goes on as an epoll loop (backend %u), one set made for it (%d), its count of active watchers kept (%d, %d), a pipe written is told (in %.3f s), no error (%d; QB-1284)",
                     answers[a].name, l ? ev_backend(l) : 0, ep_sets, active, l ? l->activecnt : -2, took, rq_syserrs);
            OK(ok && ev_backend(l) == EVBACKEND_EPOLL && ep_sets == 1 && active == l->activecnt && took >= 0. && rq_syserrs == 0, name);
            lf_end(l);
        }
        /* the backend's question as a loop comes up, interrupted without end -- a filter that answers EINTR --: asked
           a bounded number of times, then the loop takes the next backend; its creation never returned */
        ++*expected;
        aio_asked_interrupted = 1 << 30;
        l                     = ev_loop_new(EVBACKEND_LINUXAIO | EVBACKEND_EPOLL | EVFLAG_NOENV);
        left                  = aio_asked_interrupted;
        aio_asked_interrupted = 0;
        snprintf(name, sizeof name, "linux aio: its question interrupted without end as the loop comes up is asked %d times, then the loop takes epoll (backend %u; QB-1284)",
                 (1 << 30) - left, l ? ev_backend(l) : 0);
        OK(l && ev_backend(l) == EVBACKEND_EPOLL && (1 << 30) - left <= 16, name);
        if (l)
            ev_loop_destroy(l);
    }
#endif
}

/* The groups whose loops are made with ev_loop_new(EVFLAG_AUTO) -- io_uring loops under LIBEV_FLAGS=128 --: the
   environment's probe, the timerfd's two groups and inotify's, run on a thread of their own (on_own_thread). */
static void auto_loop_groups(void *p) {
    int *const expected = (int *) p;
    int        r, env_loop;
    env_loop = env_loop_comes_up();
    if (!env_loop && noenv_loop_comes_up())
        SKIP("the timerfd and inotify groups", "LIBEV_FLAGS asks a backend this host cannot give: no loop comes up");
    else if (!env_loop) {
        *expected += 1;
        OK(0, "a loop comes up on this host, the environment left aside");
    }

    if (env_loop) {
        r = reschedules_on_wake(0.);
        if (r < 0 && (env_flags() & EVFLAG_NOTIMERFD))
            SKIP("the timerfd's wake", "LIBEV_FLAGS declines it: EVFLAG_NOTIMERFD");
        else if (r < 0 && host_makes_timerfd()) {
            *expected += 1;
            OK(0, "the host makes a timerfd, yet a loop with a periodic runs without one");
        } else if (r < 0)
            SKIP("the timerfd's wake", EV_USE_TIMERFD ? "timerfd_create refused on this host" : "the timerfd is not compiled in");
        else {
            *expected += 4;
            OK(r == 0, "the timerfd wakes with no wall-clock change: the rescheduler is not asked again (QB-1055)");
            OK(reschedules_on_wake(10.) == 1, "control: the timerfd wakes after a 10 s wall-clock jump: the periodics are recomputed");
            {
                struct waited control = {0, 0, 0}, w = {0, 0, 0};
                while (waited_again(&control)) {
                    r = fires_after_wake(0);
                    waited_ok(&control, r == 1, "control: an interval periodic due 50 ms in fires on the pass after its deadline");
                }
                while (waited_again(&w)) {
                    r = fires_after_wake(1);
                    waited_ok(&w, r == 1, "the same periodic, with the timerfd waking before that pass and no clock change: it still fires (QB-1055)");
                }
            }
        }
    }

    if (env_loop) {
        unsigned count = 0;
        r = nowait_polls(0, 0, &count);
        if (r < 0 && (env_flags() & EVFLAG_NOTIMERFD))
            SKIP("the timerfd is the loop's own", "LIBEV_FLAGS declines it: EVFLAG_NOTIMERFD");
        else if (r < 0 && host_makes_timerfd()) {
            *expected += 1;
            OK(0, "the host makes a timerfd, yet a loop with a periodic runs without one (its polls)");
        } else if (r < 0)
            SKIP("the timerfd is the loop's own", EV_USE_TIMERFD ? "timerfd_create refused on this host" : "the timerfd is not compiled in");
        else {
            int    due = 0, polled = -1, next = 0, calls;
            double slept = 0.;
            *expected += 8;
            OK(count == 0, "a periodic's timerfd is not an fd the embedder polls for: ev_io_count reads 0 (QB-1277)");
            OK(r == 0, "a hundred NOWAIT passes over a far periodic make no backend poll (QB-1277: one each)");
            OK(nowait_polls(1, 0, &count) == 0 && count == 0, "the periodic stopped, its timerfd still open: no poll and a count of 0 (QB-1277)");
            OK(nowait_polls(0, 1, &count) == 100 && count == 1, "beside a quiet pipe every NOWAIT pass still polls, and the pipe alone counts (QB-1277: the timerfd with it)");
            r = blocking_pass_sees_timerfd(&slept);
            OK(r == 1 && slept < 1.0, "a blocking pass is still woken by the timerfd turning readable, and runs its callback (50 ms in, a 2 s guard)");
            calls = nowait_pass_sees_jump(&due, &polled, &next);
            OK(due, "after a wall-clock read a second old, ev_timer_next names the next read as due (QB-1277)");
            OK(calls == 1 && polled == 0, "the NOWAIT pass made at that read sees a 10 s jump and reschedules, with no backend poll (QB-1277)");
            OK(next, "and the next read is half a second on");
        }
    }

    if (env_loop) {
        struct infy_result ir = infy_lifecycle();
        if (!ir.ran && !ir.no_file && !(env_flags() & EVFLAG_NOINOTIFY) && host_makes_inotify()) {
            printf("  NOTE  the inotify fd's watcher: the loop made none where the host makes one, asked again\n");
            ir = infy_lifecycle(); /* should an instance have been freed meanwhile */
        }
        if (!ir.ran && ir.no_file)
            SKIP("the inotify fd's watcher", "its two files could not be made under /tmp");
        else if (!ir.ran && (env_flags() & EVFLAG_NOINOTIFY))
            SKIP("the inotify fd's watcher", "LIBEV_FLAGS declines it: EVFLAG_NOINOTIFY");
        else if (!ir.ran && host_makes_inotify()) {
            *expected += 1;
            OK(0, "the host makes an inotify fd, yet a loop's ev_stat runs without one");
        } else if (!ir.ran)
            SKIP("the inotify fd's watcher", EV_USE_INOTIFY && EV_STAT_ENABLE ? "inotify refused on this host: ev_stat polls, nothing to measure" : "inotify is not compiled in");
        else {
            *expected += 9;
            OK(ir.watched, "an ev_stat on a local file: the inotify fd's watcher runs and counts in ev_io_count");
            OK(ir.delivered, "and a change of the file reaches its callback through NOWAIT passes, by that fd alone");
            OK(ir.stopped, "the last ev_stat stopped: the watcher is stopped and ev_io_count reads 0 (QB-1277: 1, for the life of the loop)");
            OK(ir.no_poll, "a hundred NOWAIT passes beside a far timer then make no backend poll (QB-1277: one each)");
            OK(ir.balanced, "start and stop keep the referenced count where it was: the watcher never keeps the loop alive");
            OK(ir.stale_quiet, "events queued for a removed watch, read when the next ev_stat restarts the watcher, call nobody");
            OK(ir.restarted, "the next ev_stat restarts the watcher, and its own change is delivered");
            OK(ir.fork_kept, "infy_fork with a watch: a new fd, the watcher running, a change still delivered");
            OK(ir.fork_idle, "infy_fork with no watch left: the watcher stays stopped, the count balanced");
        }
    }
}

/* ---- the default loop's second life, whatever its first left (Huly QB-1284) ----
   The default loop's structure is static, and only loop_init's own list of fields was set again when it was made
   anew. test-loops holds three lives to one another through the public interface; the roads it cannot take are here,
   each in a process of its own: the structure filled with 0xa5 between the two, so that a field no list names cannot
   be left -- one read as it was left ends the process --; a first life whose backend's own watcher was gone before the
   destroy, the ring or the aio context refused in a pass, or no ring given again after a fork; and the realtime
   timerfd, whose watcher still read as started, so that the second life made none -- a wall clock set then was told
   after the whole wait -- and ev_loop_fork() stopped it by the first life's descriptor, out of the new loop's
   arrays. */
enum { SL_PLAIN, SL_FILLED, SL_RING_LOST, SL_NO_RING_AFTER_FORK, SL_AIO_LOST, SL_TIMERFD };
static unsigned int sl_flag;
static int          sl_road, sl_released, sl_acquired;
static void sl_io_cb(struct ev_loop *l, ev_io *w, int r) { (void) l; (void) r; ++*(int *) w->data; }
static void sl_timer_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) r; ++*(int *) w->data; }
static void sl_periodic_cb(struct ev_loop *l, ev_periodic *w, int r) { (void) l; (void) r; ++*(int *) w->data; }
static void sl_release_cb(struct ev_loop *l) EV_NOEXCEPT { sl_released += ev_userdata(l) == &sl_released; }
static void sl_acquire_cb(struct ev_loop *l) EV_NOEXCEPT { sl_acquired += ev_userdata(l) == &sl_released; }
/* 0: the second life is a loop just made; else what is not, in this order */
enum { SL_OK, SL_NO_LOOP, SL_ROAD_NOT_TAKEN, SL_COUNTS, SL_LEFT, SL_NOT_KEPT, SL_NO_TIMERFD, SL_TIMER, SL_NOT_CALLED, SL_UNTOLD, SL_NO_WAIT, SL_WHY };
static const char *const sl_why[SL_WHY] = {
    "", "a loop does not come up on this backend", "the first life did not take its road", "its counts are not 0 as it is made",
    "the first life's fork, pid, clock or interval is in it", "the user data or a callback the program set is gone",
    "it makes no realtime timerfd", "its run ends before its 20 ms timer, or untold",
    "the wait calls not the release and acquire callbacks kept, with the user data kept", "a pipe is not told after ev_loop_fork()",
    "its 20 ms timer's instant had passed as its run read the clock"};
static int sl_second_life(double *took) {
    struct ev_loop *d = ev_default_loop(sl_flag | EVFLAG_NOENV | EVFLAG_FORKCHECK);
    ev_io           w;
    ev_timer        t;
    ev_periodic     p;
    int             fds[2], hits = 0, fired = 0, i, r = SL_OK;
    if (!d || ev_backend(d) != sl_flag || pipe(fds) != 0)
        return SL_NO_LOOP;
    ev_io_init(&w, sl_io_cb, fds[0], EV_READ); w.data = &hits;
    ev_timer_init(&t, sl_timer_cb, 0.020, 0.); t.data = &fired;
    ev_periodic_init(&p, sl_periodic_cb, 0., 3600., 0); p.data = &fired;
    /* the first life */
    ev_run(d, EVRUN_NOWAIT);
    if (sl_road == SL_RING_LOST)
        lf_set(LF_ENTER, EPERM, 0, 0);
    if (sl_road == SL_AIO_LOST)
        lf_set(LF_AIO_SUBMIT, EPERM, 0, 0);
    if (sl_road == SL_NO_RING_AFTER_FORK) {
        mk_ring_errno = EPERM;
        ev_loop_fork(d);
    }
    if (sl_road == SL_TIMERFD)
        ev_periodic_start(d, &p);
    ev_io_start(d, &w);
    for (i = 0; i < 4; ++i)
        ev_run(d, EVRUN_NOWAIT);
    lf_clear();
    mk_ring_errno = 0;
    if ((sl_road == SL_RING_LOST || sl_road == SL_NO_RING_AFTER_FORK || sl_road == SL_AIO_LOST) && ev_backend(d) != EVBACKEND_EPOLL)
        return SL_ROAD_NOT_TAKEN;
    if (sl_road == SL_TIMERFD && (d->timerfd < 0 || !ev_is_active(&d->timerfd_w)))
        return SL_ROAD_NOT_TAKEN;
    ev_io_stop(d, &w);
    ev_periodic_stop(d, &p);
    ev_set_userdata(d, &sl_released);
    ev_set_loop_release_cb(d, sl_release_cb, sl_acquire_cb);
    ev_set_io_collect_interval(d, 1e-4);
    ev_loop_fork(d);
    ev_loop_destroy(d);
    if (sl_road == SL_FILLED) { /* all but the three the program set */
        memset(&default_loop_struct, 0xa5, sizeof default_loop_struct);
        default_loop_struct.userdata   = &sl_released;
        default_loop_struct.release_cb = sl_release_cb;
        default_loop_struct.acquire_cb = sl_acquire_cb;
    }
    sl_released = sl_acquired = 0;
    /* the second */
    d = ev_default_loop(sl_flag | EVFLAG_NOENV);
    if (!d || ev_backend(d) != sl_flag)
        return SL_NO_LOOP;
    if (d->activecnt != 0 || d->iocnt != 0 || d->loop_count != 0)
        r = SL_COUNTS;
    else if (d->postfork || d->curpid || d->io_blocktime != 0. || d->now_set || d->iofed)
        r = SL_LEFT;
    else if (ev_userdata(d) != &sl_released || d->release_cb != sl_release_cb || d->acquire_cb != sl_acquire_cb)
        r = SL_NOT_KEPT;
    if (sl_road == SL_TIMERFD) {
        ev_periodic_start(d, &p);
        if (!r && (d->timerfd < 0 || !ev_is_active(&d->timerfd_w) || d->timerfd_w.fd != d->timerfd))
            r = SL_NO_TIMERFD;
    }
    fired = 0;
    *took = get_clock(); /* before the loop's time, which the timer counts from, is read again */
    ev_now_update(d);
    ev_timer_start(d, &t);
    wait_for(&t);
    for (i = 0; i < 2 && !fired; ++i) /* a periodic keeps the run going: one pass at a time */
        ev_run(d, EVRUN_ONCE);
    *took = get_clock() - *took;
    nw_settle();
    if (!r && nw_lost)
        r = SL_NO_WAIT; /* the process that made this one makes another */
    if (!r && (fired != 1 || *took < 0.0195))
        r = SL_TIMER;
    if (!r && (sl_released < 1 || sl_released != sl_acquired))
        r = SL_NOT_CALLED;
    ev_loop_fork(d);
    ev_io_start(d, &w);
    ev_run(d, EVRUN_NOWAIT);
    hits = write(fds[1], "x", 1) == 1 ? 0 : -99;
    for (i = 0; i < 200 && hits < 1; ++i) {
        ev_run(d, EVRUN_NOWAIT);
        poll(0, 0, hits < 1 ? 1 : 0);
    }
    if (!r && hits < 1)
        r = SL_UNTOLD;
    return r;
}
static void sl_row(int *expected, const char *what, unsigned int flag, int road) {
    double took = 0.;
    int    r;
    char   name[320], ending[64];
    struct waited w = {0, 0, 0};
    sl_flag = flag;
    sl_road = road;
    *expected += 1;
    while (waited_again(&w)) {
        r       = run_isolated(sl_second_life, &took);
        nw_lost = r == SL_NO_WAIT; /* read there */
        snprintf(name, sizeof name, "the default loop made again after %s is a loop just made: no count left, a 20 ms timer waited for (%.1f ms) under the release and acquire callbacks and the user data the program set once, a pipe told after ev_loop_fork()%s%s (QB-1284)",
                 what, took * 1e3, r ? ": " : "", r == 0 ? "" : r == -6 ? "its process ended without a verdict" : r == -8 ? isolated_ending(ending, sizeof ending) : r < 0 ? "no process of its own" : sl_why[r]);
        waited_ok(&w, r == SL_OK, name);
    }
}
static void second_life_group(void *p) {
    int *const expected = (int *) p;
    int const  uring = host_gives_iouring(), aio = aio_offered();
    if (ev_supported_backends() & EVBACKEND_SELECT) sl_row(expected, "a select loop, its structure filled with 0xa5", EVBACKEND_SELECT, SL_FILLED);
    if (ev_supported_backends() & EVBACKEND_POLL) sl_row(expected, "a poll loop, its structure filled with 0xa5", EVBACKEND_POLL, SL_FILLED);
    if (ev_supported_backends() & EVBACKEND_EPOLL) {
        sl_row(expected, "an epoll loop", EVBACKEND_EPOLL, SL_PLAIN);
        sl_row(expected, "an epoll loop, its structure filled with 0xa5", EVBACKEND_EPOLL, SL_FILLED);
        sl_row(expected, "an epoll loop with a realtime timerfd", EVBACKEND_EPOLL, SL_TIMERFD);
    } else
        SKIP("the default loop made again after an epoll loop", "epoll is not compiled in");
    if (uring) {
        sl_row(expected, "an io_uring loop", EVBACKEND_IOURING, SL_PLAIN);
        sl_row(expected, "an io_uring loop, its structure filled with 0xa5", EVBACKEND_IOURING, SL_FILLED);
        sl_row(expected, "an io_uring loop whose ring was refused in a pass", EVBACKEND_IOURING, SL_RING_LOST);
        sl_row(expected, "an io_uring loop given no ring again after a fork", EVBACKEND_IOURING, SL_NO_RING_AFTER_FORK);
    } else
        SKIP("the default loop made again after an io_uring loop", "the kernel, or a filter, gives no ring here");
#if EV_USE_LINUXAIO
    if (aio) {
        sl_row(expected, "a linux aio loop", EVBACKEND_LINUXAIO, SL_PLAIN);
        sl_row(expected, "a linux aio loop, its structure filled with 0xa5", EVBACKEND_LINUXAIO, SL_FILLED);
#ifndef ev_syscall /* the size build makes io_submit through ev.c's asm block: nothing to refuse */
        sl_row(expected, "a linux aio loop whose io_submit was refused in a pass", EVBACKEND_LINUXAIO, SL_AIO_LOST);
#endif
    } else
        SKIP("the default loop made again after a linux aio loop", "the kernel is older than 4.19, or refuses io_setup a loop's fifteen events");
#else
    (void) aio;
#endif
}

/* ---- a wall clock set just after the loop read it (Huly QB-1284) ----
   The loop reads the wall clock every half second and adds the offset it had then to the monotonic clock in between.
   The timerfd told it of the jump at once, its callback read the new clock -- and the next pass, inside that half
   second, computed the old one again: a periodic the jump had made due was told at the end of the wait. The offset
   moves with the jump now, so that ev_now() is the new clock, a rescheduler is asked once -- not a second time when
   the clock is next read --, and a re-arm after ev_loop_fork() that meets the jump does the same. The machine's clock
   is not touched: the loop is made to have read one `jump` seconds away from it. */
static void wall_jump_row(int *expected, const char *what, double jump, int by_fork) {
    struct ev_loop *l = ev_loop_new(EVFLAG_AUTO);
    ev_periodic     due, asked;
    char            name[360];
    int             told, once, later, up;
    double          off;
    ev_periodic_init(&asked, per_cb, 0., 0., rs_cb);
    ev_periodic_start(l, &asked); /* makes the timerfd */
    up = ev_is_active(&l->timerfd_w);
    l->rtmn_diff -= jump;
    ev_now_update(l); /* what the loop reads until it is told */
    ev_periodic_init(&due, per_cb, ev_now(l) + (jump > 0. ? jump - 0.5 : 0.5), 0., 0);
    ev_periodic_start(l, &due);
    rs_calls = per_hits = 0;
    if (by_fork) {
        ev_loop_fork(l);
        ev_run(l, EVRUN_NOWAIT);
    } else
        timerfd_wakes(l);
    ev_run(l, EVRUN_NOWAIT);
    told = per_hits; once = rs_calls; off = ev_now(l) - ev_time();
    l->now_floor -= 1.; /* the next reading of the wall clock is due */
    ev_run(l, EVRUN_NOWAIT);
    later = rs_calls - once;
    ev_periodic_stop(l, &due);
    ev_periodic_stop(l, &asked);
    ev_loop_destroy(l);
    *expected += 1;
    snprintf(name, sizeof name, "the wall clock set 3 s %s, less than half a second after the loop read it: ev_now() is the new clock at the next pass (%+.3f s from it), a periodic due %s is told %d time(s), a rescheduler asked %d time(s), then %d more at the next reading (QB-1284)",
             what, off, jump > 0. ? "by it" : "half a second later on the old one", told, once, later);
    OK(up && off > -0.25 && off < 0.25 && told == (jump > 0.) && once == 1 && later == 0, name);
}
static void wall_jump_group(void *p) {
    int *const expected = (int *) p;
    wall_jump_row(expected, "forward", 3., 0);
    wall_jump_row(expected, "back", -3., 0);
    wall_jump_row(expected, "forward and met by the timerfd made again after ev_loop_fork()", 3., 1);
}

/* ---- a signal on a linux aio loop asked for a signalfd (Huly QB-1284) ----
   The kernel's aio poll asks a descriptor again from a thread of its own; a signalfd answers for the thread that asks,
   and no signal is pending there: the poll never completed, and no signal was ever told. The pipe serves such a loop,
   as it does where signalfd() is refused; an epoll loop keeps the signalfd it was asked for. */
#if EV_SIGNAL_ENABLE && EV_USE_SIGNALFD
static int  sg_hits;
static void sg_cb(struct ev_loop *l, ev_signal *w, int r) { (void) l; (void) w; (void) r; ++sg_hits; }
static int  sg_told_of_four(unsigned int flag, int *by_signalfd) {
    struct ev_loop *l = ev_loop_new(flag | EVFLAG_NOENV | EVFLAG_SIGNALFD);
    ev_signal       w;
    int             i, k, told = 0;
    if (!l || ev_backend(l) != flag) {
        if (l)
            ev_loop_destroy(l);
        return -1;
    }
    ev_signal_init(&w, sg_cb, SIGUSR1);
    ev_signal_start(l, &w);
    *by_signalfd = l->sigfd >= 0;
    for (i = 0; i < 4; ++i) {
        ev_run(l, EVRUN_NOWAIT);
        sg_hits = 0;
        raise(SIGUSR1);
        for (k = 0; k < 100 && !sg_hits; ++k) {
            ev_run(l, EVRUN_NOWAIT);
            if (!sg_hits)
                msleep(1);
        }
        told += sg_hits == 1;
    }
    signal(SIGUSR1, SIG_IGN); /* one never read ends nothing as the signalfd's mask is lifted */
    ev_signal_stop(l, &w);
    signal(SIGUSR1, SIG_DFL);
    ev_loop_destroy(l);
    return told;
}
#endif
static void signal_flag_group(void *p) {
    int *const expected = (int *) p;
#if EV_SIGNAL_ENABLE && EV_USE_SIGNALFD
    static const struct { unsigned int flag; const char *name; int signalfd; } on[] = {
        {EVBACKEND_EPOLL, "an epoll loop", 1}, {EVBACKEND_LINUXAIO, "a linux aio loop", 0}};
    size_t i;
    for (i = 0; i < sizeof on / sizeof on[0]; ++i) {
        char name[240];
        int  by = -1, told = sg_told_of_four(on[i].flag, &by);
        if (told < 0) {
            snprintf(name, sizeof name, "a signal on %s made with EVFLAG_SIGNALFD", on[i].name);
            SKIP(name, "no loop on this backend here");
            continue;
        }
        *expected += 1;
        snprintf(name, sizeof name, "a signal raised four times on %s made with EVFLAG_SIGNALFD is told %d time(s), through the %s (QB-1284)", on[i].name, told, by ? "signalfd" : "pipe");
        OK(told == 4 && by == on[i].signalfd, name);
    }
#else
    (void) expected;
    SKIP("a signal on a loop made with EVFLAG_SIGNALFD", "signalfd is not compiled in");
#endif
}

/* ---- a loop destroyed with its watchers started (Huly QB-1246, QB-1309) ----
   Each is left inactive, not pending, and off the loop's lists: io_uring and linux aio stop a watcher of their own while
   the loop is being destroyed, and that stop reads the lists whole where the loop's own checks are compiled in
   (linux-internals-verify). The timers keep the delay they had left. */
static void dl_io(EV_P_ ev_io *w, int revents) { (void) w; (void) revents; }
static void dl_timer(EV_P_ ev_timer *w, int revents) { (void) w; (void) revents; }
static void dl_periodic(EV_P_ ev_periodic *w, int revents) { (void) w; (void) revents; }
#if EV_IDLE_ENABLE
static void dl_idle(EV_P_ ev_idle *w, int revents) { (void) w; (void) revents; }
#endif
#if EV_PREPARE_ENABLE
static void dl_prepare(EV_P_ ev_prepare *w, int revents) { (void) w; (void) revents; }
#endif
#if EV_CHECK_ENABLE
static void dl_check(EV_P_ ev_check *w, int revents) { (void) w; (void) revents; }
#endif
static void dl_async(EV_P_ ev_async *w, int revents) { (void) w; (void) revents; }
static void dl_once(int revents, void *arg) { (void) revents; (void) arg; }
/* two io, five timers, a periodic, an async, and the kinds this build has of the other three */
#define DL_COUNT (9 + !!EV_IDLE_ENABLE + !!EV_PREPARE_ENABLE + !!EV_CHECK_ENABLE)
/* -1: no loop on this backend, or no pipe; else how many of the DL_COUNT were left as ev_TYPE_stop leaves them */
static int destroyed_with_watchers(unsigned int flag) {
    struct ev_loop *l;
    ev_io           io[2];
    ev_timer        timers[5];
    ev_periodic     periodic;
#if EV_IDLE_ENABLE
    ev_idle idle;
#endif
#if EV_PREPARE_ENABLE
    ev_prepare prepare;
#endif
#if EV_CHECK_ENABLE
    ev_check check;
#endif
    ev_async async;
    int      fds[2], i, left = 0;
    if (pipe(fds))
        return -1;
    if (!(l = ev_loop_new(EVFLAG_NOENV | flag)) || ev_backend(l) != flag) {
        if (l)
            ev_loop_destroy(l);
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    for (i = 0; i < 2; ++i) { /* two on one descriptor */
        ev_io_init(&io[i], dl_io, fds[0], EV_READ);
        ev_io_start(l, &io[i]);
    }
    for (i = 0; i < 5; ++i) {
        ev_timer_init(&timers[i], dl_timer, 100. + i, 0.);
        ev_timer_start(l, &timers[i]);
    }
    ev_periodic_init(&periodic, dl_periodic, 0., 1000., 0);
    ev_periodic_start(l, &periodic);
#if EV_IDLE_ENABLE
    ev_idle_init(&idle, dl_idle);
    ev_idle_start(l, &idle);
#endif
#if EV_PREPARE_ENABLE
    ev_prepare_init(&prepare, dl_prepare);
    ev_prepare_start(l, &prepare);
#endif
#if EV_CHECK_ENABLE
    ev_check_init(&check, dl_check);
    ev_check_start(l, &check);
#endif
    ev_async_init(&async, dl_async);
    ev_async_start(l, &async);
    ev_run(l, EVRUN_NOWAIT);
    ev_once(l, fds[0], EV_READ, 200., dl_once, 0); /* the loop's own to free, on two of its lists */
    ev_feed_event(l, &io[1], EV_READ);             /* pending as the loop goes */
    ev_loop_destroy(l);
#define DL_LEFT(w) (!ev_is_active(w) && !ev_is_pending(w))
    for (i = 0; i < 2; ++i)
        left += DL_LEFT(&io[i]);
    for (i = 0; i < 5; ++i)
        left += DL_LEFT(&timers[i]) && timers[i].at > 90. && timers[i].at <= 100. + i;
    left += DL_LEFT(&periodic) + DL_LEFT(&async);
#if EV_IDLE_ENABLE
    left += DL_LEFT(&idle);
#endif
#if EV_PREPARE_ENABLE
    left += DL_LEFT(&prepare);
#endif
#if EV_CHECK_ENABLE
    left += DL_LEFT(&check);
#endif
#undef DL_LEFT
    ev_io_stop(l, &io[0]); /* made late: nothing of the loop is read */
    ev_timer_stop(l, &timers[0]);
    close(fds[0]);
    close(fds[1]);
    return left;
}
static void destroyed_loop_group(void *p) {
    int *const expected = (int *) p;
    static const struct { unsigned int flag; const char *name; } on[] = {
        {EVBACKEND_EPOLL, "epoll"}, {EVBACKEND_IOURING, "io_uring"}, {EVBACKEND_LINUXAIO, "linux aio"}, {EVBACKEND_POLL, "poll"}, {EVBACKEND_SELECT, "select"}};
    size_t i;
    for (i = 0; i < sizeof on / sizeof on[0]; ++i) {
        char      name[200];
        int const left = destroyed_with_watchers(on[i].flag);
        if (left < 0) {
            snprintf(name, sizeof name, "%s: a loop destroyed with its watchers started", on[i].name);
            SKIP(name, "no loop on this backend here");
            continue;
        }
        *expected += 1;
        snprintf(name, sizeof name, "%s: a loop destroyed with %d watchers started leaves %d inactive, not pending, the timers with the delay they had (QB-1309)", on[i].name, DL_COUNT, left);
        OK(left == DL_COUNT, name);
    }
}

int main(void) {
    int r, expected, aio_ok;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("qev Linux internals (white-box, ev %d.%d, timerfd forced on)\n", ev_version_major(), ev_version_minor());

    expected = 0;
    /* the wrappers first: one that drops an argument is named before anything that depends on it */
    {
#if EV_NEED_SYSCALL
        int four = 0, six = 0;
        r = syscall_wrappers(&four, &six);
        if (r < 0) {
            expected += 1;
            OK(0, "ev.c's raw syscall wrappers: no epoll set or no pipe");
        } else {
            expected += six == -2 ? 1 : 2;
            /* the asm block is compiled where ev.c favours size (EV_FEATURES without its code bit: -Os, -Oz) on x86-64
               GCC / Clang -- the only path that had the defects; elsewhere the wrappers are libc's syscall() */
#ifdef ev_syscall
#define QEV_SYSCALL_PATH "the x86-64 asm block"
#else
#define QEV_SYSCALL_PATH "libc's syscall()"
#endif
            OK(four, "ev_syscall4 hands the kernel its fourth argument: epoll_ctl registers the event it names, read back with its data, and an unmapped one is refused EFAULT, through " QEV_SYSCALL_PATH " (QB-1283)");
            if (six == -2)
                SKIP("ev_syscall6 hands the kernel its fifth and sixth arguments", "the kernel, or a filter, refuses every signal-mask size this check knows (8, 16) through libc's syscall()");
            else
                OK(six, "ev_syscall6 hands the kernel its fifth and sixth arguments: epoll_pwait takes its signal mask and that mask's size, and is refused EINVAL for one octet more, through " QEV_SYSCALL_PATH " (QB-1283)");
        }
#else
        SKIP("ev.c's raw syscall wrappers", "not compiled: this build needs none (linux aio, io_uring, EV_USE_CLOCK_SYSCALL)");
#endif
    }

    on_own_thread(waited_group, &expected, "the helper of the cases whose pass has to wait");
    on_own_thread(destroyed_loop_group, &expected, "the loops destroyed with their watchers started");
    on_own_thread(auto_loop_groups, &expected, "the timerfd and inotify groups");
    on_own_thread(slow_backend_group, &expected, "the clock of a loop whose backend was slow to make");
    on_own_thread(refused_calls_group, &expected, "the calls a loop asks once before it counts on them");
    on_own_thread(spinning_loop_group, &expected, "a spinning io_uring loop and the work that waits on it");
    on_own_thread(refused_submission_group, &expected, "io_uring submissions refused while completions that overflowed wait");
#ifdef QEV_TEST_VERIFY_PROFILE
    (void) late_refusal_group;
    (void) getevents_refused_group;
    SKIP("calls refused once the loop is up; io_uring's entry for the backlog refused",
         "they close a watched descriptor or put a foreign event in the loop's set, which its own checks refuse");
#else
    on_own_thread(late_refusal_group, &expected, "calls refused once the loop is up");
    on_own_thread(getevents_refused_group, &expected, "io_uring's entry for the backlog refused");
#endif
    on_own_thread(second_life_group, &expected, "the default loop's second life");
    on_own_thread(wall_jump_group, &expected, "a wall clock set just after the loop read it");
    on_own_thread(signal_flag_group, &expected, "a signal on a loop asked for a signalfd");

    {
        unsigned count = 9;
        int      polls_far = -1, piped = 0;
        aio_ok = aio_own_fd(&count, &polls_far, &piped) >= 0;
        if (!aio_ok && aio_offered()) { /* offered: asked once more, should its quota have been freed meanwhile */
            printf("  NOTE  linux aio's own epoll fd: its loop refused once, asked again\n");
            aio_ok = aio_own_fd(&count, &polls_far, &piped) >= 0;
        }
        if (!aio_ok && aio_offered()) {
            expected += 1;
            OK(0, "linux aio is compiled in and the kernel offers it (4.19 or later, io_setup granted for a loop's fifteen events), yet a linux aio loop does not come up, asked twice");
        } else if (!aio_ok)
            SKIP("linux aio: its own epoll fd, its two wake orders and its EINVAL fallback",
                 EV_USE_LINUXAIO ? "the kernel is older than 4.19, or refuses io_setup a loop's fifteen events" : "not compiled in: no <linux/aio_abi.h>, io_getevents or epoll");
        else {
            expected += 3;
            OK(count == 0, "a fresh linux aio loop counts no pollable fd: its own epoll fd's watcher is the loop's (QB-1277: 1)");
            OK(polls_far == 0, "a hundred NOWAIT passes of a linux aio loop beside a far timer make no backend poll (QB-1277: one each)");
            OK(piped, "a quiet pipe counts 1 there (QB-1277: 2), and a byte on it reaches its callback through NOWAIT passes");
        }
    }

    {
        double took = 0.;
        char   name[240];
        r = reify_kill_wait(&took);
        if (r < 0 && !(ev_supported_backends() & EVBACKEND_EPOLL))
            SKIP("a descriptor epoll refuses while a pass reifies", "epoll is not compiled in");
        else if (r < 0) {
            expected += 1;
            OK(0, "a descriptor epoll refuses while a pass reifies: no epoll loop or no pipe, where epoll is compiled in");
        } else {
            expected += 1;
            snprintf(name, sizeof name, "a descriptor epoll_ctl refuses with ENOSPC at the reify is told EV_ERROR without the pass waiting its 0.5 s timeout (%.3f s, QB-1283)", took);
            OK(r == 1 && took < 0.25, name);
        }
    }

    /* linux aio (Huly QB-1283): where the backend runs, each order must be witnessed -- five tries each -- and the
       fallback held; an order never seen, or a loop or a pipe that cannot be made while the kernel still offers linux
       aio -- asked once more, as the first group's loop is --, FAILS: a skip there let the defect it holds back in
       unnoticed. Only a host property skips what needs it: /proc/self absent (order B), no
       pseudo-terminal (the fallback's three), a kernel no longer granting a linux aio loop (its quota taken meanwhile).
       Where linux aio is absent the line above said so once. */
    if (aio_ok) {
        double took = 0.;
        char   name[240];
        int    handed = 0, tries;
        expected += 1;
        for (tries = 0, r = 0; tries < 5 && r == 0; ++tries)
            r = run_isolated(linuxaio_stale_in_ring, &took);
        if (r == -1 && aio_offered()) {
            printf("  NOTE  linux aio, order A: its loop refused once, asked again\n");
            for (tries = 0, r = 0; tries < 5 && r == 0; ++tries)
                r = run_isolated(linuxaio_stale_in_ring, &took);
        }
        if (r == -6)
            OK(0, "linux aio, order A: the process the check ran in ended without a verdict (it died, or could not write it)");
        else if (r == -7)
            OK(0, "linux aio, order A: no pipe or no process of its own could be made for the check");
        else if (r == -8) {
            char ending[64];
            snprintf(name, sizeof name, "linux aio, order A: the process the check ran in gave its verdict, then did not end cleanly (%s)", isolated_ending(ending, sizeof ending));
            OK(0, name);
        } else if (r < 0 && !aio_offered()) {
            --expected;
            SKIP("linux aio, order A: a cancel's event in the ring before the pass", "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
        } else if (r < 0)
            OK(0, "linux aio, order A: no linux aio loop or no pipe, where the kernel offers it");
        else if (r == 0)
            OK(0, "linux aio, order A: a cancel's event never reached the ring within 2 s, in five tries: no witness");
        else {
            snprintf(name, sizeof name, "linux aio, order A: a cancelled poll's event found in the ring as a blocking pass begins ends no pass: it waits its 0.1 s timer (%.3f s, QB-1283)", took);
            OK(took >= 0.05 && lb_fired == 1, name);
        }
        for (aq_mode = AQ_CLOSED; aq_mode < AQ_MODES; ++aq_mode) {
            static const char *const held[AQ_MODES] = {
                "stopped and closed before the pass that polls, it is not submitted: the loop goes on",
                "stopped, then closed after the pass that polls, its file is let go: the peer sees the end of the stream",
                "asked for writing it is told that; started again it is polled once: stopped and closed, its peer sees the end of the stream",
                "closed and its number given to a new pair, it is polled once: a byte is told once; stopped and closed, its peer sees the end of the stream"};
            static const char *const failed[] = {"", "", "the two were not queued: no witness", "left in the queue, or there twice", "the peer did not see the end within 2 s",
                                                 "a watcher not told what it asked for, once"};
            char leg[420];
            r = run_isolated(linuxaio_queue_unpolled, &took);
            if (r == -1 && aio_offered()) {
                printf("  NOTE  linux aio, a request queued by a pass that makes no poll: its loop refused once, asked again\n");
                r = run_isolated(linuxaio_queue_unpolled, &took);
            }
            if (r == -1 && !aio_offered()) {
                SKIP("linux aio: a request queued by a pass that makes no poll", "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
                continue;
            }
            expected += 1;
            snprintf(leg, sizeof leg, "linux aio: a request queued by a pass that makes no poll (EVRUN_NOPOLL): %s%s%s (QB-1284)", held[aq_mode], r == 1 ? "" : " -- ",
                     r == 1 ? "" : r >= 2 && r <= 5 ? failed[r] : r == -6 ? "its process ended without a verdict" : "no loop, socket or process, or it did not end cleanly");
            OK(r == 1, leg);
        }
#if EV_USE_LINUXAIO && !defined(ev_syscall)
        for (int refusal = 0; refusal < 3; ++refusal) {
            static int const         errors[3] = {EINVAL, EAGAIN, EBADF};
            static const char *const after[3]  = {"EINVAL, its descriptor handed to epoll", "EAGAIN, every request armed again", "EBADF, its watcher killed"};
            static const char *const failed[]  = {"", "", "not queued, or not refused: no witness", "a key wrong in the queue", "a key wrong after the refusal",
                                                  "a cancel under a key, for a request the kernel does not hold, or missing", "a pipe not told once"};
            char leg[420];
            snprintf(leg, sizeof leg, "linux aio: a request's key is its place while it is queued and 0 otherwise, one submission of three refused %s", after[refusal]);
#ifndef NDEBUG
            if (errors[refusal] == EBADF) {
                SKIP(leg, "this build's assertion ends the process at that refusal");
                continue;
            }
#endif
            ak_error = errors[refusal];
            r        = run_isolated(linuxaio_queue_keys, &took);
            if (r == -1 && aio_offered()) {
                printf("  NOTE  %s: its loop refused once, asked again\n", leg);
                r = run_isolated(linuxaio_queue_keys, &took);
            }
            if (r == -1 && !aio_offered()) {
                SKIP(leg, "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
                continue;
            }
            expected += 1;
            snprintf(leg + strlen(leg), sizeof leg - strlen(leg), ": a cancel for each request the kernel holds and no other, under the key 0, and each told once when started again%s%s (QB-1284)",
                     r == 1 ? "" : " -- ", r == 1 ? "" : r >= 2 && r <= 6 ? failed[r] : r == -6 ? "its process ended without a verdict" : "no loop, pipe or process, or it did not end cleanly");
            OK(r == 1, leg);
        }
#endif
        took = 0.;
        order_b_verdict(linuxaio_stale_wake, "linux aio, order B",
                        "a poll of an older generation completing mid-sleep (ring empty as the pass began, the event consumed in it) ends no pass: it sleeps on to its 0.3 s timer",
                        &expected);
        order_b_verdict(linuxaio_stale_wake_collect, "linux aio, order B under an io collect interval",
                        "a poll of an older generation completing in the wait that follows the 0.15 s sleep (ring empty as the pass began, the event consumed in it) ends no pass: it waits on for the time left to the deadline taken as that wait began, to its 0.3 s timer",
                        &expected);
        took = 0.;
        r = fallback_leg(0, 0, &took, &handed, "served");
        if (r == -2)
            SKIP("linux aio: the EINVAL fallback, served, refused and started again", "no pseudo-terminal on this host");
        else if (r == -1 && !aio_offered())
            SKIP("linux aio: the EINVAL fallback, served, refused and started again", "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
        else if (r < 0) {
            expected += 1;
            OK(0, r == -4 ? "linux aio: the EINVAL fallback: a pseudo-terminal opened, yet its master refused the line written to it"
                          : "linux aio: the EINVAL fallback: no linux aio loop, where the kernel offers it");
        } else {
            expected += 1;
            snprintf(name, sizeof name, "linux aio: a pseudo-terminal aio refuses is handed to its epoll and a line written to the master is told there in one pass (%.3f s, QB-1283)", took);
            OK(handed && ctl_calls == 1 && lf_told == 1 && (lf_events & EV_READ) && !(lf_events & EV_ERROR) && took < 0.25, name);
            took = 0.;
            r = fallback_leg(1, 0, &took, &handed, "refused");
            if (r == -1 && !aio_offered())
                SKIP("linux aio: the EINVAL fallback refused", "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
            else {
                expected += 1;
                snprintf(name, sizeof name, "linux aio: that pseudo-terminal, its epoll answering ENOSPC (asked once), is told EV_ERROR without the pass waiting its 0.5 s timeout (%.3f s, QB-1283)", took);
                OK(r == 1 && ctl_calls == 1 && lf_told == 1 && (lf_events & EV_ERROR) && took < 0.25, name);
            }
            took = 0.;
            r = fallback_leg(1, 1, &took, &handed, "started again");
            if (r == -1 && !aio_offered())
                SKIP("linux aio: the EINVAL fallback started again", "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
            else {
                expected += 1;
                snprintf(name, sizeof name, "linux aio: killed there and started again by its callback, it is asked for again -- epoll asked twice -- and told again at the next pass (%.3f s, QB-1283)", took);
                OK(r == 1 && ctl_calls == 2 && lf_told == 2 && (lf_events & EV_ERROR) && took < 0.25, name);
            }
        }
        /* the embedded epoll set's poll: three tries each to see its completion in the ring */
        for (int mode = ES_AT_START; mode <= ES_MID_WAIT; ++mode) {
            const char *leg = mode == ES_RESUBMIT   ? "linux aio: the embedded epoll set's poll, submitted again after a drain that fed nobody"
                              : mode == ES_MID_WAIT ? "linux aio: the embedded epoll set's poll completed in the wait for a terminal no watcher wants"
                                                    : "linux aio: the embedded epoll set's poll completed before its terminal's watcher was stopped";
            int         tries;
            char        text[480];
            struct waited w = {0, 0, 0};
            while (waited_again(&w)) {
                took = 0.;
                for (tries = 0, r = 0; tries < 3 && r == 0; ++tries)
                    r = linuxaio_epoll_set_stale(mode, &took);
                if (r == -1 && aio_offered()) {
                    printf("  NOTE  %s: its loop refused once, asked again\n", leg);
                    for (tries = 0, r = 0; tries < 3 && r == 0; ++tries)
                        r = linuxaio_epoll_set_stale(mode, &took);
                }
                if (r == -2) {
                    expected -= w.tries != 0; /* counted at a try that was lost */
                    SKIP(leg, "no pseudo-terminal on this host");
                    break;
                } else if (r == -1 && !aio_offered()) {
                    expected -= w.tries != 0; /* counted at a try that was lost */
                    SKIP(leg, "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
                    break;
                } else {
                    expected += w.tries == 0;
                    if (r < 0) {
                        snprintf(text, sizeof text, "%s: %s", leg,
                                 r == -4   ? "a master refused the line written to it"
                                 : r == -5 ? "the terminal was not handed to the set, its line not told and read, or its removal not refused"
                                           : "no linux aio loop, where the kernel offers it");
                        waited_ok(&w, 0, text);
                    } else if (r == 0) {
                        snprintf(text, sizeof text, "%s: its completion never reached the ring within 2 s, in three tries: no witness", leg);
                        waited_ok(&w, 0, text);
                    } else if (mode == ES_AT_START) {
                        snprintf(text, sizeof text, "%s, the terminal still ready: found in the ring as the blocking pass begins, it feeds nobody and ends no pass -- it waits its 0.1 s timer (%.3f s, told %d, QB-1283)", leg, took, es_told[0]);
                        waited_ok(&w, took >= 0.05 && lb_fired == 1 && es_told[0] == 1, text);
                    } else if (mode == ES_MID_WAIT) {
                        snprintf(text, sizeof text, "%s: its drain feeds nobody, and the pass waits on to its 0.1 s timer (%.3f s, told %d, QB-1283)", leg, took, es_told[0]);
                        waited_ok(&w, took >= 0.05 && lb_fired == 1 && es_told[0] == 1, text);
                    } else {
                        snprintf(text, sizeof text, "%s: a second terminal ready as that drain returned is seen by the wait that goes on, and ends the pass at once (%.3f s, told %d, QB-1283)", leg, took, es_told[1]);
                        waited_ok(&w, took < 0.25 && lb_fired == 0 && es_told[1] == 1 && es_told[0] == 1, text);
                    }
                }
            }
        }
        /* the two terms that drain rests on: three tries each to see the completions in the ring */
        for (int mode = EC_RING; mode <= EC_PENDING; ++mode) {
            const char *leg = mode == EC_RING   ? "linux aio: a pipe's completion and the embedded epoll set's, found together in the ring as a blocking pass begins, the set's drain feeding nobody"
                              : mode == EC_WAIT ? "linux aio: a pipe's completion and the embedded epoll set's, both in the same wait, the set's drain feeding nobody"
                                                : "linux aio: the embedded epoll set's watcher still pending as a blocking pass begins (a no-op invoke-pending callback), a pipe's completion alone in the ring";
            int         tries;
            char        text[520];
            took = 0.;
            for (tries = 0, r = 0; tries < 3 && r == 0; ++tries)
                r = linuxaio_epoll_set_count(mode, &took);
            if (r == -1 && aio_offered()) {
                printf("  NOTE  %s: its loop refused once, asked again\n", leg);
                for (tries = 0, r = 0; tries < 3 && r == 0; ++tries)
                    r = linuxaio_epoll_set_count(mode, &took);
            }
            if (r == -2)
                SKIP(leg, "no pseudo-terminal or no pipe on this host");
            else if (r == -1 && !aio_offered())
                SKIP(leg, "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
            else {
                expected += 1;
                if (r < 0) {
                    snprintf(text, sizeof text, "%s: %s", leg,
                             r == -4   ? "a write was refused"
                             : r == -5 ? "the terminal was not handed to the set or told through it, its line not read, or the set's watcher not left pending"
                                       : "no linux aio loop, where the kernel offers it");
                    OK(0, text);
                } else if (r == 0) {
                    snprintf(text, sizeof text, "%s: the completions never reached the ring within 2 s, in three tries: no witness", leg);
                    OK(0, text);
                } else if (mode == EC_PENDING) {
                    snprintf(text, sizeof text, "%s: it tells, and the pass ends at once (%.3f s of its 1 s timer; the pipe told %d once the pending events were invoked)", leg, took, ec_pipe_told);
                    OK(took < 0.25 && lb_fired == 0 && ec_pipe_told == 1, text);
                } else {
                    snprintf(text, sizeof text, "%s: two told, the pipe's among them, and the pass ends at once (%.3f s of its 1 s timer, the pipe told %d)", leg, took, ec_pipe_told);
                    OK(took < 0.25 && lb_fired == 0 && ec_pipe_told == 1, text);
                }
            }
        }
    }

    {
        double took = 0.;
        char   name[480];
        int    emask = -1, removed = 0, added = 0, told = 0;
        struct waited w = {0, 0, 0};
        while (waited_again(&w)) {
            r = started_while_waiting(&took, &emask, &removed, &added, &told);
            if (r < 0 && !(ev_supported_backends() & EVBACKEND_EPOLL)) {
                SKIP("epoll: a watcher started while the wait runs", "epoll is not compiled in");
                break;
            }
            expected += w.tries == 0;
            if (r < 0)
                waited_ok(&w, 0, "epoll: a watcher started while the wait runs: no epoll loop or no pipe, where epoll is compiled in");
            else {
                snprintf(name, sizeof name, "epoll: a watcher started while the wait runs (from the release callback) -- its descriptor's stale event answered with the removal, the kernel's mask left empty (%d), the wait going on to its 0.1 s timer (%.3f s) -- is ADDed by the next pass's reify and told there (removed %d, added %d, told %d, QB-1283)", emask, took, removed, added, told);
                waited_ok(&w, took >= 0.05 && emask == 0 && removed && added && told == 2, name);
            }
        }
    }

    {
        double took = 0.;
        char   name[240];
        r = restart_after_kill(1, &took);
        if (r < 0 && !(ev_supported_backends() & EVBACKEND_EPOLL))
            SKIP("epoll: a killed watcher started again", "epoll is not compiled in");
        else if (r < 0) {
            expected += 1;
            OK(0, "epoll: a killed watcher started again: no epoll loop or no pipe, where epoll is compiled in");
        } else {
            expected += 2;
            snprintf(name, sizeof name, "epoll: a killed watcher its callback starts again on a descriptor still refused is killed and told again at the next pass (%.3f s, QB-1283)", took);
            OK(ra_errors == 2 && took < 0.25, name);
            took = 0.;
            r = restart_after_kill(0, &took);
            snprintf(name, sizeof name, "epoll: started again once its descriptor is no longer refused, it is watched: a byte on the pipe reaches it (%.3f s, QB-1283)", took);
            OK(r == 1 && ra_errors == 1 && ra_reads == 1 && took < 0.25, name);
        }
    }

    printf("\n== linux-internals: %d run, %d failed, %d skipped ==\n", g_run, g_fail, g_skip);
    /* ev.c's raw syscall wrappers (two), twelve timerfd checks, nine inotify checks, the calls a loop asks once
       (seventeen: epoll_pwait2's question nine, the realtime timerfd's arming five, the ring and the ring without its
       overflow feature two, linux aio's question interrupted one -- where ev.c makes that call through libc), the
       spinning io_uring loop (two), io_uring's refused submissions, the calls refused once the loop is up, three linux
       aio checks, one epoll check, linux aio's requests queued by a pass that makes no poll (four) and the key each is
       queued under (three, where the calls pass through libc; the EBADF one skipped where assertions are compiled in),
       then linux aio's QB-1283 checks -- its two orders, order B again under an io collect interval, the fallback
       served, refused and started again, the embedded epoll set's poll (three) and the two terms its drain rests on
       (three) -- epoll's watcher started while the wait runs (one), epoll's restart (two), the clock of a loop slow to
       make (four; three in the build for size), the default loop made again after each way one ends (twelve; eleven
       there), a wall clock set just after the loop read it (three), a signal under EVFLAG_SIGNALFD (two), a loop
       destroyed with its watchers started (five, one a backend) and the helper
       of the cases whose pass has to wait (four): 160 on a host with them all, 106 in the build with the loop's own
       checks (EV_VERIFY 3 refuses a watcher whose descriptor is closed and an event of a foreign descriptor), 146 in the build for size, whose linux
       aio calls pass through ev.c's asm block (the wrappers are compiled wherever linux aio, io_uring or the clock
       syscall needs them). A group skips only where the
       build, the host or the environment lacks what it needs, each asked of the kernel or read from LIBEV_FLAGS, never
       of a loop: a timerfd (since 2.6.25) and inotify (since 2.6.13) LIBEV_FLAGS does not decline, a backend it asks
       that the host can give, inotify's files under /tmp, epoll compiled in, epoll_pwait2 and a ring that keeps its
       overflow (each asked of the kernel through calls of the test's own), a kernel that says when it holds
       completions back (5.8), linux aio (compiled in, 4.19 or later,
       io_setup granted a loop's fifteen events), /proc/self for order B, a pseudo-terminal for the fallback. Where what
       a check needs is there, a witness not made fails, and so does a loop that runs without the timerfd, the inotify
       fd or the linux aio context the host grants; a loop refused once is asked again, said by a NOTE line. A run below
       what the groups that ran expect measured less than it claims. */
    if (!g_fail && g_run < expected) {
        printf("== FAIL: only %d checks ran; %d are expected ==\n", g_run, expected);
        return 1;
    }
    return g_fail ? 1 : 0;
}

#else /* !__linux__ */
/* Never registered by CMake off Linux; this stub only keeps a stray compile honest. */
#include <stdio.h>
int main(void) {
    printf("the Linux internals test is Linux-only; this binary should not have been built here\n");
    return 1;
}
#endif
