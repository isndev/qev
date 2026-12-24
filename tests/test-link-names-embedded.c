/*
 * qev — test-link-names' C unit of the embedded copy (QB_EV_EMBEDDED).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 */
#include <qev/ev.h>
#include "test-link-names.h"

/* a second declaration by the program */
extern int             ev_run(struct ev_loop *, int);
extern struct ev_loop *ev_default_loop_ptr;

static void count(struct ev_loop *loop, ev_timer *w, int revents) {
    (void) loop;
    (void) revents;
    ++*(int *) w->data;
}

int embedded_c_unit(struct ev_loop *loop) {
    int (*run)(struct ev_loop *, int) = &ev_run;
    int      fired                    = 0;
    ev_timer timer;

    ev_timer_init(&timer, count, 0., 0.);
    timer.data = &fired;
    ev_timer_start(loop, &timer);
    if (run(loop, 0) != 0 || fired != 1)
        return 1;
    if (ev_run(loop, EVRUN_NOWAIT) != 0)
        return 2;
    if (ev_default_loop_ptr != EV_DEFAULT_UC || ev_default_loop_ptr != ev_default_loop(0))
        return 3;
    return 0;
}
