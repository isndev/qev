/*
 * qev — test-link-names' unit of the other library: this repository's own, whose names are libev's. It also defines the
 * program's names of test-link-names.h, which the embedded copy's unit uses.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 */
#include <qev/ev.h>
#include "test-link-names.h"

double meter::ev_now() const { return 1.5; }
int    meter::ev_run(int turns) { return turns * ev_depth; }
int    app::ev_sleep(int ms) { return ms + 1; }
int    app::ev_timer_start = 9;

static void count(struct ev_loop *, ev_timer *w, int) { ++*static_cast<int *>(w->data); }

int libev_runs_a_timer() {
    struct ev_loop *loop  = ev_loop_new(0);
    int             fired = 0;
    ev_timer        timer;

    if (!loop)
        return -1;
    ev_timer_init(&timer, count, 0., 0.);
    timer.data = &fired;
    ev_timer_start(loop, &timer);
    ev_run(loop, 0);
    ev_loop_destroy(loop);
    return fired;
}

struct ev_loop *libev_default_loop() { return ev_default_loop_ptr; }

bool libev_has_the_name(int (*run)(struct ev_loop *, int)) { return run == &ev_run; }
