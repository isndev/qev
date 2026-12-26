# qev

[![ci](https://github.com/isndev/qev/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/isndev/qev/actions/workflows/ci.yml)
[![release](https://img.shields.io/github/v/release/isndev/qev?sort=semver&color=brightgreen)](https://github.com/isndev/qev/releases/latest)
[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![C99](https://img.shields.io/badge/C-99-00599C.svg)
![platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20macOS%20%7C%20Windows%20%7C%20BSD%20%7C%20illumos-lightgrey.svg)
![build systems](https://img.shields.io/badge/build-CMake%20%7C%20autotools-orange.svg)

**An event loop for C — libev's API, maintained.**

`qev` is an event loop library: you register interest in file descriptors, timers,
signals and child processes, and it tells you when something happened, using the best
mechanism the operating system offers. It speaks libev's API — `ev_run`, `ev_io_start`,
`ev_timer_init`, `struct ev_loop` — because that API is good, widely known, and
thoroughly documented. It is version **5**, and it picks up where libev 4.33 stopped.

```c
#include <qev/ev.h>

static void on_readable(struct ev_loop *loop, ev_io *w, int revents) {
    /* the socket has data */
}

int main(void) {
    int sockfd = /* your already-connected socket */ 0;

    struct ev_loop *loop = ev_default_loop(0);   /* picks epoll / kqueue / event ports / wepoll */
    ev_io w;
    ev_io_init(&w, on_readable, sockfd, EV_READ);
    ev_io_start(loop, &w);
    return ev_run(loop, 0);
}
```

**Coming from libev?** Change one include path. That is the whole migration — the C
API is unchanged, name for name and signature for signature.

**Writing C++?** qev is the loop underneath the [qb Actor Framework](https://github.com/isndev/qb),
which adds an actor engine, coroutine-based async I/O, and HTTP/2·3, WebSocket, PostgreSQL
and Redis modules on top. [More below](#need-more-than-an-event-loop).

---

## Why this exists

libev is one of the best event loops ever written, and it stopped. The last release
was 4.33 in 2020, and the platforms moved on underneath it:

- **macOS and NetBSD** now default to **`kqueue`**. Other BSD defaults remain
  conservative: `select` on FreeBSD and `poll` on the other BSDs.
- **Windows** had `select` and nothing else. `qev` ships a real **`epoll`** backend
  built on IOCP (via wepoll) with a correct `SOCKET ↔ fd` registry, so `ev_io` watches
  native winsock handles. Upstream's `_osfhandle` aliasing never actually worked.
- The **`io_uring`** backend was incomplete. It has been rewritten against the kernel
  ABI, with ring-layout validation, CQ-overflow recovery and bounded budgets.
- A number of **real bugs** sat behind rarely-exercised paths: a use-after-close in
  `ev_loop_destroy`, kqueue registrations dropped on `EINTR`, broken win32 `accept()`
  detection, descriptor leaks in the event-ports and linuxaio backends.

`qev` is where those fixes live, and where the next ones will. The tree builds
warning-clean under a strict GCC/Clang flag set and passes ASan/UBSan.

## Table of contents

- [Install](#install)
- [Backends per platform](#backends-per-platform)
- [Using it](#using-it)
- [Choosing a backend at runtime](#choosing-a-backend-at-runtime)
- [What is new since libev 4.33](#what-is-new-since-libev-433)
- [Building from source](#building-from-source)
- [Packaging](#packaging)
- [Coexisting with libev](#coexisting-with-libev)
- [Threading model](#threading-model)
- [What the fork adds to the API](#what-the-fork-adds-to-the-api)
- [The standalone feature set](#the-standalone-feature-set)
- [Performance](#performance)
- [Need more than an event loop?](#need-more-than-an-event-loop)
- [FAQ](#faq)
- [Credits](#credits)
- [Contributing](#contributing)
- [License](#license)

## Install

### CMake — installed package

```cmake
find_package(qev 5 REQUIRED)
target_link_libraries(myapp PRIVATE qb::ev)   # `qev::qev` is also provided
```

### CMake — vendored or fetched

```cmake
add_subdirectory(qev)                 # or:
include(FetchContent)
FetchContent_Declare(qev GIT_REPOSITORY https://github.com/isndev/qev.git GIT_TAG v5.2.0)
FetchContent_MakeAvailable(qev)
target_link_libraries(myapp PRIVATE qb::ev)
```

### pkg-config

```sh
cc myapp.c $(pkg-config --cflags --libs qev) -o myapp
```

For a Debug install, use `pkg-config --cflags --libs qev-debug` to link
`libqevd`. Release and Debug packages coexist in one prefix without depending
on installation order.

No dependencies. One self-contained C library; wepoll is vendored on Windows, and the
optional C++ wrapper is header-only.

## Backends per platform

| Platform               | Default (auto)        | Also available                          | Last resort |
|------------------------|-----------------------|-----------------------------------------|-------------|
| Linux                  | `epoll`               | `io_uring`, `poll`; `linuxaio` if built in | `select`    |
| macOS                  | `kqueue`              | —                                       | `select`    |
| NetBSD                 | `kqueue`              | `poll`                                  | `select`    |
| FreeBSD                | `select`              | —                                       | —           |
| other BSDs             | `poll`                | —                                       | `select`    |
| Solaris / illumos      | event `port`          | `poll`                                  | `select`    |
| Windows                | `epoll` (wepoll/IOCP) | —                                       | —           |

Selection always prefers the most scalable mechanism available and reaches `select`
only when nothing else can be created. `io_uring` is compiled when the kernel headers are
present and `linuxaio` only on request (`QB_EV_USE_LINUXAIO`, as libev keeps it off); neither
is auto-selected — see the FAQ. On Linux 5.11 or newer with glibc 2.35 the epoll backend
blocks through `epoll_pwait2`, so a wait is honoured in nanoseconds, not whole milliseconds;
where the call does not work — an older kernel, a seccomp filter that refuses it — the loop
keeps `epoll_wait`, and goes back to it when a filter refuses the call once the loop is up.

## Using it

### C

```c
#include <qev/ev.h>
#include <stdio.h>

static void timer_cb(struct ev_loop *loop, ev_timer *w, int revents) {
    puts("tick");
    ev_break(loop, EVBREAK_ONE);
}

int main(void) {
    struct ev_loop *loop = ev_default_loop(0);
    ev_timer t;
    ev_timer_init(&t, timer_cb, 1.0, 0.0);
    ev_timer_start(loop, &t);
    ev_run(loop, 0);
    return 0;
}
```

### C++

The header-only wrapper gives every watcher a type with member-function callbacks.

```cpp
#include <qev/ev++.h>

ev::timer t;
t.set<my_class, &my_class::on_timeout>(this);
t.start(1.0, 0.0);
ev::get_default_loop().run();
```

### Reference

The complete API manual is [`docs/ev.pod`](docs/ev.pod) — libev's own, with the fork's
additions documented in place. Either build renders it as `qev.3` and installs it under
`man3`, provided `pod2man` is on the system.

## Choosing a backend at runtime

```c
struct ev_loop *loop = ev_loop_new(EVBACKEND_KQUEUE);   /* NULL if unavailable */
if (!loop) loop = ev_loop_new(EVFLAG_AUTO);             /* let qev decide */
printf("using backend 0x%x of 0x%x supported\n", ev_backend(loop), ev_supported_backends());
```

`ev_loop_new()` returns `NULL` when a specific backend cannot be created, so probing
and falling back is a two-line pattern rather than a build-time decision.

## What is new since libev 4.33

**64 recorded changes** — 45 in 5.0, 19 in 5.1 — plus a hardened wepoll 1.5.8. Semantics
and struct layouts are libev's; this is maintenance, not a redesign.

The backends:

- **`io_uring` rewritten from scratch** — kernel-ABI based, ring-layout validation,
  CQ-overflow recovery, `MAP_POPULATE` fallback, bounded drain/spin budgets, full
  cleanup on every init-failure path — and, in 5.1, **measured against `epoll` on the same
  loop and brought to parity**: a non-blocking pass over one quiet socket cost 1345 ns
  against 28.3 because a deadline timerfd was re-armed at "now" on every poll; it now costs
  25.8.
- **Real native Windows support** — `epoll` via IOCP/wepoll with a thread-safe
  `SOCKET ↔ fd` registry, six wepoll fixes of our own, a wepoll test suite that runs
  through wepoll rather than around it, and the loop's clocks on
  `QueryPerformanceCounter` instead of the 15.6 ms system tick.
- **`kqueue` on macOS and NetBSD** instead of `select`: no `FD_SETSIZE` ceiling,
  `O(active)` scaling. FreeBSD defaults to `select`; the other BSDs default to `poll`.
- **`epoll_pwait2`** on Linux 5.11+: a blocking wait asked for in nanoseconds, honoured to
  the thread's timer slack — a parked loop meets a timer under a millisecond.
- **`EPOLLRDHUP` TCP half-close** reported consistently across backends.

The loop's contract:

- **The non-blocking pass at its floor.** An `EVRUN_NOWAIT` pass — what an embedder that
  drives the loop from its own scheduler pays on every turn — read the clock twice, raised
  the wake-up handshake with a full fence and polled a backend with nothing to poll; a
  timers-only loop now passes in 22 ns where it took 51, and a loop with no fd watcher pays
  no backend poll at all.
- **A blocking pass that waits to its deadline.** A wait that returns with nothing to tell —
  a stopped watcher's stale event, a completion that fed no watcher, an io collect interval's
  sleep cut short, a Windows `GetQueuedCompletionStatusEx()` that returned before its
  time-out — is made again for what the deadline leaves, on Windows too. The deadline is
  the next timer, but never further than the loop's longest wait, `MAX_BLOCKTIME`, 0.743 s,
  unless the loop has a monotonic clock and either a timerfd or no periodics (the default
  builds of qev and qb have neither): an `EVRUN_ONCE` pass with nothing ready ends with its
  timer fired when that timer is due within it, and at the longest wait otherwise. These
  still end a pass before its deadline, as before and by decision: an interrupted wait on
  POSIX (a signal's `EINTR` on epoll, poll, event ports, io_uring and linux aio; select and
  kqueue wait again for what is left, 255 interruptions at most); a wait after which the
  loop's kernel state is made again (an event of a stale generation, a removal the kernel
  refuses, kqueue's call that returned errors alone four times); linux aio's pass that
  regrows its ring or falls back to epoll alone; io_uring's pass that is refused one of its
  calls, and the one that then changes the loop to epoll; and any wait of event ports, which
  make none again.
- **An embedder-supplied clock** (`ev_now_set`) and a pass that reads the clock once.
- **Watcher counts the embedder can read without a call** (`ev_io_count_addr`,
  `ev_timer_count_addr`, `ev_periodic_count_addr`, `ev_active_count_addr`,
  `ev_pending_count_addr`), so a scheduler
  can decide whether to enter the loop at all.
- **A wake protocol ThreadSanitizer accepts**: the cross-thread flags are atomic accesses,
  and `ev.c` is built under the sanitizer presets of its embedder.

Everything else:

- **Genuine bug fixes** — use-after-close in `ev_loop_destroy`, kqueue registrations
  dropped on `EINTR`, broken win32 `accept()` detection, event-port and linuxaio
  descriptor leaks.
- **Hardening throughout** — signed-overflow, alignment, fd-range and `EINTR` fixes;
  strict-aliasing-safe accessors; a compile-time ABI contract pinning watcher layout.
- **Modern build** — CMake package config, pkg-config, CPack, component-aware install,
  autotools kept and working and, since 5.1, building the same full library as CMake;
  SPDX headers; MIT.
- **Test suites of its own** — watchers (every family, refusing to compile against a
  standalone library missing one) and loop mechanics (multi-loop isolation, timer pacing,
  priorities, `ev_feed_event`, a real `fork()`, a cross-thread `ev_async_send`, a thousand
  concurrent timers, the io_uring/epoll parity check); on Windows, the wepoll backend over
  native sockets and a white-box suite of the process-wide state (the `SOCKET ↔ fd` registry
  under allocation failure, the clock caches started cold from several threads); on Linux, a
  white-box suite of the realtime timerfd's wakes.

[CHANGELOG.md](CHANGELOG.md) carries the complete, file-by-file list.

## What the fork adds to the API

Everything libev exports is here under its own name. These are the additions, all guarded
by `EV_FEATURE_API` (on in every default build) and documented in [`docs/ev.pod`](docs/ev.pod):

| Addition | What it is for |
|---|---|
| `ev_loop_new(backend)` returns `NULL` when that backend cannot be created | probe and fall back at run time, rather than decide at build time |
| `ev_now_set(loop, mono)` and `ev_clock_now()` | an embedder that already read the clock hands it to the loop; a pass that was given one does not read it again |
| `ev_active_count(loop)`, `ev_active_count_addr(loop)`, `ev_pending_count_addr(loop)` | is there anything for the loop to do — readable without a call, from the scheduler's own pass |
| `ev_io_count(loop)`, `ev_io_count_addr(loop)`, `ev_io_fed_addr(loop)` | how many pollable fds the loop owns, and whether the last poll delivered anything |
| `ev_timer_count_addr(loop)`, `ev_periodic_count_addr(loop)`, `ev_timer_next(loop)` | how many timers and periodics are armed and when the earliest is due -- with a periodic, no later than the loop's next read of the wall clock --, so a park can be bounded without a timer of its own |
| `ev_wake_pending_addr(loop)` | whether an `ev_async_send` from another thread is waiting to be seen |
| `EVRUN_NOPOLL` | a pass that dispatches what is pending and skips the backend poll |
| `EV_NUMPRI` | the number of priority levels, as a constant |

The C++ wrapper mirrors the counts on `ev::loop_ref` (`io_count()`, `active_count()`).

## The standalone feature set

A standalone build is **all of libev**: the fourteen watcher families (`child` on POSIX
only — it is built on `waitpid`, which Windows does not have), every backend the platform
offers, the C++ wrapper, the man page. The one deliberate divergence from libev's defaults is
`timerfd`, off unless asked for (`QB_EV_USE_TIMERFD`): a timerfd with no timer armed stalls
`epoll_wait`, measured. The watcher suite refuses to compile against a library missing a
family, so a green `ctest` proves the set is whole.

| What you get | Standalone (`cmake -S .`) | Embedded in qb (`add_subdirectory`) |
|---|---|---|
| watcher families | 14 (`QB_EV_WATCHERS_FULL=ON`) | 7: io, timer, periodic, signal, stat, cleanup, async |
| backends | every one the platform has; `linuxaio` on request | the same |
| `ev++.h` | installed | present |
| libevent shim (`event.h`) | off, `QB_EV_LIBEVENT_COMPAT=ON` to build it | off |
| tests | on by default with `BUILD_TESTING=ON`; controlled by `QB_EV_BUILD_TESTS` | off by default |
| benchmark targets | on by default with `QB_EV_BUILD_BENCHMARKS`, independently of `BUILD_TESTING` | off by default |
| install, CPack, `qev.pc`, `qevConfig.cmake` | yes | no (qb installs its own copy under `qb/ev/`) |
| link names | libev's own (`ev_run`) | `qb_` + libev's name (`qb_ev_run`); source still writes `ev_run` |

`ev.h`'s own `#ifndef` defaults are libev's, so a build that carries no configuration header —
an autotools build, or a consumer that lost the `ev_config.h` define — gets the whole library;
the generated `ev_config.h` is what narrows the embedded profile, and it is included first.

## Building from source

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix /usr/local
```

| Option                     | Default | Meaning                                              |
|----------------------------|---------|------------------------------------------------------|
| `BUILD_SHARED_LIBS`        | `OFF`   | Shared `libqev.so`/`.dylib` instead of a static one.  |
| `BUILD_TESTING`            | `ON`    | Sets the default for `QB_EV_BUILD_TESTS`; does not control benchmarks. |
| `QB_EV_BUILD_TESTS`        | `ON`\*  | Build watcher and loop tests when explicitly enabled or when standalone with `BUILD_TESTING=ON`. |
| `QB_EV_STRICT_WARNINGS`    | `ON`    | Strict GCC/Clang warning set.                         |
| `QB_EV_USE_TIMERFD`        | `OFF`   | Linux `timerfd` for time-jump detection (a timerfd with no timer armed stalls `epoll_wait`; opt in). |
| `QB_EV_USE_LINUXAIO`       | `OFF`   | Compile the Linux aio backend in (experimental upstream, never recommended; opt in). |
| `QB_EV_WATCHERS_FULL`      | `ON`\*  | All fourteen watcher families (`OFF` keeps `async`).  |
| `QB_EV_LIBEVENT_COMPAT`    | `OFF`   | Build the libevent shim — see [below](#coexisting-with-libev). |
| `QB_EV_BUILD_BENCHMARKS`   | `ON`\*  | Cross-backend benchmark targets, independent of `BUILD_TESTING`. |
| `BUILD_PIC_STATIC_LIBS`    | `ON`    | Position-independent static archive.                  |

<sub>\* `ON` when qev is the top-level project, `OFF` when embedded via `add_subdirectory`; the test default also requires `BUILD_TESTING=ON`.</sub>

autotools is maintained alongside CMake:

```sh
./autogen.sh && ./configure && make && make install
```

## Packaging

Everything a distribution needs is generated rather than curated by hand.

- **Two install components.** `qev_Runtime` carries the versioned shared object and its
  SONAME symlink — what a *program* needs. `qev_Development` carries the headers, the
  static archive, the unversioned link symlink, the CMake package and the
  configuration-specific `qev.pc` or `qev-debug.pc` — what a
  *build* needs. That is the `libqev` / `libqev-dev` split, drawn by the build rather
  than by a packager reading a file list.

  ```sh
  cmake --install build --prefix /usr --component qev_Runtime
  cmake --install build --prefix /usr --component qev_Development
  ```

- **CPack**, binary and source:

  ```sh
  cd build && cpack -G TGZ                            # per-component archives
  cpack --config CPackSourceConfig.cmake -G TGZ       # source release
  ```

  Release CI opens both component archives and checks their actual contents: Runtime needs
  the platform loader object and loader name, Development needs `include/qev/ev.h`, and
  both need their license notices. Published assets are accepted only with the exact
  seven-file checksum set and provenance bound to the release tag and workflow.

- **A Debug and a Release build share a prefix** — `DEBUG_POSTFIX` makes the debug
  archive `libqevd.a`, so the second install cannot silently overwrite the first.

- **pkg-config** (`qev.pc` for Release, `qev-debug.pc` for Debug) and the **CMake
  package config** resolve `#include <qev/ev.h>`. The `.pc` prefix remains relative
  to its installed location even when `CMAKE_INSTALL_LIBDIR` is nested.

## Coexisting with libev

An installed `qev` never overwrites an installed libev. Every path is ours:

| | libev | qev |
|---|---|---|
| archive | `libev.a` | `libqev.a` |
| headers | `include/ev.h` | `include/qev/ev.h` |
| pkg-config | `libev.pc` | `qev.pc` |
| CMake package | — | `find_package(qev)` |
| man page | `ev.3` | `qev.3` |
| include guards | `EV_H_` | `QB_EV_*` |

so one translation unit can hold both `<qev/ev.h>` and a real `<ev.h>` without either
silently disappearing.

> **What is not supported is *linking* a standalone qev and a real libev into the same program.**
> Both export the same `ev_*` symbols, and libev is a single translation unit — so an
> archive is all-or-nothing. A program needing symbols from both fails to link with
> `duplicate symbol`; a program touching only the symbols both provide links silently
> and resolves them from whichever archive came first on the command line. Pick one.
>
> A qev embedded with `add_subdirectory` and `QB_EV_EMBED_INCLUDE_DIR` set, as in qb, is not
> concerned: its `ev_*` symbols are `qb_ev_*`, so the program can also link a libev. The
> libevent layer below keeps its names there too.

The **libevent** compatibility layer (`event.h`) is kept but **off by default**: it
exports 24 *unprefixed* upstream libevent symbols, and libevent is far more widely
deployed than libev. Turn it on with `-DQB_EV_LIBEVENT_COMPAT=ON` in CMake or
`./configure --enable-libevent-compat` in Autotools, and own those names deliberately.

## Threading model

A single `ev_loop` is **not** thread-safe and must be driven by one thread at a time.
The idiomatic shape is **one loop per thread**, with cross-thread wakeups delivered
through an `ev_async` watcher. This is also why the Windows backend is sound: wepoll's
port is used in its intended single-threaded-per-loop mode.

## Performance

Backend selection exists for one reason: scaling with the number of watched
descriptors. `select` and `poll` scan **every** registered fd on each wait (`O(N)`);
`epoll`, `kqueue`, event ports and `io_uring` report only the *ready* ones
(`O(active)`). With thousands of mostly-idle connections that is a cliff, not a
constant.

`bench/bench-backends.c` makes it visible: it runs an all-active dispatch workload and
an "active-few" discriminator across every supported backend and prints which to prefer
on the current machine. On macOS `kqueue` stays flat into the tens of thousands of
descriptors while `poll` collapses; on Linux `epoll` and `io_uring` are flat and
comparable for readiness loops — which is why `io_uring` is not auto-selected.

The other number that matters to an embedder is the cost of a pass that finds nothing: a
timers-only `EVRUN_NOWAIT` pass costs **22 ns** on a Debian 13 / g++ 14 host (51 before 5.1),
and a non-blocking pass over one quiet socket costs 25.8 ns under `io_uring` against
28.3 under `epoll` (the io_uring backend paid 1345 before 5.1). The parity is guarded by
`tests/test-loops.c`, which fails if a quiet non-blocking pass under `io_uring` costs more than
twice epoll's again; the figures are the 5.1 CHANGELOG's measurements.

## Need more than an event loop?

qev is the event-loop core of the **[qb Actor Framework](https://github.com/isndev/qb)** —
a C++20 framework for building concurrent, network-facing services on top of exactly this
loop.

Where qev gives you readiness notifications, qb gives you what people usually build next
with them, already done and tested:

- **An actor engine.** Lock-free message passing across cores, one loop per thread, no
  shared mutable state to reason about.
- **Async I/O with C++20 coroutines.** `co_await` a socket, a timer, a query. TCP, UDP,
  TLS, QUIC, files, with transports and protocols that compose.
- **Protocol modules.** HTTP/1.1, HTTP/2, HTTP/3 and WebSocket; PostgreSQL; Redis —
  each a library with its own tests and book, not a sample.

If you are writing C and want an event loop, qev is the whole answer. If you are writing
C++ and find yourself about to write a connection manager, a thread pool and a protocol
parser around it, qb has spent years on that already.

**The two evolve together.** qb embeds a build of this source, so a fix landing in either
project reaches both — a backend bug found under qb's test suite is a qev release, and a
qev improvement shows up in the next qb. They ship on their own schedules; neither waits
for the other.

## FAQ

**Do I have to change my libev code?**
One include path. `#include <ev.h>` becomes `#include <qev/ev.h>`. Every function,
type, macro and struct field keeps its name and meaning.

**Is it binary-compatible with libev 4.x?**
No, and it could not honestly claim to be. `ev_version_major()` reports 5, and libev's
own documented check is `assert(ev_version_major() == EV_VERSION_MAJOR)` — which a 4.x
consumer fails by construction. Recompile; do not swap the object.

**libev is BSD-2 — how can qev be MIT?**
The combined work is distributed under MIT. Portions derived from libev, wepoll and
libevent remain under their original BSD-2-Clause terms, preserved per-file and
reproduced in [THIRD-PARTY-NOTICES](THIRD-PARTY-NOTICES). Both licences are permissive
and compatible.

**Why isn't `io_uring` the default on Linux?**
For *readiness-style* loops — the libev model — `io_uring` is not faster than `epoll`:
measured on the same loop over one quiet socket the non-blocking pass costs 25.8 ns under
`io_uring` and 28.3 under `epoll`, and `io_uring` adds complexity and kernel-version sensitivity. It is built when
available and selectable with `EVBACKEND_IOURING`; `epoll` remains the sane default.

**What happens when a backend is unavailable?**
Selection degrades gracefully, ending at `select` where one is built — every platform of the
table above but Windows, whose one backend is `epoll`. `ev_loop_new(backend)` returns `NULL`
if that specific backend cannot be created, so you can probe and react.

**Does it need any dependencies?**
No. wepoll is vendored for Windows; the C++ wrapper is header-only and keeps the `ev::`
namespace — a C++ namespace nests, so it never had the collision the C symbols did.

## Credits

qev stands on excellent prior work and credits its authors:

- **libev** — © Marc Alexander Lehmann. <http://software.schmorp.de/pkg/libev.html>
- **wepoll** (epoll for Windows) — © Bert Belder. <https://github.com/piscisaureus/wepoll>
- **libevent** compatibility layer — derived from work © Niels Provos.

See [THIRD-PARTY-NOTICES](THIRD-PARTY-NOTICES) for the full upstream licence texts.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for build and test instructions and the PR
checklist, [CHANGELOG.md](CHANGELOG.md) for the release history, and
[SECURITY.md](SECURITY.md) to report a vulnerability privately. All participants follow
the [Code of Conduct](CODE_OF_CONDUCT.md).

## License

MIT — see [LICENSE](LICENSE). Portions derived from libev and wepoll are retained under
their original BSD-2-Clause licences, preserved per-file and in THIRD-PARTY-NOTICES.
