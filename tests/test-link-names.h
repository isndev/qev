/*
 * qev — a program's own names, some of them the loop's: read by the units of test-link-names.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 */
#ifndef QEV_TEST_LINK_NAMES_H
#define QEV_TEST_LINK_NAMES_H

struct ev_loop;

/* the C unit of the embedded copy: 0, or the number of its first check that failed */
#ifdef __cplusplus
extern "C"
#endif
int embedded_c_unit(struct ev_loop *loop);

#ifdef __cplusplus
struct meter {
    int    ev_depth;
    double ev_now() const;
    int    ev_run(int turns);
};
namespace app {
int        ev_sleep(int ms);
extern int ev_timer_start;
}

/* the unit of the other library */
int             libev_runs_a_timer();
struct ev_loop *libev_default_loop();
bool            libev_has_the_name(int (*run)(struct ev_loop *, int));
#endif

#endif
