/*
 * qev — the names of the copy an embedder builds, beside another libev in one program (qb Huly QB-1139).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 *
 * Embedded in qb, each name the library exports links as `qb_` + itself, and the source that uses it does not see that.
 * ev.c compiled as that copy (QB_EV_EMBEDDED) and this repository's own library, whose names are libev's, are linked
 * into one program: this unit speaks the embedded copy, with test-link-names-embedded.c for C, and
 * test-link-names-libev.cpp speaks the library. Neither loop is the other's, no name is a macro here, and a member, a
 * namespace's function and a variable of the program that have the loop's names link between the units.
 */
#include <qev/ev++.h>
#include <cstdio>
#include <type_traits>
#include "test-link-names.h"

#if defined(ev_run) || defined(ev_now) || defined(ev_sleep) || defined(ev_timer_start) || defined(ev_depth) || defined(ev_default_loop_ptr)
#error a name of the loop is a macro in a C++ unit
#endif

static int g_fail = 0, g_run = 0;
#define OK(cond, name) do { ++g_run; if (cond) std::printf("  PASS  %s\n", (name)); else { std::printf("  FAIL  %s\n", (name)); ++g_fail; } std::fflush(stdout); } while (0)

static_assert(std::is_same<decltype(ev_run), int(struct ev_loop *, int)>::value, "ev_run's type");
#if __cplusplus >= 201103L /* what ev.h asks too: cl says 199711 without /Zc:__cplusplus */
static_assert(noexcept(ev_now(nullptr)) && noexcept(ev_break(nullptr)), "declared noexcept");
#endif

template <int (*Run)(struct ev_loop *, int)>
static int turn(struct ev_loop *loop) { return Run(loop, EVRUN_NOWAIT); }

int main() {
    std::printf("=== qev: the embedded copy's link names ===\n");

    meter m = {3};
    OK(m.ev_now() == 1.5 && m.ev_run(2) == 6 && app::ev_sleep(1) == 2 && app::ev_timer_start == 9,
       "the program's own ev_* names link between a unit of the embedded copy and another");

    struct ev_loop *loop = ev_loop_new();
    if (!loop) {
        std::printf("  FAIL  no loop\n");
        return 1;
    }
    OK(ev_run(loop) == 0 && ev_run(loop, EVRUN_NOWAIT) == 0 && turn<&ev_run>(loop) == 0,
       "ev_run: with and without its default argument, as a template argument");
    struct ev_loop *main_loop = ev_default_loop();
    OK(main_loop && main_loop == ev_default_loop_ptr && main_loop == EV_DEFAULT && main_loop == EV_DEFAULT_UC,
       "ev_default_loop_ptr: read, by name and by EV_DEFAULT_UC");
    ev_default_loop_ptr = nullptr;
    OK(EV_DEFAULT_UC == nullptr, "ev_default_loop_ptr: written");
    ev_default_loop_ptr = main_loop;

    int c = embedded_c_unit(loop);
    if (c)
        std::printf("        embedded_c_unit: %d\n", c);
    OK(c == 0, "a C unit of the embedded copy");
    OK(!libev_has_the_name(&ev_run) && libev_default_loop() == nullptr, "the other libev has its own ev_run and its own default loop");
    OK(libev_runs_a_timer() == 1, "the other libev runs its own timer");

    ev_loop_destroy(loop);
    ev_loop_destroy(main_loop);
    OK(ev_default_loop_ptr == nullptr, "the default loop destroyed");
    std::printf("\n== link-names: %d run, %d failed ==\n", g_run, g_fail);
    return g_fail != 0;
}
