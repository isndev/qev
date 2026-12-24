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
 * overflows its completion queue is no backend.
 *
 * Registered by CMake only on Linux with <sys/timerfd.h>.
 */
#ifdef __linux__

/* the configuration the qev target compiles ev.c with, then the timerfd and the linux aio backend
   forced on (ev.c turns the backend off again without <linux/aio_abi.h>, io_getevents or epoll, and the
   checks that read its state are compiled only where it stays on) */
#include QB_EV_CONFIG_H
#undef EV_USE_TIMERFD
#define EV_USE_TIMERFD 1
#undef EV_USE_LINUXAIO
#define EV_USE_LINUXAIO 1
/* linux-internals-size (QEV_TEST_SIZE_PROFILE): the same checks with ev.c built for size -- EV_FEATURES 0x7c, what ev.h
   makes it under -Os where no configuration pins it (the autotools build, an embedder's) --, where ev.c makes linux
   aio's system calls through its own x86-64 asm block. qev's CMake configuration pins 0x7f, so no other build compiles
   that block (Huly QB-1283: its four- and six-argument wrappers dropped an argument, unseen). */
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
static int ew_write_fd = -1;
static int
qev_test_epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout) {
    int const n = epoll_wait(epfd, events, maxevents, timeout);
    if (n == 0 && ew_write_fd >= 0) {
        int const master = ew_write_fd;
        ew_write_fd      = -1;
        if (write(master, "z\n", 2) != 2)
            ew_write_fd = -2; /* the line was not written: the leg says so */
    }
    return n;
}
#define epoll_wait qev_test_epoll_wait
/* and three calls a loop asks once before it counts on them, each refused on demand (Huly QB-1284).
   epoll_pwait2: the loop's question is its one call with a timespec of zero -- a wait of nothing goes through
   epoll_wait --, refused with pw_ask_errno; a wait is any other call, refused once with pw_wait_errno. */
#include <sys/syscall.h>
#include <sys/timerfd.h>
#if EV_USE_EPOLL_PWAIT2
static int pw_ask_errno, pw_wait_errno, pw_asked, pw_waits;
static int
qev_test_epoll_pwait2(int epfd, struct epoll_event *events, int maxevents, const struct timespec *ts, const sigset_t *mask) {
    if (ts && !ts->tv_sec && !ts->tv_nsec) {
        ++pw_asked;
        if (pw_ask_errno) {
            errno = pw_ask_errno;
            return -1;
        }
    } else {
        ++pw_waits;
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
    }
    return timerfd_settime(fd, flags, new_value, old_value);
}
#define timerfd_settime qev_test_timerfd_settime
/* io_uring_setup's answer loses the feature bits of ur_lost_features, as an older kernel gives it: the sixth word of
   struct io_uring_params. Every syscall() of ev.c passes here; all but that one are the kernel's, untouched. Two
   things are read on the way: the flags the last ring was made with (the third word), and how many times a loop
   entered the kernel for completions (io_uring_enter with IORING_ENTER_GETEVENTS, its fourth argument's first bit). */
static unsigned ur_lost_features, ur_ring_flags;
static int      ur_getevents;
/* and a submission -- io_uring_enter with something to submit and no flag -- is refused EBUSY when its place among the
   submissions made since the plan was set is a bit of the plan: what Linux 5.6 to 5.12 answer while completions that
   overflowed the queue wait for room in it. A submission made again after a refusal takes the next place. */
static unsigned long long ur_busy_plan;
static int                ur_busy_seen, ur_busy_given;
/* and linux aio's question as it comes up -- io_getevents for nothing -- answers EINTR that many times first, as the
   kernel answers it when a signal is pending and it has no event to give (where ev.c makes the call through here: not
   through its own asm block) */
static int aio_asked_interrupted;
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
    if (nr == SYS_io_uring_enter && b > 0 && !(d & 1)) {
        int const place = ur_busy_seen++;
        if (place < 64 && (ur_busy_plan >> place & 1)) {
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
    int             hits;
    ev_periodic_init(&p, per_cb, ev_now(l) + 0.05, 3600., 0);
    ev_periodic_start(l, &p);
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

#if EV_USE_LINUXAIO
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

#if !EV_USE_LINUXAIO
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
   that question; refused, whatever the errno, the loop waits through epoll_wait in whole milliseconds. A call that
   worked there and fails at a wait is the error it was. The same rule for the realtime timerfd, which a loop counted
   on from timerfd_create on, its arming never read -- refused, the loop slept MAX_BLOCKTIME2 with nothing to wake it
   when the wall clock is set --, and for io_uring's ring, taken for a backend without asking whether the kernel keeps
   what overflows its completion queue (IORING_FEAT_NODROP: without it such a completion is dropped, and its watcher
   never told again). test-loops refuses the calls themselves, with a seccomp filter. */
static int         rq_ticks, rq_syserrs;
static const char *rq_syserr_last;
static void        rq_tick_cb(struct ev_loop *l, ev_timer *w, int r) { (void) l; (void) w; (void) r; ++rq_ticks; }
static void        rq_syserr_cb(const char *msg) EV_NOEXCEPT { ++rq_syserrs; rq_syserr_last = msg; }
/* blocking passes over a 20 ms timer, ten at most: whether it fired */
static int rq_timer_fires(struct ev_loop *l) {
    ev_timer t;
    int      i;
    rq_ticks = 0;
    ev_timer_init(&t, rq_tick_cb, 0.02, 0.); ev_timer_start(l, &t);
    for (i = 0; i < 10 && !rq_ticks; ++i)
        ev_run(l, EVRUN_ONCE);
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
        size_t e;
        int    waits, fired;
        *expected += 3 + (int) (sizeof errors / sizeof errors[0]);
        pw_waits = 0;
        fired    = rq_timer_fires(l);
        OK(l->epoll_have_pwait2 == 1 && l->backend_mintime == 1e-6 && fired && pw_waits >= 1,
           "control: where the kernel gives epoll_pwait2 the loop has it, its minimum wait is a microsecond, and a blocking pass over a 20 ms timer waits through it");
        /* once it worked, a wait through it that fails is an error: said, the call kept, the next wait through it */
        ev_set_syserr_cb(rq_syserr_cb);
        rq_syserrs = 0; rq_syserr_last = "";
        pw_wait_errno = EBADF;
        waits         = pw_waits;
        fired         = rq_timer_fires(l);
        ev_set_syserr_cb(0);
        snprintf(name, sizeof name, "epoll_pwait2 worked at the loop's question and one later wait through it fails EBADF: an error as it was (ev_syserr %d time(s), \"%s\"), the loop keeps the call (%d) and waits through it again (%d more calls)",
                 rq_syserrs, rq_syserr_last, l->epoll_have_pwait2, pw_waits - waits);
        OK(rq_syserrs == 1 && !strcmp(rq_syserr_last, "(libev) epoll_wait") && l->epoll_have_pwait2 == 1 && pw_waits - waits >= 2 && fired, name);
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
                ok      = rq_timer_fires(l);
                ev_loop_destroy(l);
            }
            ev_set_syserr_cb(0);
            snprintf(name, sizeof name, "epoll_pwait2 refused %s at the loop's question (asked %d time(s)): the loop does not have it (%d), keeps the millisecond for its minimum wait (%g s), and a blocking pass over a 20 ms timer waits through epoll_wait (%d call(s) of epoll_pwait2, %d error(s)) and fires it (QB-1284)",
                     errors[e].name, asked, have, mintime, pw_waits, rq_syserrs);
            OK(asked == 1 && have == 0 && mintime == 1e-3 && ok && pw_waits == 0 && rq_syserrs == 0, name);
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
   The ring has 64 submission entries and a completion queue of 128. Linux 5.6 to 5.12 refuse a submission (EBUSY) while
   completions that found the queue full wait for room in it: the kernel brings them in only as the queue is read. The
   backend took any refusal but EINTR for fatal, so a loop with more descriptors ready at one reify than its queues hold
   ended its process there. It reads the queue, asks for what the kernel holds back, reads that too, and submits again;
   a refusal with nothing to read is not that one, stays the error it was, and is not answered by another submission.
   A newer kernel never refuses so, and this one is asked: the refusal is made here, at the wrapper every syscall() of
   ev.c passes through, by the place of a submission among those made since the plan was set. One pass over 300
   descriptors that are ready makes five submissions -- four from the reify, each time the submission ring is full,
   and the pass's own for the rest -- and the fourth is made with the queue full and completions waiting behind it,
   the very state the older kernels refuse. Where the refusal is met decides what must follow: under a reify, the pass
   that follows must not wait on what the reading told (ev_run cuts its wait, and the loop's own timerfd watcher is fed
   for the descriptors armed again with no event to feed); in a blocking pass's own submission, that pass ends without
   sleeping. */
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

    if (!host_gives_iouring()) {
        SKIP("io_uring: a submission refused while completions that overflowed wait", "the kernel, or a filter, gives no ring here");
        return;
    }
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || (rlim_t) (2 * BZ_MAX + 64) > rl.rlim_cur) {
        SKIP("io_uring: a submission refused while completions that overflowed wait", "not enough descriptors for 300 pipes");
        return;
    }
    *expected += 6;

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
            OK(fires_after_wake(0) == 1, "control: an interval periodic due 50 ms in fires on the pass after its deadline");
            OK(fires_after_wake(1) == 1, "the same periodic, with the timerfd waking before that pass and no clock change: it still fires (QB-1055)");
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

    on_own_thread(auto_loop_groups, &expected, "the timerfd and inotify groups");
    on_own_thread(refused_calls_group, &expected, "the calls a loop asks once before it counts on them");
    on_own_thread(spinning_loop_group, &expected, "a spinning io_uring loop and the work that waits on it");
    on_own_thread(refused_submission_group, &expected, "io_uring submissions refused while completions that overflowed wait");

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
            took = 0.;
            for (tries = 0, r = 0; tries < 3 && r == 0; ++tries)
                r = linuxaio_epoll_set_stale(mode, &took);
            if (r == -1 && aio_offered()) {
                printf("  NOTE  %s: its loop refused once, asked again\n", leg);
                for (tries = 0, r = 0; tries < 3 && r == 0; ++tries)
                    r = linuxaio_epoll_set_stale(mode, &took);
            }
            if (r == -2)
                SKIP(leg, "no pseudo-terminal on this host");
            else if (r == -1 && !aio_offered())
                SKIP(leg, "the kernel no longer grants a linux aio loop: its io_setup quota was taken meanwhile");
            else {
                expected += 1;
                if (r < 0) {
                    snprintf(text, sizeof text, "%s: %s", leg,
                             r == -4   ? "a master refused the line written to it"
                             : r == -5 ? "the terminal was not handed to the set, its line not told and read, or its removal not refused"
                                       : "no linux aio loop, where the kernel offers it");
                    OK(0, text);
                } else if (r == 0) {
                    snprintf(text, sizeof text, "%s: its completion never reached the ring within 2 s, in three tries: no witness", leg);
                    OK(0, text);
                } else if (mode == ES_AT_START) {
                    snprintf(text, sizeof text, "%s, the terminal still ready: found in the ring as the blocking pass begins, it feeds nobody and ends no pass -- it waits its 0.1 s timer (%.3f s, told %d, QB-1283)", leg, took, es_told[0]);
                    OK(took >= 0.05 && lb_fired == 1 && es_told[0] == 1, text);
                } else if (mode == ES_MID_WAIT) {
                    snprintf(text, sizeof text, "%s: its drain feeds nobody, and the pass waits on to its 0.1 s timer (%.3f s, told %d, QB-1283)", leg, took, es_told[0]);
                    OK(took >= 0.05 && lb_fired == 1 && es_told[0] == 1, text);
                } else {
                    snprintf(text, sizeof text, "%s: a second terminal ready as that drain returned is seen by the wait that goes on, and ends the pass at once (%.3f s, told %d, QB-1283)", leg, took, es_told[1]);
                    OK(took < 0.25 && lb_fired == 0 && es_told[1] == 1 && es_told[0] == 1, text);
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
        r = started_while_waiting(&took, &emask, &removed, &added, &told);
        if (r < 0 && !(ev_supported_backends() & EVBACKEND_EPOLL))
            SKIP("epoll: a watcher started while the wait runs", "epoll is not compiled in");
        else {
            expected += 1;
            if (r < 0)
                OK(0, "epoll: a watcher started while the wait runs: no epoll loop or no pipe, where epoll is compiled in");
            else {
                snprintf(name, sizeof name, "epoll: a watcher started while the wait runs (from the release callback) -- its descriptor's stale event answered with the removal, the kernel's mask left empty (%d), the wait going on to its 0.1 s timer (%.3f s) -- is ADDed by the next pass's reify and told there (removed %d, added %d, told %d, QB-1283)", emask, took, removed, added, told);
                OK(took >= 0.05 && emask == 0 && removed && added && told == 2, name);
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
       (fifteen: epoll_pwait2's question seven, the realtime timerfd's arming five, the ring and the ring without its
       overflow feature two, linux aio's question interrupted one -- where ev.c makes that call through libc), the
       spinning io_uring loop (two), io_uring's refused submissions (six), three linux aio checks, one epoll
       check, then linux aio's QB-1283 checks -- its two orders, order B again under an io collect interval, the
       fallback served, refused and started again, the embedded epoll set's poll (three) and the two terms its drain
       rests on (three) -- epoll's watcher started while the wait runs (one), and epoll's restart (two): 65 on a host
       with them all (64 in the build for size, whose linux aio calls pass through ev.c's asm block), 49 without linux
       aio, 56 without a pseudo-terminal (the wrappers are compiled wherever linux aio,
       io_uring or the clock syscall needs
       them). A group skips only where the
       build, the host or the environment lacks what it needs, each asked of the kernel or read from LIBEV_FLAGS, never
       of a loop: a timerfd (since 2.6.25) and inotify (since 2.6.13) LIBEV_FLAGS does not decline, a backend it asks
       that the host can give, inotify's files under /tmp, epoll compiled in, epoll_pwait2 and a ring that keeps its
       overflow (each asked of the kernel through calls of the test's own), linux aio (compiled in, 4.19 or later,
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
