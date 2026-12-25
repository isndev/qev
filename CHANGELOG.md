# Changelog

All notable changes to **qev** are documented in this file. The format is based
on [Keep a Changelog](https://keepachangelog.com/), and this project adheres to
[Semantic Versioning](https://semver.org/).

## [Unreleased]

### Added

- **`ev_break_state (loop)`: the break the loop holds (Huly QB-1246).** `EVBREAK_CANCEL` when it holds none, otherwise
  what `ev_break` last asked. `ev_run` clears it as it begins, and the `ev_run` that ends on `EVBREAK_ONE` resets it;
  `EVBREAK_ALL` stays for the runs around it. A program that nests runs loses a break asked of an outer run as soon as
  a nested `ev_run` begins under it, and one that keeps such a request itself had to guess when to say it again -- and
  said `EVBREAK_ONE` over an `EVBREAK_ALL` asked meanwhile. qb keeps one for the run a `break_one()` is meant for,
  and says it again, from that run, only when this reads `EVBREAK_CANCEL`. C++: `ev::loop_ref::break_state ()`. One
  more exported name (`Symbols.ev`), documented in `docs/ev.pod` beside `ev_break`.
  Cases: `test_break_state` (`tests/test-loops.c`, nine checks, all unconditional: the floor goes from 71 to 80) and
  `test_break_state` (`tests/test-cxx.cpp`, floor 9 to 10).

### Changed

- **An io_uring non-blocking pass over a quiet ring calls nothing (qb Huly QB-1284).** The backend makes its
  non-blocking pass -- `EVRUN_NOWAIT`, and every pass that already has something to invoke -- and its blocking pass in
  two functions. The non-blocking one submits what is pending with its `io_uring_enter` in line, tests the completion
  queue itself and calls the drain only when the queue holds something, then asks for what the kernel holds back when
  the ring says so (`IORING_SQ_CQ_OVERFLOW`, `IORING_SQ_TASKRUN`), as before. It has no deadline, counts nothing of what
  its completions told and does not tell the deadline timerfd's apart: only a blocking pass reads those (see the
  blocking-pass entries under Fixed), and its drain is a copy of its own. Instructions per `ev_run (loop,
  EVRUN_NOWAIT)`, v5.2.0 then now, counted with callgrind on x86-64: over a quiet descriptor 293 then 261 with g++ 14
  and 309 then 285 with clang 19; over one ready descriptor 572 then 570, and 603 then 581; over eight 2154 then 2159
  -- one of them a descriptor is a padding `nop` g++ puts before the walk of its watchers --, and 2150 then 2086. The
  blocking pass is the same code in a function of its own: 2 instructions a pass more with g++ 14, 14 with clang 19.
  Cases: `test-loops` holds a non-blocking and a blocking pass over 300 ready descriptors, more than the completion
  queue holds -- every one told again and again, no blocking pass waiting --, and `test-linux-internals` a non-blocking
  pass that begins with `IORING_SQ_TASKRUN` up, a pipe another thread made readable: it enters the kernel once and
  tells the pipe before it returns, where passes over a quiet pipe never enter.

- **epoll: a pointer walks the events a wait gave (qb Huly QB-1284).** The events were read by index from the loop's
  own array: clang 19 read the array's address again and scaled the index at every event, and a pass over eight ready
  descriptors cost it five instructions more than v5.2.0's. The address is read once and a pointer walks the
  events, entered only when the wait gave some. Instructions per `ev_run (loop, EVRUN_NOWAIT)`, v5.2.0 then now, over
  a quiet descriptor, one ready, eight ready, one timer due and eight due, counted with callgrind on x86-64: clang 19,
  327 then 327, 433 then 433, 1133 then 1112, 441 then 441, 1578 then 1578; g++ 14, 312 then 310, 425 then 420, 1160
  then 1134, 431 then 429, 1632 then 1630. With g++ a pass with no event costs two instructions more than the indexed
  walk did -- it keeps the wait's timeout on the stack across the pass -- and a pass over eight ready six fewer.

- **Updating the events watched on a descriptor takes a shorter path (Huly QB-1284).** When there is room in
  the change list, the loop appends the descriptor directly. Only a full list takes the separate allocation path.
  Watcher masks, pending events and the backend update order stay the same.

- **`ev_loop_destroy` detaches every watcher still started on the loop or pending in it (Huly QB-1246).** Each is
  left inactive and not pending, the state its `ev_TYPE_stop` leaves, and no callback is invoked for it; the cleanup
  watchers still run first. `ev_is_active` and `ev_is_pending` then return false, a stop that comes after the loop
  returns at once, and the watcher starts again on another loop -- a timer with the delay it had left. Signal and
  child watchers, which sit on process-wide lists, are stopped for real: a signal the loop watched is back to its
  default action. Until now none was touched, and a late stop -- the destructor of an object with static storage, of
  a thread-local destroyed after the loop, of a coroutine frame freed late -- read and wrote the freed loop (see
  Fixed). The price is one rule: the loop now WRITES to those watchers, so a watcher that is started or pending when
  its loop is destroyed must still be allocated at that moment. Free it after `ev_loop_destroy`, or stop it first.
  libev never touched the watchers there, so a program that freed a started watcher and then destroyed the loop
  without running it again worked by accident; the two shapes to look for are a cleanup watcher's callback that
  frees watchers which are still started, and an `atexit` handler that destroys the default loop after objects with
  static storage that own started watchers. The default loop comes back clean after it: its structure is static, so
  the detach resets what the loop counted of the user's watchers and empties the inotify list. `docs/ev.pod` says
  all of it under `ev_loop_destroy`. Cost, callgrind on g++ 14 at -O3: about 500 instructions per loop destroyed
  and 31 per watcher still on it, at teardown only. New cases, red on the released loop:
  `test_destroy_detaches` (`tests/test-loops.c`: every watcher family of the build, an embedded loop included, on
  every backend it has and once more with the signal watched through a signalfd, each run asserting the backend it
  came up on, the descriptors counted), `test_default_loop_recreated`, and on Windows
  `test_destroy_detaches_sockets` (`tests/test-wepoll.c`: the registry reference released); the unconditional floors
  go 63 -> 71 and 17 -> 21.

- **While a periodic is active, `ev_timer_next` answers no later than the loop's next read of the wall clock, half a
  second after its last (Huly QB-1277).** That read is how a pass sees the wall clock jump and reschedules the
  periodics (`time_update`, `ev_now_set`); an embedder that ran the loop only when `ev_timer_next` was due never let it
  look, and a periodic fired on the wall clock it had before the jump (see Fixed). An embedder that bounds a park with
  `ev_timer_next` wakes once per half second while a periodic is active -- a blocking `ev_run` without a timerfd wakes
  every 0.743 s for the same check -- and a loop without a monotonic clock, where every pass reads the wall clock, names
  no such read: `loop_init` starts its `now_floor` beyond any reading, so `ev_timer_next` tests no clock flag on the
  passes that ask it. Without a periodic the answer is what it was. `docs/ev.pod` says so; the new
  `test_timer_next_wall_read` (`tests/test-loops.c`, unconditional floor 59 -> 63) is red on the base.

- **Embedded, the library links under its embedder's names; standalone, nothing changes (Huly QB-1139).**
  Built through `add_subdirectory` with `QB_EV_EMBED_INCLUDE_DIR` set -- the way qb builds it -- every function
  and variable the library exports links as `qb_` + its libev name (`qb_ev_run`), and wepoll's five functions
  as `qb_ev_epoll_*`, with `SIGFPE_REQ`, a variable every libev defines there, inside the library's own
  translation units on Windows. The generated `ev_config.h` says so with `QB_EV_EMBEDDED`, and `ev.h` declares
  each name through `EV_DECLARE_`, which then gives it its link name as an asm label or, under cl, which has
  none, makes it an inline C++ function that calls the linked one: source keeps libev's spelling, and no name is
  a macro in a C++ unit (a C unit cl compiles reads one `#define` per name, which `CMakeLists.txt` writes from
  `ev.h`'s own lines). `ev_rt_now` keeps its name: it is exported only without `EV_MULTIPLICITY`, and a loop
  member under it. With cl, a second `extern "C"` declaration of a function of the embedded copy, or a second
  one of `ev_default_loop_ptr`, no longer compiles in a C++ unit that includes `ev.h`. Before, qb's copy and any
  other libev in the same program shared every link name and the link
  line chose between them -- measured on ld64, a foreign libev first on the line made qb's loop call the
  foreign `ev_loop_new`. A standalone build keeps libev's own names: `ev.h` reads as it did
  after the preprocessor, and the archive exports exactly what it did. The new `link-names` test links such a copy
  and this library into one program, with a C++ unit and a C unit on the one and a C++ unit on the other.

- **`ev_clock_now()` reads `CLOCK_MONOTONIC_RAW` on Apple, and `EV_MONOTONIC_CLOCK` names the clock (Huly QB-1181).**
  The loop's monotonic clock on Apple is the one `std::chrono::steady_clock` reads with libc++ (see Fixed). An embedder
  that hands `ev_now_set` a sample must take it from `ev_clock_now()`, as the manual always said: a `CLOCK_MONOTONIC`
  reading is now seconds ahead of the loop (8.34 s on the M4 measured), and every timer due within that would fire at
  once. `EV_MONOTONIC_CLOCK` can be defined, where `ev.c` is compiled, to another clock id for a program whose
  `steady_clock` reads one -- libstdc++ on macOS reads `CLOCK_MONOTONIC`:
  `-DCMAKE_C_FLAGS=-DEV_MONOTONIC_CLOCK=CLOCK_MONOTONIC`, and `test_clock_source` then checks the loop against that
  clock; on Linux it must be a clock `timerfd_create` accepts. `ev_now()`, wall-clock time read every half second and
  advanced on the monotonic clock in between, now drifts from the wall clock on Apple by the rate of the correction
  under way, and the next read moves it back or forward by up to half a second times that rate (8.3 µs at 16.6 ppm, 270
  µs or more at the 540 ppm or more the +27.65 ms correction ran at), as it has on Windows since 5.1.0: it is not
  monotonic, and `docs/ev.pod` says so. An `EV_MONOTONIC_CLOCK` the system refuses leaves the loop on the realtime
  clock, as a system without a monotonic clock does.

### Fixed

- **Under a seccomp filter that refuses `epoll_pwait2`, the loop waits through `epoll_wait` (qb Huly QB-1284).** The
  epoll backend asks the kernel for `epoll_pwait2` once, as a loop comes up, and took every answer but `ENOSYS` for
  "the call is there". A seccomp filter written before the call existed (Linux 5.11) -- a container runtime's default
  profile, a service's `SystemCallFilter=` -- answers it with the errno the filter was written with, `EPERM` in most:
  the loop believed it had the call, its first blocking wait failed, and a wait that fails ends the process
  (`(libev) epoll_wait: Operation not permitted`, then `abort()`) -- any program that waits, since v5.1.0. The call now
  serves only if it WORKED when the loop asked (asked again when a pending signal interrupts it); refused, whatever the
  errno, the loop keeps `epoll_wait` and whole milliseconds, as on a kernel without the call. A filter put on a process
  after its loop came up has an entry of its own in this section.
  The same rule now holds wherever a loop counted on a call it had not seen work. The io_uring backend makes one
  `io_uring_enter` of nothing and disarms its timerfd once as it comes up, and the linux aio backend makes one
  `io_submit` and one `io_getevents` of nothing (asked again when a pending signal interrupts it): under a filter that
  lets the backend's setup through and refuses one of these, the loop gets the next backend it was asked for (`NULL`
  when it was asked for that one alone), where the first pass that met the refusal ended the process. A
  ring whose kernel does not keep what overflows its completion queue (`IORING_FEAT_NODROP`, Linux 5.5) is no backend:
  `ev_supported_backends ()` left io_uring out there by the kernel's version, but a loop asked for it by name got a
  ring that drops such a completion, and a watcher never told again. And with `QB_EV_USE_TIMERFD=ON` the realtime
  timerfd serves only if its arming worked (`ECANCELED` is no refusal: the wall clock was set, and the timer is
  armed): a loop whose `timerfd_settime` was refused counted on it all the same and slept for as long as its timers
  allowed, with nothing to wake it when the wall clock is set; it now keeps the 0.743 s wait that sees the jump.
  Cases: `test-loops` puts a seccomp filter on a process of its own per case -- `epoll_pwait2`, `io_uring_enter`,
  io_uring's `timerfd_settime`, `io_submit` and `io_getevents`, each refused `EPERM`, `ENOSYS` and `EACCES`, each
  beside a control without the filter -- and holds that a loop asked for io_uring gets it wherever the kernel's own
  calls work; `test-linux-internals` reads the loop's state with each call renamed to a wrapper (`epoll_pwait2` refused
  at the loop's question with four errnos, interrupted there twice and at every call, and failing once at a later wait;
  the timerfd's arming refused, and answered `ECANCELED`; a ring given without `IORING_FEAT_NODROP`; linux aio's
  `io_getevents` interrupted twice). The nanosecond-wait case of `test-loops` skips wherever the call does not work, not
  only on `ENOSYS`.

- **io_uring: the entry that asks the kernel for its backlog reads its answer (qb Huly QB-1284).** More completions
  at once than the queue holds are kept by the kernel until the loop enters it for them (`IORING_ENTER_GETEVENTS`).
  That entry's answer was not read. Refused by a filter that tells this form of `io_uring_enter` apart, with handlers
  that stop their watchers -- nothing is submitted again that would meet a refusal --, the backlog stayed in the
  kernel, the ring stayed readable, and the blocking pass went round until its deadline: 128 descriptors told for good
  and a processor burnt, second after second; v5.2.0 lost the same watchers. The refusal is noted there as at any
  other entry, the pass ends, and the loop goes on as an epoll loop, every descriptor still watched armed again and
  told. An errno the call does have is handled as before; `EINTR` is asked again at once. The answer is read on the
  overflow path alone. Cases: `test-linux-internals`, 129, 300 and 1000 ready descriptors whose handlers stop their
  watchers, the entry refused `EPERM` and `ENOSYS`: all told, the processor time of the second under 50 ms; let
  through, the loop stays an io_uring loop.
  A refused call is now met wherever the backend makes it: `poll(2)` on the ring, refused at a blocking pass, and
  `io_setup`, refused in the child of a linux aio loop across `ev_loop_fork`, both ended the process, and both loops
  now go on as epoll loops; the linux aio backend's question as a loop comes up, interrupted without end by a filter
  that answers `EINTR`, is asked sixteen times at most, where the creation of the loop never returned. Three refusals
  still end the process, as in v5.2.0: `epoll_wait`; `epoll_create1` once the loop is up, in the child of a fork or as
  the loop leaves io_uring; `eventfd2` and `pipe2` both, where `eventfd2` alone leaves the loop a pipe. `epoll_create1`
  refused while the loop is made gives it the next backend. `epoll_ctl` refused with `EPERM` reads as the kernel's
  answer for a regular file: the descriptor is taken for always ready, and the loop goes round on it without a pause.

- **Linux aio: a request a pass without a poll left queued follows its watcher (qb Huly QB-1284).** The backend queues
  its requests as the changes are made and submits them in its poll, and a pass under `EVRUN_NOPOLL` makes the changes
  and no poll: what it queued was submitted by a later pass whatever the program had done since. A descriptor stopped
  and closed in between ended the process where assertions are compiled in (`libev: event loop rejected bad fd`);
  stopped and still open, it was polled for no event, and started again it was polled twice, one poll never cancelled:
  the file stayed open behind the program's `close ()`, and the peer never saw the end. The queue grew by an entry at
  every such change. In v5.2.0 too. A request now knows its place in the queue, kept in `aio_key`, which the kernel
  writes 0 into as it takes the request: changed, it asks for the new events where it stands; stopped, it leaves the
  queue. Only a request the kernel took is cancelled. A pass of this backend costs 4 to 7 instructions more with g++ 14
  and 2 at most with clang 19, one of another backend none. Cases: `test-linux-internals`, each in a process of its
  own: stopped and closed, let go, changed, its number given to a new descriptor, and one submission of three refused
  `EINVAL`, `EAGAIN` and `EBADF`.

- **A forked loop whose child cannot make its realtime timerfd again ends its run (qb Huly QB-1284).** With
  `QB_EV_USE_TIMERFD`, `ev_loop_fork` makes the timerfd again in the child and feeds its watcher. A child that could not
  make or arm it -- `timerfd_create` or `timerfd_settime` refused, or no descriptor left (`EMFILE`) -- had the fed
  callback take a reference back for a watcher that was never started: the loop's count of active watchers stayed one
  too high for good, and a run that should have ended never did (v5.2.0 ended it; the reference came with the entry
  above this release's refused arming). The reference is taken back only for a started watcher. Such a child's loop
  is one that never had a timerfd: a blocking pass is at most `MAX_BLOCKTIME` (0.743 s), so a periodic is late by at
  most that after the wall clock is set. Cases: `test-linux-internals`, each call refused with `EPERM`, `ENOSYS` and
  `EMFILE`.

- **Windows: the pair a loop wakes itself through is not inherited by a child (qb Huly QB-1284).** The two connected
  sockets `ev_pipe ()` makes were inheritable handles: a child process created with `bInheritHandles` got both ends and
  kept the pair open after its parent's loop had ended. Each socket is made with `WSA_FLAG_NO_HANDLE_INHERIT` where
  `WSASocket` is used, the flag cleared right after it elsewhere, and the accepted end right after `accept`. Case:
  `test-win32-internals` reads the inherit flag of both ends.

- **A seccomp filter put on a process once its loop is up no longer ends it (qb Huly QB-1284).** A process that
  restricts itself after it has started -- its loop made, the calls asked and working -- met the refusal at a later
  pass: an errno the call does not have, which the loop took for fatal as every failure of that call (`ev_syserr`,
  then `abort()`); in v5.2.0 too. For each backend, a call the loop chose as it came up and that a filter refuses
  later now leaves the loop serving its watchers through the oldest path's calls, where the filter lets those through:
  `epoll_wait` for `epoll_pwait2`; an epoll loop for io_uring, when `io_uring_enter` or the `timerfd_settime` of its
  timerfd is refused -- the ring and its timerfd released, an epoll set made, every descriptor armed again and the
  count of active watchers kept, the road upstream libev takes for a ring that cannot grow --; an epoll loop for linux
  aio, when `io_submit` or `io_getevents` is refused, on the epoll set it embeds. Where the filter refuses those calls
  too -- `epoll_wait`, or the `epoll_create` an io_uring loop then needs -- the loop ends as it did in v5.2.0, by its
  fatal error. After the fall-back from `epoll_pwait2` a blocking wait is asked for in whole milliseconds rounded up,
  as on a kernel without the call: a timer under a millisecond away fires up to a millisecond late, never early. A
  loop that became an epoll loop answers `EVBACKEND_EPOLL` to `ev_backend ()`. A child of `ev_loop_fork` that gets
  no ring under the filter goes on as an epoll loop as well, and a loop embedded in another (`ev_embed`) is followed
  by its embedder to its new descriptor. With `QB_EV_USE_TIMERFD`, a realtime timerfd refused its arming at a later
  wake is given up, as one refused its first arming: the answer was not read, and the loop slept on a timerfd that
  said nothing when the wall clock was set.
  An errno the call does have is still the error it was, and the call is kept: `EBADF`, `EFAULT` and `EINVAL` of
  `epoll_pwait2` and of `timerfd_settime`; those and `EAGAIN`, `EBADFD`, `EBADR`, `EBUSY`, `EEXIST`, `ENOMEM`, `ENXIO`,
  `EOPNOTSUPP`, `EOWNERDEAD` and `ETIME` of `io_uring_enter`; `EFAULT` of `io_submit`, `EFAULT` and `EINVAL` of
  `io_getevents`. A non-blocking pass that is not
  refused costs no instruction more; a blocking pass costs 5 more on epoll with g++ 14 and 4 with clang 19, and 5 to 6
  more on io_uring with clang 19: the refusal's test sits in the wait.
  Cases: `test-loops` puts a real filter on a process of its own once its loop has served -- each of the five calls,
  with `EPERM`, `ENOSYS` and `EACCES`: six timers fire in order, a pipe is told, the loop is on the backend expected --
  and one with `epoll_wait` refused too, which ends by `SIGABRT`; `test-linux-internals` makes the refusals at the
  calls, after some that were let through: under a reify whose full submission ring is flushed, in a blocking pass's
  own submission, with no epoll set to be made, across `ev_loop_fork`, in an embedded loop, with a watched descriptor
  closed by a handler of that pass and its number taken by a socket before the change, with the loop ended between the
  refusal and the change (its descriptors counted: none left), the descriptors held after the change counted beside
  those of a loop born on epoll, and an errno of the call's own planted once for each backend.

- **io_uring: a submission refused while completions overflowed is made again (qb Huly QB-1284).** Linux 5.5 to 5.12
  refuse a submission (`EBUSY` from `io_uring_enter`) while completions that found the completion queue full wait for
  room in it: the kernel brings them in only as the queue is read. The backend took every refusal but `EINTR` for
  fatal, so a loop with more descriptors ready at one reify than its two queues hold -- 64 submissions, 128
  completions: about 190 ready descriptors started or re-armed in one pass -- ended its process there, on those kernels
  (Debian 11's 5.10 among them); in v5.2.0 too. The queue is now read, what the kernel holds back is asked for and read
  too, and the submission is made again. A refusal with nothing in the queue to read is not that one: it stays the
  error it was, and no submission is made again for it. Where a filter refuses the call that asks for what the kernel
  holds back, the loop goes on as an epoll loop, as at its other entries. The reading can happen under the reify that
  fills the submission ring: the pass that follows does not wait on what it told, and a blocking pass refused in its own
  submission ends without sleeping; when the reading took the expiry of the loop's own timerfd, armed for an earlier
  pass's deadline, that pass arms it again before it waits, and does not end on `poll (2)`'s whole milliseconds. A
  submission that passes costs no instruction more, a blocking pass 3 (g++ 14) or 4 (clang 19) for that expiry. Linux
  5.13 and later never refuse so, and `test-linux-internals` makes the refusal itself, at the system call: once and four
  times in one pass over 300 ready descriptors, with nothing to read (the error, once), in a blocking pass's own
  submission, with the timerfd's expiry in the queue it reads, and under the reify of a blocking pass that then reads a
  hundred cancelled polls. `test-loops`' passes over 300 ready descriptors meet the kernel's own refusal on 5.5 to 5.12:
  on Debian 11's 5.10.46 it was met a hundred times in a run and recovered from each time. 5.5 to 5.9, 5.11 and 5.12
  have run neither suite.

- **io_uring: a loop keeps its count of active watchers across `ev_loop_fork` (qb Huly QB-1284).** The backend is made
  again in the child, its deadline timerfd's watcher with it, and the reference the loop gives up for that watcher was
  given up once more at each fork without being taken back: the count of active watchers was one short, and the child's
  `ev_run` over one timer ended at once, the timer unfired, where epoll and linux aio waited. In v5.2.0 too.
  `iouring_fork` takes the reference back before it stops the watcher. Case: `test-loops`, a child's run over one 50 ms
  timer after `ev_loop_fork`.

- **The default loop made again after `ev_loop_destroy` is a new loop (qb Huly QB-1284).** Its structure is static, and
  only a part of it was set again. On io_uring and linux aio the next loop counted one active watcher too few: its first
  `ev_run` returned at once, the timers unfired. With `QB_EV_USE_TIMERFD` it made no realtime timerfd, so that a
  periodic was told late after the wall clock was set, and `ev_loop_fork` stopped the timerfd's watcher by the old
  loop's descriptor, reading past the new loop's arrays. Everywhere, a fork the old loop had still to be told of was
  told to the new one's fork watchers, `EVFLAG_FORKCHECK`'s question was asked at every pass of a loop made without the
  flag, and `ev_iteration` went on from the old count. In v5.2.0 too. The loop starts from zeroes now, as one of
  `ev_loop_new` does, but for the user data and the release and acquire callbacks, which stay until they are set again,
  as in v5.2.0. Cases: `test-loops` makes, uses and destroys the default loop three times on every backend, and
  `test-linux-internals` ends the first by each road it has -- the ring or the aio context refused in a pass, no ring
  given again after a fork -- and once fills the structure with 0xa5 between the two.
- **A timer armed just after `ev_loop_new` or `ev_default_loop` made a loop never fires before its delay (qb Huly
  QB-1284).** The loop read the time and then made its backend, so its clock was behind by what the kernel took over
  that -- up to 42 ms for a ring on a Linux 5.10, where a 20 ms timer fired at once --, in v5.2.0 too; it reads it again
  as it is handed over, before a program that supplies the clock itself (`ev_now_set`) can have supplied one. One
  reading of the clock for each loop made, nothing in a pass. Cases: `test-loops` slows the making of a loop on every
  backend, `test-linux-internals` the calls that make an epoll set, a ring and an aio context.
- **A wall clock set just after the loop read it is the loop's at once (qb Huly QB-1284).** With `QB_EV_USE_TIMERFD`,
  the timerfd told the loop of the change, and the next pass, within half a second of the loop's last reading, computed
  the old time again: a periodic the change had made due was told at the end of the wait, 3 s late where the clock was
  set 3 s forward, and a rescheduler was asked a second time at the next reading. In v5.2.0 too. The offset the loop
  computes its time with moves with the change. Cases: `test-linux-internals`, forward, back, and met by the timerfd
  made again after `ev_loop_fork`.
- **Linux aio: a signal is told on a loop made with `EVFLAG_SIGNALFD` (qb Huly QB-1284).** The kernel's aio poll asks a
  descriptor again from a thread of its own, where a signalfd has none of the program's signals to show: the poll never
  completed, and no `ev_signal` or `ev_child` watcher of the loop was ever told. In v5.2.0 too. Such a loop takes its
  signals through its pipe, as where the kernel refuses `signalfd`. Case: `test-linux-internals`, four raises on epoll,
  through the signalfd, and on linux aio.
- **A kqueue pass reports what is ready, and waits, after a watched descriptor was closed (qb Huly QB-1283).** A watcher
  stopped before its descriptor is closed leaves the loop the removal of the descriptor's filter for its next pass, and
  that change finds the descriptor gone: no filter on XNU (ENOENT -- the close dropped them, and a removal looks for no
  descriptor), no descriptor on FreeBSD and OpenBSD (EBADF), and no filter anywhere once a new descriptor took the
  number (ENOENT). A `kevent()` call whose changes met an error returns that error alone -- XNU, FreeBSD and OpenBSD
  neither scan nor wait then --, so the pass reported nothing, not even what was ready on every other descriptor: an
  `EVRUN_NOWAIT` pass returned empty, a blocking one at once, its timer unfired. `kqueue_poll` makes the call again,
  with the changes those errors resubmit and the same timeout, while it returns errors alone (three times at most); a
  call that killed a descriptor -- a change the kernel refused -- is followed by calls that do not wait.
  `test-loops` runs its legs on every backend the build has (a descriptor closed beside a writable one; a closed
  descriptor's number taken again for writing; a blocking pass waiting for its timer; a ready descriptor ending a
  blocking pass at once; in a build without assertions, a killed descriptor told without waiting); the kqueue legs
  are required wherever kqueue is built in.
- **An io_uring blocking pass waits for its deadline after a watcher was stopped (qb Huly QB-1283).** Stopping a watcher
  submits an `IORING_OP_POLL_REMOVE`, whose own completion -- and the one of the poll it cancels -- is posted as soon as
  it is submitted -- for every watcher stopped or changed --: the next blocking pass found completions waiting, did not
  sleep, found nothing in them to tell, and ended at once, its timer unfired. epoll, poll, select and kqueue wait there.
  `iouring_cq_drain` returns how many completions changed the loop (an event fed, a descriptor killed or re-armed), and
  `iouring_poll` waits again, for the time it has left, after a wake that changed nothing. `test-loops`' blocking leg (a
  100 ms timer after a stopped watcher, one `EVRUN_ONCE`) holds it on every backend, and its ready leg (a pipe's byte
  ends the pass at once) the count of what tells.
- **A blocking pass whose changes killed a descriptor tells it without waiting (qb Huly QB-1283).** A descriptor the
  backend refuses while `ev_run` makes the pass's changes is killed there, its watchers stopped and fed `EV_ERROR`: with
  epoll, `epoll_ctl`'s ENOSPC (`fs.epoll.max_user_watches` reached) or ENOMEM on a descriptor that is open, in every
  build, and EBADF, ELOOP or EINVAL in a build without assertions. An `EV_ERROR` callback that starts its watcher again
  on a descriptor still refused has it told again at the next pass (below). The wait was then computed as if nothing
  were pending, and the pass slept its whole timeout -- the next timer, or `MAX_BLOCKTIME` -- before telling the kill.
  `ev_run` now lets no pass wait whose `fd_reify` left something in the change list: a killed descriptor is put at its
  end, whether it had a place there or not. One comparison on a pass that can wait, and what was pending before is left
  as it was. `test-linux-internals` holds it (`epoll_ctl` refusing a pipe with ENOSPC beside a 0.5 s timer; on
  io_uring, a closed descriptor read as such under a reify that had still to change it). With it, the wait for the
  deadline and the refused calls (the entries of the same tickets), a blocking pass over one ready descriptor costs 28
  instructions more than v5.2.0's on epoll with g++ 14 and 21 with clang 19, 32 and 24 on io_uring.
- **A watcher its `EV_ERROR` callback starts again is asked for again (qb Huly QB-1283).** `fd_kill` stops a refused
  descriptor's watchers and feeds them `EV_ERROR`; one the callback starts again with `ev_io_start` alone -- the same
  descriptor, the same events -- left the next `fd_reify` nothing that changed, and `backend_modify` was never called
  again: the watcher active and silent for good on Linux epoll, kqueue, event ports, io_uring and linux aio (poll and
  select kept the descriptor in their sets; wepoll's `ev_io_stop` removes a socket's registration with its last
  watcher). `fd_kill` now marks the descriptor `EV__IOFDSET`: the next reify asks the backend again, whatever watchers
  it then has -- a descriptor still refused is killed and told again, one no longer refused is watched; with no watcher
  left the request is the removal the stop asked for already. A callback that starts its watcher again at every
  `EV_ERROR` on a descriptor that stays refused is therefore called at every pass, as under poll and select -- and, with
  the entry above, each of those passes is cut to no wait: where v5.2.0 left such a watcher silent on kqueue and epoll,
  the program now spins through its callback. Such a callback stops the watcher, or starts it on another descriptor: the
  watcher's stop is the answer `EV_ERROR` gives. `test-loops`' kill leg, in a build without assertions, starts the
  killed watcher again and requires it told again at the next pass on every backend the build has;
  `test-linux-internals` holds it in every build, with assertions and without, on epoll (`epoll_ctl` refusing a pipe
  with ENOSPC: told again; the refusal ended: a byte reaches it) and on linux aio's EINVAL fallback (a pseudo-terminal
  its epoll refuses, started again: epoll asked again, the kill told again).
- **A linux aio blocking pass waits for its deadline after a watcher was stopped, and tells a descriptor its submission
  killed without waiting (qb Huly QB-1283).** Stopping or changing a watcher cancels its poll, and the cancelled poll's
  event, of an older generation, ended the next blocking wait at once with nothing to tell; and the pass's changes are
  submitted inside `linuxaio_poll`, after the wait was sized, so a descriptor refused there -- `io_submit`'s EBADF in a
  build without assertions, or epoll's ENOSPC or ENOMEM in its EINVAL fallback, in every build -- was killed and then
  waited for. `linuxaio_parse_events` and `linuxaio_get_events_from_ring` return how many events told something,
  `linuxaio_get_events` waits again for the time left after a wake that told nothing, never more than the whole wait (an
  interrupted wait still ends it), and `linuxaio_poll` cuts its wait when its submission killed a descriptor. The
  cancelled poll's event is posted by a kernel worker after `io_cancel` returns, so a pass finds it in the ring as it
  begins or is woken by it, as the scheduler has it; each order tells nothing. One pass still ends at once with nothing
  told, as in libev: the one that regrows the ring (EAGAIN) -- or, when no new ring can be had, switches to epoll alone.
  `test-linux-internals` makes each order and sees it in the ring, and holds the EINVAL fallback on a pseudo-terminal,
  served and refused; `test-loops` holds the blocking pass, the ready leg and, in a build without assertions, the kill
  leg.
- **An interrupted wait of select and kqueue waits for the time left, never the whole timeout again (qb Huly QB-1283).**
  Both retry a wait a signal interrupts -- bounded, 255 times -- and each retry re-armed the whole timeout: a handled
  signal of a shorter period than the timeout (a profiler's SIGPROF, an interval timer's SIGALRM) kept the wait from
  ever completing, and the pass returned about 255 periods late -- 7.7 s for a 0.4 s timer under a 30 ms signal --,
  kqueue being macOS's default backend. A retry now waits for the time left to the deadline the loop sized the wait
  against: its own time -- read in `ev_run` once the prepare watchers ran and the pass's changes were made, as it sizes
  the wait -- plus that wait, so that no pass reads the clock once more and only a retry does; or, under an io collect
  interval (`ev_set_io_collect_interval()`: `ev_run` sleeps it first, its time left where it was, and sizes the wait
  that follows from the clock), the clock read as the wait begins (`wait_deadline()`). None left, one more call that
  does not wait; never more than the whole wait, since a loop built without a monotonic clock reads the wall clock,
  which steps back -- and that step is absorbed, once per step, the deadline moved to the whole wait from the retry that
  saw it: the pass ends at most one whole wait past that retry. A wall clock at or before the epoch, a deadline of 0 or
  less, is a deadline all the same. One helper, `wait_left()`, for select, kqueue and linux aio's wait after a wake that
  tells nothing -- whose deadline is taken only once a wait is made: a pass its ring answered reads no clock.
  `test-loops` holds it on each: signals every 30 ms from 0.26 s into the pass, which ends at its 0.4 s timer, never
  later -- a deadline taken at the first interruption would end it at 0.66 s --, one signal whose handler outlasts the
  deadline, the pass then ending at once with its timer, and one signal in the wait that follows a 0.15 s collect
  interval's sleep -- armed from the loop's release callback as that wait begins: it lands inside the wait while the
  sleep left 50 ms of it, and a try whose sleep left less is made again --, the pass ending at its timer; epoll, poll,
  event ports, io_uring and linux aio end the pass at the interruption, as libev's do. `test-wallclock` (new, every host
  but Windows; a build without select skips its legs, named, and one that has a backend to check and ran no leg of it
  says so by a `FAIL` line) compiles `ev.c` without a monotonic clock and steps the wall clock five seconds back while
  the pass waits under a signal every 30 ms: the pass ends one whole wait past the retry that saw the step; then it puts
  the wall clock before the epoch, and the pass ends at its timer. `test-linux-internals` makes linux aio's wake that
  tells nothing again under an io collect interval: the pass waits on to its timer. Each leg is judged on a try whose
  signal landed inside the wait, or inside the sleep for the legs of an io collect interval's sleep (the entry below),
  three tries at most. `test-loops` writes its lines unbuffered: a check that aborts keeps every line printed before it.
- **Under an io collect interval, a pass waits to its deadline (qb Huly QB-1283).** `ev_set_io_collect_interval()` makes
  `ev_run` sleep before it waits, and the wait that followed was the planned one less the sleep ASKED for, whatever the
  sleep took. A signal that cut the sleep short ended the pass that much early, its timer unfired: an `EVRUN_ONCE`
  caller got a pass that told nothing, a plain `ev_run` went round once more. A sleep that overran -- a signal handler
  that ran long, a loaded host -- ended the pass that much late, and the timer with it. The wait that follows the sleep
  is now what the clock leaves of the planned one: none left, no wait; under the backend's minimum, that minimum, as for
  any wait; never more than the planned wait, on a loop whose clock is the wall clock and steps back during the sleep.
  What an io collect interval's user sees changed: the pass waits to its deadline in both cases; and a sleep a signal cut
  short is still not made up -- the loop waits in its backend from there, so what became ready is reported from the
  interruption on, where the pass used to return before its timer with nothing told. And the io_uring backend no longer
  ends such a pass early with no signal at all: the timerfd its wait arms is absolute, and armed for the loop's time
  plus the wait -- the loop's time left where it was by the sleep -- it expired the sleep's length before the wait's
  end, its completion ending the pass with its timer unfired (at 0.25 s for a 0.4 s timer under a 0.15 s interval); it
  is armed for `wait_deadline()`'s. `test-loops` holds the three on a 0.4 s timer under a 0.15 s interval: a signal that
  cuts the sleep short (the pass ended at 0.26 s), one whose handler returns 0.20 s after the sleep was to end (0.60 s),
  and io_uring's pass with no signal (0.25 s); `test-wallclock` holds the wall clock stepped back in the sleep, the wait
  that follows being the planned one and no more. And what `ev_run` hands its time update after such a pass is the block
  it PLANNED, whatever the sleep and the wait each took: a loop built without a monotonic clock tells a pass that took
  long from a wall clock that jumped by that block, and a sleep that overran it by more than a second is no jump --
  `test-wallclock`, a signal in the sleep whose handler returns at 1.4 s: the 2 s timer is where it was, 0.6 s left. On
  Windows the pass waits to its deadline too, since wepoll's own wait ends there (the wepoll entry below): before,
  the call that wait makes could return before its time-out, and the pass with it.
- **A pass that begins past its io collect interval moves no timer (qb Huly QB-1283).** When more than the interval has
  passed since the loop last took its time -- callbacks that ran long --, `ev_run` takes no sleep, and the sleep not
  taken was left as computed: under 0, by what the pass began late. Added to the wait, it made the block the loop's time
  update is given SHORTER than the wait made. A loop with a monotonic clock never reads that block. One built without
  (`EV_USE_MONOTONIC 0`, as an embedder may build it) tells a pass that took long from a wall clock that jumped by it: a
  pass that began more than a second past the interval read its own wait as a jump, moved every timer by it, and left
  the timer due at the end of that wait unfired -- 0.7 s late for a 2 s timer, a 0.15 s interval and 1.3 s spent before
  the pass. Upstream libev's, in the block the entry above rewrote. A sleep not taken is now none. `test-wallclock`
  holds it: the timer fires at its own time.
- **io_uring: a blocking pass waits for its own deadline, not one its timerfd was left armed for (qb Huly QB-1283).**
  The backend arms its timerfd again only for an EARLIER deadline -- a pass an event ended leaves it standing, so that
  the next one, the same timer pending, need not arm it again --, and the timerfd may then stand armed for a deadline
  the next pass does not have: a timer stopped or pushed back since, the idle timeout every request of a connection
  moves. The poll's own timeout, the timerfd's completion and the test for waiting again were all read against that
  standing deadline: such a pass ended when it passed, nothing told and its timer unfired -- `EVRUN_ONCE` returned early
  having invoked nothing, a plain `ev_run` went round once more (upstream libev's rule). In a build without a monotonic
  clock the timerfd, armed with the wall clock's time on the monotonic clock, never expired: the deadline of the loop's
  first blocking pass stood for good, and once it was past every later blocking pass ended at once -- the loop spun. A
  pass now reads all three against its OWN deadline: the timerfd's expiry is told apart in the drain and never ends a
  pass by itself, the clock does, and one that came early has the wait made again for the time left -- the timerfd armed
  for the pass's deadline and its one-shot poll submitted again first: one `timerfd_settime` and one `io_uring_enter`,
  on that path alone, where the pass that ended there cost the same calls and a pass of the loop more. The wait made
  again ends as late as a first wait does, where on poll(2)'s timeout alone -- the timerfd armed again, its poll not --
  it would end up to a millisecond later. Unchanged: a non-blocking pass arms nothing, a pass whose deadline is earlier
  arms once, one whose deadline is the standing one makes no system call more -- the NOWAIT pass over a quiet socket
  costs what it did --; a pass its timerfd ends reads the clock once more. Built without a monotonic clock
  (`EV_USE_MONOTONIC 0`, or a kernel that refuses one) -- the timerfd runs on the monotonic clock, the loop's time is
  the wall clock --, poll(2)'s timeout ends the wait, rounded up to the millisecond from the pass's deadline, and a wait
  made again is never more than the whole wait (`wait_left()`), a wall clock stepped back meanwhile included;
  `test-wallclock` holds both on io_uring, each on a thread of its own: the wall clock stepped back by another thread
  0.1 s into the wait, and stepped back as the pass submits a stopped watcher's removal, the pass ending at its 0.4 s
  timer either way. `test-loops` holds it on two legs, each on a thread of its own: a first pass with a 0.10 s timer
  ended by a pipe's byte, both stopped, then a pass with a 0.4 s timer -- which ended at 0.10 s, and at once when 0.15 s
  were spent between the two.
- **An epoll blocking pass waits for its deadline after a watcher was stopped on a descriptor that stays ready (qb Huly
  QB-1283).** `epoll_modify()` ignores a removal -- upstream libev's, "on the assumption that the fd is gone anyways"
  --, so a watcher stopped on a descriptor that stays open and ready left it in the kernel's set: the next blocking wait
  returned at once with that descriptor's event, which `epoll_poll` answered with the removal and fed to nobody, and the
  pass ended there, nothing to invoke and its timer unfired -- once per such stop; with `EVRUN_ONCE`, a pass that
  returns early having invoked nothing. A program that stops reading a readable socket -- qb does, by design, for a
  suspended reader and a size guard -- had its next park not park. The same for a descriptor epoll refuses (EPERM, a
  regular file): its place on the backend's list made the next pass non-blocking, and that pass took it off and ended. A
  blocking wait whose events fed nothing now waits again for the time left to its deadline -- `wait_deadline()` and
  `wait_left()`, as select, kqueue and linux aio make a wait again: never more than the whole wait --; a non-blocking
  pass, an interrupted wait, and a wait after which the loop's kernel state must be made again (a stale generation, a
  removal the kernel refused) end the pass as before, and the clock is read only on that path (and, as before it, under
  an io collect interval). A non-blocking pass is upstream's and costs what it did: the wait is inlined into the pass's
  two paths, forced for g++, clang, MSVC and clang-cl alike -- libecb's `ECB_GCC_VERSION` reads 0 under clang, so the
  attribute was a hint there --, where one function with the wait made again cost that pass more. `test-loops` holds it
  on every backend the build has: a pipe's byte told once and left unread, a regular file of one octet, and a datagram
  socket holding one datagram, each watcher stopped, then a 100 ms timer and one `EVRUN_ONCE` -- epoll returned at once,
  poll, select, io_uring and kqueue waited. Over wepoll on Windows, where this backend is qev's default, it never arose:
  `ev_io_stop()` takes the last watcher's socket out of wepoll's set at once (Huly QB-317), and `test-wepoll` pins one
  wait per pass after such a stop -- a byte told and left unread, one that arrives after the stop, a quiet socket --,
  where a socket kept in wepoll's set has the backend wait again; and that each such pass waits for its deadline, its
  timer fired, which holds there since wepoll's own wait ends at its deadline (the wepoll entry below). A removal the
  kernel refuses -- a descriptor closed while a dup keeps its file, another file at its number -- asks for the kernel's
  state to be made again and ends the pass, as before: `test-loops` counts the waits of that pass, one, where a wait
  made again would return the same event at once. A watcher another thread starts while the wait runs (under
  `EV_RELEASE_CB`): its descriptor's stale event is answered with the removal, and the wait goes on until what libev's
  threading contract asks of that thread wakes it (`ev_async_send()`); the reify that follows the pass adds the
  descriptor (`test-linux-internals`) -- upstream's pass ended at that stale event, by accident.
- **Windows: a blocking pass over wepoll waits to its deadline (qb Huly QB-1283).** wepoll's `port_wait()` took
  `GetQueuedCompletionStatusEx()`'s own time-out for the end of its wait, and measured a wait it made again -- after a
  completion that brought no event -- on `GetTickCount64()`, the system tick; and that call can return before its
  time-out: seen returning early on a 100 ms one (the mechanism is not established). The loop's pass then ended with its
  timer not due and nothing invoked -- an `EVRUN_ONCE` caller got a pass that told nothing, a pass that watched no
  socket at all among others. `port_wait()` now waits again after any return that brought no event, its own time-out
  included, until `QueryPerformanceCounter` -- the clock the loop judges its timers on -- reaches the deadline: the
  time-out converted to counter ticks, and what is left of it back to milliseconds for each wait made again, each
  rounded up, so a wait is never short and never asks 0 while a tick is left. It is still one wait of the loop's (its
  release callback runs once per pass), and a wait after which the loop's kernel state is made again still ends the
  pass, as on every platform (the epoll entry above). A non-blocking wait and an infinite one read no clock (the
  non-blocking pass over a quiet socket costs what it did); a timed one reads the counter once, and once more after each
  return that brought no event: the timed pass that returns at once with an event costs what it did within its spread.
  `test-wepoll` asserts that each pass of its case 9 ends with its timer fired, and that each leg's median pass ends
  under 160 ms -- the timer's 100, a system tick for the call and one for a wait made again, and slack for a loaded
  host; a wait to twice its deadline reads about 200, and the baseline leg waits through the same `port_wait()`, so only
  an absolute bound sees it. `test-win32-internals`, which compiles `wepoll.c` into itself, asserts the two conversions
  at 10 MHz, 3 579 545 Hz and 2.4 GHz: one tick left is a wait of 1 ms, a millisecond and a tick 2, a time-out of 1 ms
  never fewer ticks than it lasts; a conversion that truncates fails it.
- **linux aio: a blocking pass waits for its deadline after a watcher was stopped on a descriptor its epoll fallback
  watches (qb Huly QB-1283).** The descriptors `io_submit` refuses -- a terminal, polled for input -- are watched in an
  embedded epoll set, and the set through its own descriptor's aio poll. A watcher stopped on one of them has it taken
  out of the set by its reify, but a completion of the set's poll posted before -- the descriptor became ready while
  its watcher was active -- was found by the next blocking pass and ended it at once, with nothing to invoke: the
  drain of the set fed nobody. On a blocking pass that completion, the one that told, now tells as the set's drain
  says: fed a watcher -- by the descriptors' masks, so that a watcher another thread changed during the wait still
  ends the pass, as on epoll --, or asked for the kernel's state to be made again, it ends the pass; fed nobody, the
  set's poll -- one-shot, spent -- is submitted again at once and the wait goes on for the time left. A non-blocking
  pass makes one compare more. `test-linux-internals` holds
  it on a pseudo-terminal: the completion found as the pass begins, the wait that goes on seeing a second terminal made
  ready then, and a completion in the wait for a terminal no watcher wants.
- **A Windows build's `ev_config.h` says `EV_USE_SELECT 0` (qb Huly QB-1283).** The CMake script set it to 1 there, "a
  low-performance fallback for forced/debug loops", and `ev.c` put it back to 0: under a configuration header it
  compiles `ev_select.c` only with `select()` declared by `<sys/select.h>`, a header Windows does not have. No Windows
  build CMake made ever had a select backend -- `ev_supported_backends()` there is wepoll's epoll alone --, while the
  generated header said it had, and the README's table listed select as its last resort. Both say what is built, and so
  do `docs/ev.pod` and the comment beside `ev.c`'s `EV_USE_IOCP` error, which sent a Windows build to select. An
  embedder that compiles `ev.c` itself with `EV_STANDALONE`, under no configuration header, still gets upstream's
  default there -- select over winsockets, its one backend -- and wepoll's epoll by defining `EV_USE_EPOLL` to 1, which
  the loop then prefers.
- **The raw system-call wrappers hand the kernel every argument, and read no register unset (qb Huly QB-1283).** Where
  `ev.c` favours size -- `EV_FEATURES` without its code bit, what `ev.h` makes it under `-Os` where no configuration
  pins it: the autotools build, an embedder's -- on x86-64 with GCC or Clang, linux aio's five system calls -- the
  block's only callers: io_uring's go through libc's `syscall()` -- are made through an `asm` block. The block loaded
  only as many registers as a call said it took (`narg`) and named the others as inputs unset: `ev_syscall4` said three,
  so the fourth (`r10`) was never loaded; `r9`, the sixth, was never named at all; Clang reported the unset ones
  (`-Wuninitialized`). And it evaluated each argument between the register loads, where a register variable keeps its
  value only while nothing runs between its load and the `asm` (GCC's manual): an evaluation that calls -- a sanitizer's
  instrumentation, a TLS address, a 128-bit division -- clobbers the caller-saved `r10`, `r8` and `r9`. The block is now
  a function of its own, never inlined, entered with every argument evaluated: each register is loaded from its
  parameter right before the `asm` -- the wrappers pass 0 for one a call does not take -- and `errno` is set for the
  kernel's errors alone, -4095 to -1 (it was overwritten on success). No four- or six-argument call existed, and no
  build CMake makes compiled the block (its configuration pins `EV_FEATURES 0x7f`): nothing ran it.
  `test-linux-internals` is now built twice: `linux-internals-size` compiles `ev.c` with `EV_FEATURES 0x7c` -- on x86-64
  with GCC or Clang it refuses to build where the block would not be compiled -- and makes linux aio's system calls and
  the wrapper checks through it. Both
  builds call each wrapper through the kernel twice, so that a register still holding an earlier value cannot pass by
  luck: `ev_syscall4` registers a pipe with `epoll_ctl` -- read back with its data through libc -- and is refused EFAULT
  for an event at an unmapped address; `ev_syscall6` waits in `epoll_pwait` with a signal mask of the kernel's size and
  is refused EINVAL for one octet more; each says which path it took. Before each call a throwaway system call leaves in
  `r10` the address of a valid event of other data, so that both halves of the four-argument check hold it; unloaded,
  `r9` and `r8` hold the function's own arguments -- the mask's address, refused as a size by the first half of the
  six-argument check, and the timeout, 0, a mask the kernel takes with any size, which its second half is then not
  refused; a kernel or a filter that refuses every signal-mask size the check knows skips the six-argument check alone.
- **A watcher stopped after its loop was destroyed no longer reads and writes freed memory (Huly QB-1246).**
  `ev_timer_stop`, `ev_io_stop` and their siblings test `ev_is_active` and then touch the loop -- its timer heap, its
  fd lists, its counters -- and a watcher left started on a destroyed loop still read active. AddressSanitizer
  reported it as a heap-use-after-free in `ev_timer_stop` and `ev_io_stop`; without a sanitizer it was a crash at
  process exit (qb: a coroutine parked on a socket wait and owned by an object with static storage, SIGSEGV in a
  g++ Release build; on Windows an access violation, `0xC0000005`, for one parked on a timeout). The loop now
  detaches its watchers when it is destroyed (see Changed).
- **The select backend no longer hands null pointers to `memcpy` while no descriptor is watched (Huly QB-1246).**
  `select_poll` copied its four fd vectors on every pass; before the first `ev_io_start` they are null and their
  size is 0, which `memcpy` does not allow: UndefinedBehaviorSanitizer stopped every program at its first pass on
  `EVBACKEND_SELECT` (`ev_select.c`, "null pointer passed as argument 1"). The copies are made only when there is
  something to copy; `select()` takes the null sets with `nfds` 0 as a plain timed wait, as before.

- **The realtime timerfd behind periodics no longer counts in `ev_io_count`: a loop that has held a periodic stops
  polling the backend on every non-blocking pass (Huly QB-1277).** `EV_USE_TIMERFD` (off by default,
  `QB_EV_USE_TIMERFD`) creates the timerfd at the first `ev_periodic_start` and keeps it until `ev_loop_destroy`; as an
  `ev_io` it counted in `iocnt`, so `ev_run`'s rule that a pass which would not block makes no poll without an fd
  (QB-187) never applied again, and an embedder that reads `ev_io_count_addr` before it polls -- qb's listener --
  polled and ran the loop on every pass, the periodic long stopped. `io_is_loop_own` now names it beside the wake pipe
  and io_uring's deadline timerfd. A non-blocking pass learns of a step of the wall clock without it, reading the wall
  clock again half a second after its last read and rescheduling the periodics on a jump, a read `ev_timer_next` now
  names (see Changed); a blocking run polls it as before, which is what lets it sleep `MAX_BLOCKTIME2`. The signalfd
  still counts: what it carries arrives on that fd alone. White-box cases in `tests/test-linux-internals.c`, the
  timerfd forced on and the backend poll counted through a wrapper over the loop's: the count reads 0, and a hundred
  NOWAIT passes over a far periodic make no poll, stopped or not (one each on the base); beside a quiet pipe every pass
  still polls and the pipe alone counts; a blocking pass is still woken by the timerfd turning readable and runs its
  callback; a NOWAIT pass made at the read `ev_timer_next` names, the wall clock moved 10 s, reschedules the periodics
  with no poll.

- **The inotify fd's watcher runs while a path is watched and stops with the last watch, and the linux aio backend's own
  epoll watcher no longer counts in `ev_io_count` (Huly QB-1277).** `infy_init` started the watcher of the inotify fd
  at the first `ev_stat_start` and nothing stopped it: after the last `ev_stat` stopped it still counted in `iocnt`, and
  a loop that had once watched a path made a backend poll on every NOWAIT pass for the rest of its life. `infy_sync`
  starts it when `fs_hash` gains its first watch and stops it when the last goes -- after a start, a stop, a callback's
  re-add, a read of the fd and a fork, never between a del and its add, so a watcher re-armed in place does not stop
  and restart it -- keeping the `ev_unref` that leaves it out of the loop's liveness. An event still queued for a
  removed watch is read when the watcher starts again and matches no `ev_stat`. It still counts while a path is
  watched: a change on a local filesystem reaches the loop through that fd alone. `linuxaio_epoll_w`, the backend's
  `ev_io` on its own epoll set -- which holds only descriptors aio refused, each counted, or not, on its own account --
  is named in `io_is_loop_own`, as io_uring's deadline timerfd is. White-box cases in `tests/test-linux-internals.c`,
  which now forces the linux aio backend on beside the timerfd: nine on the inotify watcher (counted and delivering
  while a file is watched; stopped, uncounted and making no poll beside a far timer after the last stop; the referenced
  count balanced; the queued events of a removed watch calling nobody when the next watch restarts it, which then
  delivers; `infy_fork` with a watch and without one); three on linux aio (a fresh loop
  counts nothing, a hundred NOWAIT passes beside a far timer make no poll, a quiet pipe counts 1 and delivers).

- **On Apple the loop's timers run on `CLOCK_MONOTONIC_RAW`, the clock `std::chrono::steady_clock` reads, so a timer no
  longer ends before its delay measured on it (Huly QB-1181).** `get_clock` read `CLOCK_MONOTONIC`, which on Apple is
  the wall clock less the boot time: it steps by the microsecond (`clock_getres` 1000 ns) and runs fast or slow with
  every frequency or phase correction `timed` makes to the wall clock. Measured on an M4: 8.34 s ahead of
  `CLOCK_MONOTONIC_RAW`, +0.4 ppm at rest and +16.6 ppm from the frequency `timed` set at one correction. A timer fires
  once the loop's clock has advanced its delay, so an embedder that measures its waits on `steady_clock` -- libc++ reads
  `CLOCK_MONOTONIC_RAW` -- saw them end early while the wall clock was slewed forward: qb's lower-bound tests missed by
  up to 27 µs on 50 ms during a +27.65 ms correction, and during the 16.6 ppm one each 100 ms timer lasted 1.6-1.8 µs
  less on `steady_clock` than on the loop's clock (19 ns at most after). `get_clock` and the monotonic probe of
  `loop_init` now read `EV_MONOTONIC_CLOCK`: `CLOCK_MONOTONIC_RAW` on Apple -- id 4 when a strict `_POSIX_C_SOURCE`
  hides the name, rather than falling back to the corrected clock in silence --, `CLOCK_MONOTONIC` everywhere else, and
  the io_uring backend's deadline timerfd, armed absolute on the loop's time, is created on the same clock; Windows
  keeps `QueryPerformanceCounter`. It is the cheaper read on Apple too, 14.2 ns against 16.3, and `ev_now_set` compares
  its sample to the loop's time with `>=`, not `>`: with a clock whose tick is about one pass long (41.7 ns here,
  against a ~24 ns pass) the same reading comes back several passes in a row, and "is it later" was a coin toss the
  predictor lost, 1.5 ns a pass; `>=` sends an equal reading the way a later one goes, so the branch is taken on every
  pass unless the clock steps back, on every architecture, and the loop's clock still never steps back. On Apple the
  pass is as fast or faster, the clock read being cheaper; on x86 under g++ 14 every shape of `bench/bench-pass.c` reads
  what it read before this change. The comparison carries `ecb_expect_true` everywhere but Apple clang: there the hint
  made its cold-code splitting move the monotonic path into an outlined call, and without it g++ lays the common store
  out of line; clang 19 on Linux compiles the two forms to the same bytes, MSVC to the same instructions. A timer across
  a system sleep behaves as before: both clocks count the sleep. `ev_clock_now` returns the new clock; `docs/ev.pod`
  says so. Test `test_clock_source` (`tests/test-loops.c`: 1000 readings of `ev_clock_now()`, each between two readings
  of the clock `steady_clock` reads on the platform; unconditional floor 58 -> 59), red with the old clock on macOS and
  with `CLOCK_UPTIME_RAW`.

## [5.2.0] — 2026-10-25

### Changed

- **`EVFLAG_NOSIGMASK` leaves the signal mask alone, and without it a watched signal is unblocked
  (Huly QB-713).** The test in `ev_signal_start` was inverted, as in libev 4.33 (libev's CVS has
  reversed it since: "the behaviour of EV_NOSIGMASK was reversed"): with the flag, starting the
  first watcher for a signal unblocked it in the calling thread -- the one modification the flag
  exists to prevent, on a signal its caller keeps blocked on purpose (a sigwait thread feeding
  `ev_feed_signal`) -- and without it the mask was never touched, though the manual says libev
  unblocks. Now the default unblocks, as documented, and the flag never calls `sigprocmask`, the
  signalfd path included (its block at the start, its unblock at the stop): with
  `EVFLAG_SIGNALFD | EVFLAG_NOSIGMASK` the caller keeps the signals blocked itself. `docs/ev.pod`
  says so. Witness `test_signal_mask` (`tests/test-watchers.c`, three cases, red before).

### Added

- **`ev_periodic_count_addr(loop)`: the number of active periodics, read inline (Huly QB-275).**
  `const int *ev_periodic_count_addr(EV_P)`, declared beside the other `ev_periodic_*` under
  `EV_PERIODIC_ENABLE` and valid until `ev_loop_destroy`: the counterpart of `ev_timer_count_addr`.
  `ev_timer_next` already folds the earliest periodic into its deadline, but an embedder that asks
  for it only while `*ev_timer_count_addr` is non-zero saw a loop holding periodics and no timer
  as having nothing to fire -- qb's listener gated its non-blocking pass that way. Listed in
  `Symbols.ev` and `docs/ev.pod`. Every other function of `ev.c`, `ev_run` included, compiles to
  the same instructions (MSVC x64 listing; g++-14 objdump, alignment padding aside). Exports:
  86 `ev_*` on Linux -- 85 functions and the `ev_default_loop_ptr` variable, the count the build
  matrix's census prints since QB-1071 -- and 85 on Windows; qb's embedded profile 73 on Linux,
  74 on Windows. Test `test_periodic_count` (`tests/test-loops.c`: start,
  again, a one-shot firing and stopping itself, stop; unconditional floor 52 -> 58).
- **`ev::loop_ref::periodic_count_addr()` in `ev++.h` (Huly QB-275).** The wrapper's twin of
  `timer_count_addr()`, under `EV_PERIODIC_ENABLE`: the address `ev_periodic_count_addr` answers. qb's
  listener reads it beside the timer count to judge a periodic's deadline on a non-blocking pass. Test
  `test_count_addrs` (`tests/test-cxx.cpp`, both profiles: the address, and the count following
  `ev::periodic` start and stop while the timer count stays 0).

### Fixed

- **Windows: a consumer of the shared library imports the loop's two exported variables (Huly
  QB-1136).** `ev_default_loop_ptr` and `ev_rt_now` are data symbols: `WINDOWS_EXPORT_ALL_SYMBOLS`
  exports them from `qev.dll`, but a translation unit that reads one -- `EV_DEFAULT_UC`, hence the
  libevent layer -- links only with `__declspec(dllimport)`. `ev.h` declares both through
  `EV_API_DATA_DECL`, which the shared target turns on for every consumer with the INTERFACE
  definition `QEV_DLL` (the library's own units and every static build keep plain `extern`); the
  default-loop pointer is declared once at file scope instead of libev's block-scope `extern`
  inside `ev_default_loop_uc_`. Found by the 5.2.0 Windows archive job, the first to link the
  libevent suite against the DLL (`LNK2019 ev_default_loop_ptr`); `ci.yml`'s `windows-msvc` job
  now builds and tests the shared library as `release.yml` archives it.
- **The wake pipe says why it ignores two results, and the `-Wno-unused-result` mask is gone (Huly
  QB-1079).** `evpipe_write`'s `write()` and `pipecb`'s drain `read()` ignore their result on purpose
  -- a non-blocking write fails only with `EAGAIN` when a wake is already pending, a signal handler
  can do nothing safe about anything else, and a drain fails only on an empty pipe -- but nothing in
  the code said so: the library target masked the warning with `-Wno-unused-result`, which hid every
  other ignored result too, and a build without that mask (the white-box `tests/test-linux-internals.c`,
  or an embedder compiling `ev.c` itself) under a fortified glibc got four `-Wunused-result` warnings
  (gcc 13, Ubuntu 24.04). The four results are now taken and discarded explicitly, with the reason
  beside `evpipe_write`, and the mask is removed. The object code is unchanged instruction for
  instruction (162/162 functions under gcc 14, 135/135 under clang 19). The build matrix also
  compiles its hand-built C++ suite as `-std=c++17`, like the CMake target, and a red cell now prints
  its first warnings.
- **Windows: the `SOCKET <-> fd` registry never writes past its free list (Huly QB-315).** The free
  list grew on a release, announcing its new size before a `realloc` whose failure the release
  ignored: the next release wrote through NULL (first growth) or past the old block (later
  growth). Both tables now grow together, geometrically, in `ev_win32_fd_reserve`, each size
  committed only after its `realloc` succeeded; the free list can then hold every index ever
  issued, so a release never allocates, and a failed acquire returns `ENOMEM` with nothing
  consumed. Witness: the new white-box suite `tests/test-win32-internals.c` (it compiles `ev.c` in,
  with an allocator that fails on demand, and checks every announced size against `_msize`).
- **Windows: stopping one of several watchers on a socket no longer deregisters the others
  (Huly QB-317).** `ev_io_stop` deleted the socket's wepoll registration unconditionally; with
  another watcher left on it and the aggregate mask unchanged, `fd_reify` never re-added it, and
  the survivor stayed active with no event ever. The eager delete now happens for the last
  watcher only (it keeps protecting a recycled fd from a stale registration) and resets the fd's
  recorded kernel state, so a watcher restarted before the next pass -- with or without
  `ev_io_set_sock` -- is added again; that restart was lost the same way. Witness
  `test_shared_socket` (`tests/test-wepoll.c`, floor 13 -> 17).
- **Windows: the clock caches are initialised once (Huly QB-337).** Every thread that read a
  clock cold resolved `GetSystemTimePreciseAsFileTime` and computed the `QueryPerformanceCounter`
  scale and stored them, unsynchronised: identical values, a data race all the same, reachable
  by concurrent `ev_loop_new`. They are set once under `InitOnceExecuteOnce` with release stores
  and tested with acquire loads -- a plain `mov` on x86-64 -- each cache a union of its value and
  the integer image the atomics move, the cold path out of line. MSVC x64 listings, base against
  fix: `ev_run` identical; the QPC read two instructions shorter (an integer test replaces the FP
  compare and its parity branch; the multiply reads the same global). Witness
  `test_clock_cold_start` in the white-box suite (four cold threads: four concurrent initialisers
  before, one after).
- **Windows: wepoll's "initialised" flag publishes its initialisation (Huly QB-340).**
  `init()` -- on every `epoll_*` call -- skipped `InitOnceExecuteOnce` when a plain `bool` said the
  initialisation completed, with no happens-before with what it set up. It is an acquire load of
  a flag the once-callback release-stores: a plain load on x86-64 (MSVC: `mov` + `test` where
  `cmp BYTE PTR` was, one instruction at the entry of calls that then wait on IOCP), an `ldar` on
  arm64. No race detector exists for MSVC and x86-64 cannot exhibit it: the concurrent cold start
  (`test_concurrent_loop_new`, now on Windows too) is a functional check, not its witness.
- **`ev_now_set` keeps a due periodic due across its realtime refresh (Huly QB-316).** Every half
  `MIN_TIMEJUMP` the supplied clock's pass reads the wall clock again, and it recomputed every
  periodic -- moving an interval or rescheduled one that had fallen due in that half second past
  the pass that should fire it. It now recomputes them only when the read shows a wall-clock jump,
  the test `time_update` makes, in an out-of-line refresh: the per-pass path compiles to the
  same instructions (MSVC x64 listing). Witness `test_now_set_periodic` (`tests/test-loops.c`).
- **The realtime timerfd recomputes the periodics only on a wall-clock jump (Huly QB-1055).** With
  `EV_USE_TIMERFD` (off by default; `QB_EV_USE_TIMERFD`), the timerfd also turns readable when its
  own deadline, `MAX_BLOCKTIME2` (about seventeen days) ahead, runs out, when it is first armed,
  and after a fork; its callback recomputed every periodic on each of those wakes, so one due but
  not yet delivered was pushed past its fire and every rescheduler was asked again. It now applies
  the jump test of `time_update`, measured afresh -- one macro, `time_jumped`, shared with
  `ev_now_set`'s refresh. The default build compiles to the same instructions, every function of
  `ev.c` (g++-14 objdump, MSVC listing). Witness: the new white-box suite
  `tests/test-linux-internals.c` (Linux; `ev.c` compiled in with the timerfd forced on, the callback
  driven as the loop drives it): 2 FAIL before, 4/4 after.
- **`ev_async_pending` reads `sent` with an acquire load (Huly QB-724).** It was a plain read of a
  flag `ev_async_send` sets from another thread with a release store; ThreadSanitizer reported the
  owner's quick check as a data race. The macro now makes the access `EV_WAKE_LOAD` makes, under
  the same `EV_NO_ATOMIC_BUILTINS` opt-out; `ev_async` and the C99 floor are unchanged, and every
  line of `ev.h` before the helper keeps its number. Witness `test_async_pending_xthread`
  (`tests/test-loops.c`, under TSan).
- **An `ev_once` still waiting when its loop is destroyed is freed (Huly QB-736).** Only its
  callback freed its private allocation; a loop destroyed first (the timeout ahead, the event
  queued but not invoked) kept it. `ev_loop_destroy` now finds each one through the loop's own
  structures (the fd lists, the timer heap, the pending queues), frees it once, and invokes
  nothing. Witness: `test_once` with a counting `ev_set_allocator` (four teardown shapes, two more
  on POSIX; floor 4 -> 8). `tests/test-loops.c`'s unconditional floor is 48 -> 52.
- **libevent compatibility: `event_del` cancels an activation still pending (Huly QB-712).** It
  stopped the timeout only when the timer was active, and `event_active (ev, EV_TIMEOUT, …)` makes
  it pending without starting it, so the callback ran on the next pass after the removal -- and a
  caller that freed the event at once left the loop a pending pointer into freed memory (ASan:
  heap-use-after-free in `ev_invoke_pending` on `b1c7843`, clean after). The io
  watcher of an event with no fd interest, made pending by `event_active (ev, EV_READ, …)`, was
  not stopped either. `event_del` now stops the signal or io watcher and the timer
  unconditionally: a stop clears a pending activation and does nothing more to an inactive
  watcher. `tests/test-event-compat.c`, the first test of the layer, checks each activation kind
  deleted and kept, and a timeout armed then deleted; on `b1c7843` the two deleted activations ran
  their callback once each. The build matrix now builds the opt-in profile
  (`QB_EV_USE_LINUXAIO=ON`, `QB_EV_LIBEVENT_COMPAT=ON`), which no cell had compiled, runs the loop
  suite over it -- on Linux its aio cases must run -- and runs this test.
- **C++ wrapper: three members that never compiled or never did their job (Huly QB-312, QB-313,
  QB-711).** The wrapper is templates, and a member nothing instantiates is never compiled:
  `w (revents)` passed the watcher where the callback takes the loop and did not compile as soon
  as it was used (QB-312) -- it now invokes the callback as `ev_invoke` would, with the watcher's
  loop, the watcher and `revents`; `ev::embed::start (loop)` resolved to the base's `set (loop)`,
  moving the watcher to the loop it was meant to embed and leaving that loop unset (QB-313) -- it
  calls `set_embed` and the watcher stays on its own loop; and under `EV_MULTIPLICITY=0`, the
  single-loop embedding profile `docs/ev.pod` says the wrapper supports, the three callback
  thunks named a `loop` parameter that profile does not have, so `ev++.h` did not compile at all
  (QB-711), and `loop_ref`'s comparisons left a parameter unused. `tests/test-cxx.cpp`
  instantiates and drives every callback form, calls each directly, checks the loop a direct call
  passes on two loops, and embeds a loop with `start (loop)` across a stop and a second start; the
  matrix builds it against the library and in the single-loop profile (`ev.c` compiled in under
  `EV_MULTIPLICITY=0`), warning-free with `-Wall -Wextra` under gcc and clang. `docs/ev.pod`
  documents the direct call and what `start (loop)` does for `ev::embed`.
- **io_uring: a watcher on descriptor 0 fires (Huly QB-336).** Each poll is tagged
  `fd | generation << 32`, and the first registration of descriptor 0 is the tag 0, which the
  completion drain skipped as if it were a sentinel: the readiness was dropped and the one-shot
  poll never re-armed, so a watcher on fd 0 -- stdin, or the first socket of a daemon that closed
  it -- never fired. The one reserved tag is a POLL_REMOVE's own, whose low half is no descriptor.
  `tests/test-loops.c` `test_iouring_fd_zero` makes fd 0 a pipe before the loop exists and needs
  two events, the second only reachable through the re-arm; its control stops the watcher (silent,
  the cancelled poll's old generation ignored) and restarts it (generation 1, one event).
- **io_uring: a loop handed from thread to thread keeps working (Huly QB-744).** `docs/ev.pod`
  (THREADS) lets one loop be called from several threads as long as the calls never overlap, but
  the ring was created `IORING_SETUP_SINGLE_ISSUER`, which binds submission to the creating thread:
  the first SQE another thread submitted failed `EEXIST` and went to `ev_syserr`, an abort by
  default. Without `DEFER_TASKRUN` the flag only recorded and checked that thread (Linux 6.6), so it
  is dropped and `COOP_TASKRUN | TASKRUN_FLAG` stay -- which a 5.19 kernel, refusing the
  then-unknown `SINGLE_ISSUER` (6.0), had dropped too, falling back to no flag at all (not
  measured: the host runs 6.6). The case then found a second way to lose a
  handed-over loop: the kernel completes a poll whose submitting thread has exited `-ECANCELED`
  once its fd is ready, and the drain dropped every `-ECANCELED`, so the watcher went silent for
  good. A current-generation poll that ends without an event -- 0, `-ECANCELED`, `-EINTR`,
  `-ENOENT` -- is now re-armed and resubmitted from the thread running the loop; a cancellation of
  ours still carries an older generation and is still ignored. `test_iouring_thread_handoff` creates
  and arms the loop on one thread, hands it to a second that completes that poll, registers and
  re-arms its own, and takes it back after the second has exited: 2 of 6 rounds and 2 syserr before,
  4 of 6 with the flag alone dropped, 6 of 6 after. The drain tests `res <= 0` once instead of
  twice: callgrind over 10 000 passes, `iouring_cq_drain` level at one completion a pass
  (1 130 000 Ir both) and 14 030 000 → 13 880 000 Ir at sixteen.
- **Linux aio: the backend frees its arrays at teardown and when it falls back to epoll
  (Huly QB-338).** It grows two pointer arrays, the per-fd iocb table and the `io_submit` batch;
  its destroy freed the iocbs but neither array, and its permanent switch to epoll, after which no
  destroy of this backend runs, dropped them too. Both now go through `linuxaio_free_arrays`; a
  fork or a regrow of the aio context keeps them, as before, to reuse their capacity. Three cases in
  `tests/test-loops.c` count live blocks through `ev_set_allocator` with the backend really active
  (`QB_EV_USE_LINUXAIO=ON`): three create/destroy cycles left 6 blocks, a regrow past the first
  context 2, the fallback to epoll -- forced by taking the system aio quota for the passes that
  need it -- 2; each now ends at 0, still delivering on every watcher.
- **Release checks cannot certify cached refs or sweep unrelated files into a version roll
  (Huly QB-717, QB-1038).** The qev train requires fresh develop/main fetches for qev, qb and
  the root, treats ordinary untracked files as dirty, and stages only the six files it owns.
- **Release archives are checked against their platform contents (Huly QB-741).** The release
  workflow rejects notices-only, empty, unsafe or ambiguously named component archives.
  A deterministic macOS post-processing step removes inherited AppleDouble metadata
  sidecars before the archive content check and upload.
  Runtime carries the real loader artifact and loader name on Linux and Darwin, or qev.dll on
  Windows; Development carries `include/qev/ev.h`. Both carry nonempty license notices.
  Download verification requires the exact seven archives and SHA256SUMS coverage, source
  content without extraction, and provenance tied to the release tag and workflow.
- **Build guide describes the CMake switches actually used (Huly QB-738).**
  `BUILD_TESTING` affects the default test target only; standalone benchmark targets
  have their own switch, and the reduced watcher profile still enables async.
- **Build and CI checks report the artifact they actually tested (Huly QB-314, QB-729–735,
  QB-739, QB-740, QB-742, QB-743).**
  Autotools leaves the libevent shim off unless requested; the build tree stages its optional
  headers; pkg-config has separate Release and Debug files and handles nested libdirs. The
  matrix executes its full POSIX suites and rejects a failed reduced suite, a collision with
  pre-existing qb files, and a failed wrap-header preprocessor. Loop and wepoll tests now
  exercise the intended rearm, isolation, concurrent initialization, and backend paths.
  Benchmark labels no longer claim a backend or descriptor count they did not measure.
- **The `ev++.h` and libevent-layer suites run under `ctest`, Windows included (Huly QB-1071).**
  `tests/test-cxx.cpp` and `tests/test-event-compat.c` were built and run only by
  `scripts/test-build-matrix.sh`, which runs on Linux and macOS; the Windows CI job runs `ctest`,
  so neither had ever run on Windows. Both are registered now, as `cxx` and `event-compat`: the
  first links the library, with C++ enabled for that target alone (a host without a C++ compiler
  says so and builds the rest) and built at C++17 -- at MSVC's and clang-cl's C++14 default,
  clang-cl warned that `ev.h`'s and `ev++.h`'s noexcept function-pointer parameters mangle
  differently in C++17; the second links it when `QB_EV_LIBEVENT_COMPAT=ON` and otherwise
  compiles `event.c` in itself, beside the headers that option stages, so every build checks the
  layer. A build sanitized through the C flags alone -- the library is C -- still links the C++
  suite against its instrumented archive: the suite takes the sanitizer options of
  `CMAKE_C_FLAGS` and `CMAKE_C_FLAGS_<CONFIG>`, those alone, for its own compile and link
  (clang++ has no runtime otherwise; g++ pulled it in from C's implicit libraries), and the
  matrix's ASan/UBSan cell, configured that way, now runs it. The matrix keeps its cells -- the
  single-loop `EV_MULTIPLICITY=0` profile, a compile without a warning -- and its full-suites
  cell, like the Windows job, now requires every suite registered (at least 4 on POSIX, 6 on
  Windows, where 4 registered before). The matrix's symbol census counts `.bss` symbols as well: `ev_default_loop_ptr`, the one exported variable, is
  zero-initialised, and the `T`/`D`/`S` filter printed 85 `ev_*` where the archive exports 86,
  the count `Symbols.ev` lists; the line now reads `86 ev_* (85 functions, 1 data)`.
- **`test_clock_resolution` no longer fails on a loaded host (Huly QB-1056).** It opened its 50 ms
  window before taking the loop's first reading and took its last reading before the check that
  closed it, so a preemption at either end left the loop's clock measuring less than the window:
  pinned to two CPUs beside four busy processes, 6 to 10 runs in 200 failed on Linux, 91 in 200
  on Windows. The readings now bracket the window -- the first before it opens, one more after it
  closed -- and the upper bound is the wall time the readings spanned rather than a constant: 0 in
  200 under the same load on both. A clock quantised to the 15.625 ms system tick still fails it.
- **`ev_timer_next`'s documentation states the loop's strict due rule.** `docs/ev.pod` and the comment
  above the function in `ev.c` said a deadline at or before the embedder's reading is due; `timers_reify`
  fires a timer only when its deadline is strictly before the loop's time (`ANHE_at (timers [HEAP0]) <
  mn_now`), so an embedder that gated `ev_run` on the inclusive test ran a pass that fired nothing whenever
  its reading equalled the deadline -- on Windows, where the clock moves in 100 ns steps, the first pass
  past a deadline does as a rule. Documentation only; qb's gate was corrected in qb (Huly QB-1016).

## [5.1.0] — 2026-09-20

### Changed

- **The library a build with no configuration header gets is libev's, not qb's profile.** `ev.h`'s
  own `#ifndef` defaults pinned idle, prepare, check, fork, child, async and embed to 0 -- qb's
  seven-family profile, demoted from libev's `EV_FEATURE_WATCHERS` into a trailing comment. The
  CMake builds never saw it (the generated `ev_config.h` is included first and decides), but the
  autotools build defines no `EV_*` at all, so `./configure && make` shipped a `libqev` without six
  watcher families and without `ev_async`. The defaults are libev's again; `config.h.cmakein` is
  what narrows the embedded profile, and the watcher suite now refuses to compile against a
  standalone library missing a family (`QEV_EXPECT_FULL_WATCHERS`, set from
  `QB_EV_WATCHERS_FULL`).
- **The Linux aio backend is opt-in, as in libev** (`QB_EV_USE_LINUXAIO`, default OFF): the
  presence of `<linux/aio_abi.h>` used to compile it in. The dead `EV_USE_WSAPOLL` switch, which
  no source ever read, is gone from the generated header.
- **The epoll backend asks the kernel for a blocking wait in nanoseconds (Huly QB-196).**
  `epoll_wait` takes whole milliseconds and libev rounds UP (`EV_TS_TO_MSEC`, plus a
  `backend_mintime` of 1 ms), so a wait bounded under a millisecond -- an embedder parking its
  thread for 100 µs, a timer 200 µs away -- slept a full one. Measured in qb 3.2's core on WSL2
  g++-14 (Linux 6.6) with qb-vs-others' `parked-timer-wake` probe: a 100 µs timer on a parked
  core fired 1010 µs late at p50, a 1 ms one 110 µs late, a 5 ms one reached through 1 ms parks
  357 µs late, against 0.1 µs on a spinning core. On Linux 5.11 or newer with a libc that declares
  it (glibc 2.35), `epoll_poll` now waits through `epoll_pwait2`, a `struct timespec` the kernel
  honours to the thread's timer slack (50 µs by default, `prctl(PR_SET_TIMERSLACK)`); the kernel
  is asked once per loop at init (`epoll_have_pwait2`, a loop variable rather than a static so two
  loops initialised on two threads never race), an older one answering `ENOSYS` keeps
  `epoll_wait` and the millisecond minimum, and a NOWAIT poll keeps `epoll_wait` on every kernel
  -- both enter the same path and `epoll_wait` copies nothing in, so the non-blocking pass measured
  at its floor (QB-188) pays nothing. `EV_USE_EPOLL_PWAIT2` is the switch, derived like every
  other `EV_USE_*` (CMake `check_symbol_exists`, autotools `AC_CHECK_FUNCS`, or the glibc version
  when neither ran). Windows compiles the same backend over wepoll, whose `epoll_wait` is the
  millisecond one, and keeps it -- and there the measurement refuted the premise the issue was
  filed on: with the system timer resolution read at 15.625 ms, a 1 ms wepoll wait returned in
  1.0–1.5 ms at p50 and 2.4 ms at p99, `timeBeginPeriod(1)` changing nothing (the kernel's waits
  are tickless; its coalescing is the +0.5–1.5 ms), so no high-resolution timer was pursued. The
  io_uring backend keeps libev's 1 ms `backend_mintime` on its timespec wait, unmeasured -- the
  recorded gap. `tests/test-loops.c` `test_epoll_ns_wait` pins it: a blocking run over a 200 µs
  timer, the best of twenty rounds under 800 µs (257 µs measured), a SKIP where the libc or the
  kernel lacks the call; its negative control -- the nanosecond path switched off after the probe
  -- fails it at 1058 µs.
- **The reduced watcher profile keeps `async`.** `QB_EV_WATCHERS_FULL=OFF` used to compile out
  seven families; it now compiles out six — idle, prepare, check, fork, child, embed — and
  leaves `ev_async_start/stop/send` in. An embedder that parks a thread inside `ev_run` needs
  one entry point another thread may call against that concurrent `ev_run`, and `ev_async_send`
  is the only one libev offers; qb 3.2's `VirtualCore` is that embedder. Cost, measured on
  Linux/x86-64: three exported symbols and 24 bytes of `struct ev_loop` (61 `ev_*` / 496 bytes
  against the full profile's 74 / 592).
- **The non-blocking pass at its floor (Huly QB-188).** An `EVRUN_NOWAIT` pass — what an
  embedder that drives the loop from its own scheduler pays on every pass of a thread that owns
  one watcher — did three things only a pass that may sleep needs: it read the clock twice
  (once to size a sleep it would not take, once after the poll), raised the wake-up handshake
  (`pipe_write_wanted = 1` plus a full memory fence, so that a signal handler or an
  `ev_async_send` on another thread would WRITE the evpipe to end a sleep), and — since the
  evpipe is an `ev_io` — counted that pipe as a pollable fd, so the first signal or async
  watcher a loop ever started re-enabled the backend poll for the life of the loop, undoing the
  fix below for every embedder that parks with `ev_async_send` as its wake. Now a NOWAIT pass
  reads the clock once (after the poll, the read timers and callbacks see), leaves the
  handshake down — a sender then takes the flag path it already had for a loop that is not
  sleeping, and the tail of the pass reads `sig_pending` / `async_pending` directly beside
  `pipe_write_skipped`, so a wake-up byte written around a sleep and landing after its poll
  returned is delivered by the next pass rather than by the next poll — and `ev_io_start` /
  `ev_io_stop` do not count the loop's own `pipe_w`. Measured with `bench/bench-pass.c`
  (i9-12900K): WSL2 g++-14, a NOWAIT pass over a timers-only loop **51 → 22 ns**, over a
  quiet socket 132 → 101, an empty loop 50 → 22; MSVC 19.51, timers-only 19.7 → 15.8. In qb
  3.2's core (`qb-vs-others` `ask-cost`): a `co_await qb::ask<E>()` with a 500 ms timeout
  **174 → 115 ns** per round trip on g++ (−34 %), 124 → 115 on MSVC (−7 %; there the pass was
  already cheap because its clock was the system tick — see the Windows clock fix below), a
  one-chunk `ask_stream` with a timeout 240 → 179 / 327 → 319; the untimed ask, the push and
  the one-core pass do not move. `tests/test-loops.c` pins the delivery contract in both
  directions (`test_nowait_async`, `test_nowait_signal`, `test_nowait_clock`: a send or a
  signal between two NOWAIT passes is delivered by the very next pass with no fd to poll, 200
  cross-thread sends into a NOWAIT-only loop and 200 more across parks interleaved with
  NOWAIT passes each delivered before the next, the evpipe not counted after a park, `ev_now`
  advancing across a NOWAIT pass and an expiring timer judged on that pass's own read; the
  unconditional floor rises 20 → 32 with the clock case below). Each of the two mechanisms
  was disabled in turn and the suite rejected both (7 and 3 checks).

### Added

- **`ev_now_set(loop, mono)`, `ev_clock_now()`, `ev_timer_count_addr(loop)`, `ev_timer_next(loop)`
  and `ev_wake_pending_addr(loop)` (Huly QB-190):** the embedder owns the pass. `ev_now_set` hands
  the loop a reading of its own clock (`ev_clock_now`, the monotonic clock the timers run on), and
  the next `EVRUN_NOWAIT` pass reads none: its tail time update stands down for that one pass
  (timers are judged against the supplied time; an older sample is ignored, the loop's clock never
  steps back; a blocking pass always re-reads; the realtime clock follows the sample as the loop's
  own update derives it). The other three are what an embedder reads, inline, to decide that a
  pass has nothing to do and skip `ev_run` altogether: the active timer count, the earliest
  deadline on `ev_clock_now`'s scale (beyond any reading when none), and the flag an
  `ev_async_send` or a signal raises from another thread while no pass was blocking. With the
  pending counts and the io count that is every reason a non-blocking pass could have to enter
  the loop. Measured (`bench-pass`): a pass over one far timer costs 21.8 ns on g++-14 / 28.6 on
  MSVC; given a free sample (`timer+set0`) 10.3 / 15.0 — the loop's bookkeeping floor; the
  embedder's gate alone (`gate`: count, deadline, flag) 1.8 / 0.8. qb 3.2's cores skip the pass:
  a busy core with a far timer 36.6 → 26.3 ns per pass on g++, a quiet socket between two polls
  48.0 → 27.5. `tests/test-loops.c`: `test_now_set` (a fresh supply does not fire a far timer, a
  supply ahead fires it at once, an older supply is ignored, a supply stands for one pass, a
  blocking pass sleeps and re-reads), `test_timer_next` (count and deadline follow start / stop,
  a reading at the deadline means due), `test_wake_pending` (set by a send between passes,
  cleared by the pass that delivers it); unconditional floor 35 → 48. Exports: 85 `ev_*` on POSIX,
  84 on Windows.
- **`EVRUN_NOPOLL`, `ev_io_count_addr(loop)` and `ev_io_fed_addr(loop)` (Huly QB-191):** the
  embedder owns the io cadence. A non-blocking pass with the flag reifies timers and periodics
  and invokes every pending event exactly as before and only leaves the backend call out; a pass
  that would block ignores it (with a descriptor to wait on, the poll is the wake). The two
  addresses are the per-pass inputs of a cadence, read inline: how many descriptors a poll would
  look at, and how many ready ones the last polls reported (`iofed`, one per `fd_event`; it
  grows and wraps), so an embedder polls on every pass while a descriptor is busy and backs off
  while it is quiet. qb 3.2's cores poll a quiet socket once per microsecond instead of once per
  pass — the poll was the whole of what an io pass cost over a timers-only one (101 vs 22 ns on
  WSL2, `bench-pass`'s `fd` shape). `tests/test-loops.c` (`test_nopoll`): an expired timer and a
  fed event under the flag, a readable fd NOT delivered under it and delivered by the next plain
  pass, a blocking pass ignoring it, and the fed count moving only when a poll found the fd
  (unconditional floor 32 → 35). Exports: 80 `ev_*` on POSIX, 79 on Windows.

- **`ev_io_count(loop)`** (`EV_FEATURE_API`, plus `loop_ref::io_count()` in `ev++.h`): the
  number of active `ev_io` watchers, the loop's own wake pipe excluded — the count the fix
  above reads. Covered by
  `tests/test-loops.c` (`test_io_count`, four unconditional checks plus four on POSIX; the
  suite's unconditional floor rises 16 → 20). The exported census is 78 `ev_*` on POSIX and 77
  on Windows.
- **`ev_active_count_addr(loop)` / `ev_pending_count_addr(loop)` and `EV_NUMPRI`** (`EV_FEATURE_API`,
  plus `loop_ref::active_count_addr()` / `pending_count_addr()` in `ev++.h`): read-only aliases of
  the two counters `ev_active_count` and `ev_pending_count` report, pointing into the loop and
  valid until `ev_loop_destroy`. They exist for the same embedder as `ev_active_count`: a scheduler
  that gates every `EVRUN_NOWAIT` pass on "is there anything to do" was paying two out-of-line
  calls and a loop over the priorities on every pass — measured at ~10 % of a one-event pass in
  qb 3.2's core once nothing else in that pass read a clock — where six inline loads answer the
  same question. `*ev_active_count_addr` is the raw referenced-active count (it reads −1 between
  an `ev_unref` and the start it pairs with; test it with `> 0`), and `ev_pending_count_addr` has
  `EV_NUMPRI` entries — one per priority level, the constant is now public — whose sum is
  `ev_pending_count`. Owner thread only, like any other read of the loop. Covered by
  `tests/test-loops.c` (`test_count_addr`, six checks; the suite's unconditional floor rises
  10 → 16 with them).
- **`ev_active_count(loop)`** (`EV_FEATURE_API`, plus `loop_ref::active_count()` and
  `loop_ref::pending_count()` in `ev++.h`): the number of *referenced* active watchers — the
  quantity `ev_run` itself consults to decide whether it keeps looping. It exists for embedders
  that drive the loop with `EVRUN_NOWAIT` from their own scheduler and need to know, before
  paying for a backend poll and two clock reads, whether the loop has anything at all to do:
  `ev_run(EVRUN_NOWAIT)` polls unconditionally, even over an empty loop, and a hot loop calling
  it once per pass measures that cost on every pass. Watchers that were `ev_unref`'d are not
  counted, by design (they do not keep the loop alive either); pending events are reported
  separately by `ev_pending_count`. Covered by `tests/test-loops.c`.
- **A wepoll test suite** (`tests/test-wepoll.c`, Windows-only by registration): the fork's
  headline feature had no dedicated test. Five cases over native winsock SOCKETs, including
  the regression test for the interest-set-modification bug that motivated the fork — a live
  watcher widened to `READ|WRITE` whose re-registration never reached the backend.
- **A loop-mechanics suite** (`tests/test-loops.c`, every platform): multi-loop isolation,
  timer ordering and pacing, `ev_timer_again`, priority-ordered invocation, the README's
  "NULL if unavailable" backend promise, `ev_now`/`ev_iteration` bookkeeping, `ev_feed_event`,
  a real `fork()` + `ev_loop_fork`, a cross-thread `ev_async_send`, and a thousand concurrent
  timers. Both suites carry the same anti-vacuity floor as the watcher suite: a run below its
  unconditional check count fails instead of reading as a pass.

### Fixed

- **The shared object's file version follows the release.** The CMake build derived the library
  `VERSION` as libtool's current.age.revision with age and revision pinned to 0, so every release
  of a major line produced a `libqev.so.5.0.0`: the 5.1.0 archives would have carried a file named
  5.0.0 beside a `SHA256SUMS` saying 5.1.0. The target carries `PROJECT_VERSION` (SONAME
  `libqev.so.5`), and `Makefile.am`'s `VERSION_INFO` is derived from the version the same way
  (current = major + minor, revision = patch, age = minor), so both build systems name the object
  `libqev.so.X.Y.Z`. The release train that checks it is `dev/agent/qev-release.sh` in qb's
  development tree: it verifies a published release by download, the file name included.
- **The CMake build no longer dies on a Windows host that has Git for Windows' `pod2man` on its
  PATH (Huly QB-211).** `find_program(pod2man)` accepted `Git/usr/bin/core_perl/pod2man` -- a
  `#!/usr/bin/perl` script with no extension, which CreateProcess cannot start -- and the
  `qev-man` target being `ALL`, `cmake --build` stopped at "Generating qev.3" with the library
  and the three test binaries never built (ctest: 3 "Not Run"); the same tree configured, built
  and passed 3/3 the moment that directory left the PATH, which is the CI runner's shape and why
  `windows-msvc` never saw it. Running the script through the MSYS perl beside it is no answer
  either (from cmd.exe its @INC is MSYS paths: "Can't locate Pod/Man.pm"). On Windows only a
  native `pod2man` (`.exe`/`.bat`/`.cmd`, Strawberry Perl's for instance) renders the page now; a
  script is reported at configure time and the page skipped -- it is decorative, the library is
  the deliverable. POSIX is unchanged: the kernel runs the shebang and `qev.3` is generated and
  installed as before. Measured on Windows 11 / MSVC 19.51, both PATH shapes, same session.

- **io_uring: from 47× slower than epoll on a quiet fd to parity (Huly QB-81).** Measured for
  the first time against `epoll` on the same loop, the io_uring backend ran an embedder's
  non-blocking pass over one quiet socket at **1345 ns against 28.5** — a self-perpetuating
  syscall storm. `iouring_poll` armed its deadline timerfd at "now" on every timeout-0 poll
  (`if (timeout >= 0.)`), the timerfd expired at once, its one-shot `POLL_ADD` completed,
  `iouring_tfd_cb` drained it, the `POLL_ADD` had to be re-armed through `io_uring_enter`, and the
  next pass armed "now" again: three syscalls a cycle, ~300k cycles a second, whatever the
  embedder's cadence (upstream libev carries the same `>=`; nobody drives it at millions of
  non-blocking passes a second). Three changes. The timerfd is armed only for a poll that will
  SLEEP (`> 0.`) — it is the wake-up of a blocking wait, and libev judges its timers on `mn_now`
  every pass: a quiet pass 1345 → 25.8 ns at a 1 µs cadence (epoll 28.3), 1303 → 39.8 when polled
  on every pass (epoll 124.0), one `io_uring_enter` a second where there were 300k. That exposed
  the second defect: the ring is created `COOP_TASKRUN`, which defers the kernel's completion
  work to the task's next syscall, and a loop that now makes none saw a ready fd only at the
  scheduler tick — wake p50 2.0 ms against epoll's 3.9 µs; the storm had been making that syscall
  by accident. `IORING_SETUP_TASKRUN_FLAG` makes the kernel raise `IORING_SQ_TASKRUN` when such
  work is pending, and the post-drain flush enters (`GETEVENTS`) on that flag as on CQ overflow
  and drains again in the same pass — a memory read when quiet, one syscall when something
  completed; both flags or neither (the setup fallback drops the set). Third, `iouring_tfd_w`,
  the `ev_io` the loop starts on its own timerfd, was counted in `iocnt`, so a timers-only loop
  never had `ev_io_count() == 0` and the no-poll pass of QB-187 and the inline gate of QB-190
  never applied under io_uring: like the wake pipe since QB-188, it is the loop's own —
  `io_is_loop_own()` keeps both out of the count for `ev_io_start` / `ev_io_stop` / `ev_walk`.
  Final figures against epoll (WSL2 6.6, g++-14, one core pinned, medians): quiet-socket pass
  28.8 / **26.4** ns at a 1 µs cadence, 126.9 / **40.9** on every pass, timers-only 26.5 / 26.4,
  wake p50 3.98 / 4.18 µs, a parked thread woken by a socket p50 41.6 / 41.3 µs. Parity with a
  different shape — no syscall on a quiet pass, ~0.2 µs more per delivered event, two syscalls
  per park — and epoll stays the default. Two Linux tests, skipping cleanly where io_uring is out:
  `test_iouring_quiet_nowait` (200k NOWAIT passes over a quiet pipe end on io_uring against the
  same on epoll, ratio ≤ 2; the storm measured 47×) and `test_iouring_blocking_timer` (the
  positive control that the sleeping path still arms its deadline). `LIBEV_FLAGS` selects a
  backend for the standalone suite; qb runs its whole suite on the backend under both
  sanitizers.
- **The wake protocol's cross-thread flags are atomic accesses, and ThreadSanitizer says so
  (Huly QB-192).** `pipe_write_wanted` / `pipe_write_skipped`, `sig_pending` / `async_pending`,
  `ev_async.sent`, `signals[].pending` and `.loop`, and the file-scope `have_realtime` /
  `have_monotonic` every `ev_loop_new` writes were `EV_ATOMIC_T` (`volatile sig_atomic_t`)
  accesses fenced by hand — correct on every target libev shipped on, and a data race by the
  letter of C11 that TSan reported as such at every `ev_async_send` across threads (fifteen
  warnings for eight threads creating loops at once, `test_concurrent_loop_new`). Every such
  access goes through `EV_WAKE_LOAD` / `EV_WAKE_STORE_REL` / `EV_WAKE_STORE_RLX` now:
  `__atomic_load_n` / `__atomic_store_n` on GCC and clang (opt out with
  `EV_NO_ATOMIC_BUILTINS`), the original access token for token on MSVC; the fences stay (strictly
  more ordered), the C99 dialect and the `ev.h` ABI are untouched (no `_Atomic`). Cost nil,
  proven by codegen: g++ -O3 emits the same `movl` for the acquire load and the release/relaxed
  stores as for the volatile access, byte for byte, and `cl /EP` expands the macros to the
  original access. Left plain, each justified in place: `loop_done` (`ev_break` is owner-thread
  only for an embedder), the pre-publication inits of `loop_init` / `ev_async_start`. Found
  because qb's sanitizer presets finally instrument the embedded `ev.c` (its target had never
  received the sanitizer or coverage flags); the clang function sanitizer then had to be told
  about libev's callback dispatch (`EV_NO_SANITIZE_FUNCTION` on `ev_invoke` / `ev_invoke_pending`,
  which call a `void(*)(EV_P_ ev_timer*,int)` through the generic `ev_watcher*` type — the
  contract libev is built on), and `ev_wrap.h` is regenerated from `ev_vars.h` again
  (`sh ./update_ev_wrap`; hand edits since QB-188 had failed its own reproducibility check on
  every POSIX CI job).
- **Windows: the `QueryPerformanceCounter` clock of QB-193 was never compiled in (Huly
  QB-195).** libev's "fixes any misconfiguration" block reads `#ifndef CLOCK_MONOTONIC` and
  forces `EV_USE_MONOTONIC` to 0 — and MSVC has no `CLOCK_MONOTONIC` — 450 lines after QB-193 had
  set it to 1 for `_WIN32`. So `get_clock` was `ev_time`, the loop's "monotonic" time was the
  precise SYSTEM time (QB-193's other half), stepped by every wall-clock adjustment, and the
  QPC path was dead code in the standalone and in qb's copy alike; `test_clock_resolution` could
  not tell, a precise system clock also moving a thousand times in 50 ms without stepping back
  inside them. The first `ev_now_set` case did: `ev_clock_now()` read Unix seconds. The block
  now exempts Windows. Measured after: `ev_clock_now` reads the uptime scale, `ev_now` the
  interpolated realtime, and `bench-pass`'s `timer` shape 31.5 → 28.6 ns (QPC is the cheaper
  read). The figures QB-193 published (a pass 15.8 → 31 ns, a timer arm 5.8 → 24) were those of
  the precise system time; its precision claim held, its monotonicity claim did not until now.
- **The wepoll suite measured nothing: its five cases passed on `fd_kill`'s `EV_ERROR`, never
  through wepoll (Huly QB-194).** `tests/test-wepoll.c` wrote `ev_io_init(&w, cb, (int)sock,
  EV_READ)` — a raw winsock `SOCKET` as the fd, registered nowhere in the `SOCKET ↔ fd`
  registry — so `ev_io_start` resolved it to `INVALID_SOCKET`, wepoll's `EPOLL_CTL_ADD` failed,
  `fd_kill` stopped the watcher and fed it `EV_ERROR | EV_READ | EV_WRITE`, and callbacks that
  never looked at `revents` took the kill for a delivery (`recv()` on the raw value still
  worked: the kill leaves the socket itself intact). Measured on MSVC 19.51: `revents`
  0x80000003 in every case, the loop's io count 0 after the pass, the backend never consulted —
  including case 2, the `87bb2e03` regression the fork exists for. The sockets go through
  `ev_io_init_sock` / `ev_io_set_sock` now and callbacks read `w->handle`; every verdict
  requires `EV_ERROR` absent (a kill is a failure, never a delivery), case 1 also asserts the
  watcher is still active afterwards, case 2 covers both `ev_io_modify` in place and the
  stop / set / start cycle, and the unconditional floor is 5 → 13 with the new `EVRUN_NOPOLL`
  case (QB-191). Replanting the raw-`SOCKET` form is rejected (3 FAIL); the corrected suite
  13/13 ×10. Exposed by that sixth case, which asks whether a pass LOOKED and so counts what
  wepoll fed.

- **Windows: the loop's clocks are `QueryPerformanceCounter` and
  `GetSystemTimePreciseAsFileTime`, not the system tick (Huly QB-193).** `ev_win32.c` read
  the wall clock from `GetSystemTimeAsFileTime` — a memory read of the system TICK, stepping
  every 1 to 15.6 ms (2.2 ms measured on Windows 11) — and MSVC having no `clock_gettime`,
  `EV_USE_MONOTONIC` was 0 and that same tick was the MONOTONIC clock: every timer was judged
  at the tick's granularity (a 0-second timer started and run inside one tick did not fire; a
  1 ms timeout could fire 16 ms late), and a wall-clock adjustment moved the loop's idea of
  now. The monotonic clock is `QueryPerformanceCounter` now (sub-microsecond, never steps
  back, no syscall), the wall clock `GetSystemTimePreciseAsFileTime` (Windows 8+, resolved at
  run time with the coarse call as the fallback, read once per `MIN_TIMEJUMP/2` like every
  other host). Found by the loop suite the first time it ran on MSVC: `test_io_count`'s
  0-second timer did not fire on its NOWAIT pass, and the re-init of the still-active watcher
  corrupted the heap for the check after it. What it costs — the honest half: a precise read
  is ~16 ns where the tick was 3, so on MSVC a non-blocking pass is 15.8 → 31 ns, a timer arm
  with `ev_now_update` 5.8 → 24, and qb's timed ask 115 → 166 ns; the qev programme's next
  steps take the libev timer off the request path and hand the embedder's own reading to the
  loop (Huly QB-189, QB-190). `test_clock_resolution` pins it: `ev_now` moves at least 1000
  times in 50 ms of back-to-back reads and never steps back; the MSVC loop suite is
  **39 run / 0 failed / 3 skipped** (was 27 / 2 / 2).

- **A loop with no fd watcher no longer pays a backend poll it cannot use.** `ev_run` called
  `backend_poll` unconditionally, so an `EVRUN_NOWAIT` pass over a loop holding only timers —
  the shape an embedder's request timeout, retry or sleep leaves behind — cost a bare
  `epoll_wait(0)` / `kevent` / wepoll syscall on every pass for the life of the timer. Measured
  in qb 3.2's core on i9-12900K / WSL2 g++-14: a coroutine request/reply that arms a 500 ms
  timeout cost **~800 ns** per round trip against 46 ns without the timeout, three passes each
  paying the syscall. The loop now keeps a count of its active `ev_io` watchers (the timerfd
  and the signalfd included, since they are `ev_io`s on real fds; the loop's own evpipe is not
  — see the non-blocking pass entry above) and
  skips the poll when that count is zero AND the wait would not block anyway; a blocking wait
  is kept, because with no fd it is the sleep. Timers, periodics, idle/prepare/check and
  pending events are reified exactly as before — `tests/test-loops.c` (`test_io_count`) pins
  that a timers-only `EVRUN_NOWAIT` pass still fires an expired timer and that a timers-only
  blocking run still sleeps.

## [5.0.0] — 2026-08-19

qev 5.0 is the first release of the maintained continuation of **libev 4.33**, which
upstream stopped at in 2020. It bundles a hardened **wepoll 1.5.8** for native Windows
support and carries around **70 substantive code changes** versus 4.33 (license-header
swaps, version bumps and whitespace excluded).

### The C API is libev's, unchanged

`ev_run`, `ev_io_start`, `ev_timer_init`, `struct ev_loop` — every name, every
signature, every semantic. Porting a libev program is one include-path edit:
`<ev.h>` becomes `<qev/ev.h>`. Nothing else moves.

### Everything that reaches a filesystem is ours

An installed qev never overwrites an installed libev. The archive is `libqev.a`, the
headers install under `include/qev/`, the CMake package is `find_package(qev)` →
`qb::ev`, pkg-config is `qev.pc`, the manual page is `qev.3`, and the include guards
are `QB_EV_*` so one translation unit can hold both `<qev/ev.h>` and a real `<ev.h>`.

What is **not** supported is linking qev and a real libev into the same program: both
export the same `ev_*` symbols and libev is a single translation unit, so an archive
is all-or-nothing. The linker either refuses with `duplicate symbol`, or — when the
program touches only the symbols both provide — resolves them silently from whichever
archive came first.

qev is **not** binary-compatible with libev 4.x and does not claim to be:
`ev_version_major()` reports 5, and libev's own documented check is
`assert(ev_version_major() == EV_VERSION_MAJOR)`, which a 4.x consumer fails by
construction. Recompile; do not swap the object.

The `event.h` **libevent** compatibility layer is retained but **no longer built by
default** (`-DQB_EV_LIBEVENT_COMPAT=ON`). It exports 24 *unprefixed* upstream libevent
symbols, and libevent is far more widely deployed than libev.

### Watcher families

All fourteen are built in a standalone qev. A host that sets `QB_EV_WATCHERS_FULL=OFF`
— as the qb Actor Framework does — compiles out idle, prepare, check, fork, child,
async and embed: 16 fewer symbols on that host's link line, and a smaller
`struct ev_loop`.

### Packaging

- **Component-aware install.** `qev_Runtime` carries the versioned shared object and
  its SONAME symlink; `qev_Development` carries headers, static archive, unversioned
  link symlink, CMake package and `qev.pc` — the `libqev` / `libqev-dev` split, drawn
  by the build instead of by hand.
- **CPack**, binary (per component) and source.
- **`DEBUG_POSTFIX`** so a Debug and a Release build share a prefix without the second
  overwriting the first.
- **`target_compile_features(qev PUBLIC c_std_99)`** — the language level is a
  contract, not a hope.
- **`BUILD_TESTING`** honoured, so the switch every CI already sets works here.
- **`LICENSE` and `THIRD-PARTY-NOTICES` are installed**, into both components. BSD-2
  clause 2 asks a binary redistribution to carry the upstream notice, and until this
  release nothing put either file on disk — only the source archive was compliant,
  and only because CPack copies the whole tree into it.
- **The manual page is generated by the CMake build too**, when `pod2man` is present.
  `qev.3` had been an autotools-only artefact while README and CHANGELOG both named it
  among the things an install produces.
- **`autogen.sh` is executable.** It was committed mode 644, so the `./autogen.sh` both
  README and CONTRIBUTING tell you to run answered `permission denied`.
- **The reduced watcher profile builds its own tests.** `-DQB_EV_WATCHERS_FULL=OFF` — the
  profile qb ships — did not compile the watcher suite, so the verification CONTRIBUTING
  asks for could not be performed. Each family is now gated on its `EV_*_ENABLE` macro and
  skips rather than failing to build, and the suite refuses to report success when fewer
  than its four unconditional checks ran.

The two largest pieces of work are a from-scratch rewrite of the `io_uring`
backend and making libev's `epoll` backend genuinely usable on Windows via IOCP.

### Backends — new & rewritten

- **`io_uring` backend rewritten from scratch** (`ev_iouring.c`): uses the kernel
  `<linux/io_uring.h>` ABI, precomputed ring pointers instead of offset
  arithmetic, and a clean submit/drain/poll structure. Validates the
  kernel-reported ring layout (rejects zero entry counts, overflowing/oversized
  maps, out-of-window head/tail/mask/array offsets), flushes the CQ-overflow
  backlog, falls back when `MAP_POPULATE` is refused, bounds its drain/spin/EINTR
  budgets, and cleans up every resource on each init-failure path. Opts into
  `IORING_SETUP_SINGLE_ISSUER`/`COOP_TASKRUN` with graceful downgrade on old
  kernels; a documented decision *not* to use multishot `POLL_ADD` (level-triggered,
  breaks libev's one-shot semantics).
- **Windows `epoll` backend via vendored wepoll** (`ev_epoll.c`, `wepoll.c/.h`):
  on `_WIN32` the backend uses wepoll (IOCP/AFD-backed epoll) with a real
  `fd → SOCKET` translation, so `ev_io` can finally watch native winsock handles —
  something upstream's `_osfhandle` aliasing never actually made work.
- **`event_compat.h`** vendored so legacy libevent 1.x code compiles against qev.

### Added

- **Native-socket `ev_io` on Win32**: an `ev_io.handle` member, `ev_io_set_sock`/
  `ev_io_init_sock` and `ev_win32_socket_fd()`, backed by a thread-safe, refcounted
  `SOCKET ↔ fd` registry (`CRITICAL_SECTION` + `INIT_ONCE`); mirrored by C++
  `ev::io` overloads in `ev++.h`.
- **Compile-time ABI assertions** (`EV_STATIC_ASSERT`) pinning the watcher
  common-initial-sequence, so a future field reorder fails the build instead of
  becoming silent UB in the up-casts.
- **Standalone tooling**: a watcher-coverage test (`tests/test-watchers.c`,
  exercises all 14 watcher types), a cross-backend benchmark
  (`bench/bench-backends.c`, reports the best backend on the machine), a build
  matrix script (`scripts/test-build-matrix.sh`), GitHub Actions CI, modern CMake
  package config (`find_package(libev)`), and updated autotools.

### Changed

- **macOS uses `kqueue` instead of `select`**: upstream strips `KQUEUE` on Apple
  and forces `select` (O(n), `FD_SETSIZE` 1024 ceiling); qev keeps kqueue for
  socket/pipe loops (only stripping the kqueue-backed, unreliable macOS `poll`),
  with a documented caveat that kqueue is not used for regular-file readiness.
- **`select` demoted to a strict last-resort fallback** on every platform.
- **`backend_fd` widened to `uintptr_t`** across every backend, with a uniform
  `EV_BACKEND_FD_INVALID` sentinel — enables Windows `HANDLE` storage and avoids
  sign issues.
- **Consistent `EPOLLRDHUP`/`POLLRDHUP` TCP half-close** across epoll, poll, port
  and wepoll, so a peer shutdown wakes the read watcher.
- **`MAX_BLOCKTIME` lowered 59.743 → 0.743 s**, with the longer `MAX_BLOCKTIME2`
  sleep gated on a monotonic clock.

### Fixed

- **`ev_loop_destroy` use-after-close**: upstream unconditionally `close()`'d
  `backend_fd` *before* `iouring_destroy`/`linuxaio_destroy`, which then
  munmap'd/stopped a watcher on a dead fd. qev skips the close for those backends
  and adds a wepoll `epoll_close` path.
- **kqueue dropped registrations on EINTR**: the changelist was cleared before
  `kevent` consumed it; now `kevent` is EINTR-retried and the changelist cleared
  only after success.
- **win32 `accept()` failure detection**: compared against `INVALID_SOCKET`
  (Winsock never returns negative) instead of `< 0` — upstream's check never fired
  (flagged with a TODO upstream).
- **`port` backend scanned uninitialized completion slots**: `port_getn` leaves
  `nget` undefined on error; qev forces `nget = 0`.
- **`linuxaio` epoll `backend_fd` leak** closed on `io_setup` failure; the internal
  epoll watcher is stopped in destroy; `io_events[0]` zero-length array → C99 FAM.
- **io_uring syscall-name typo**: upstream defined the fallback under the
  non-existent `SYS_io_uring_wregister`; qev uses the real `SYS_io_uring_register`
  (427).
- **libevent compat shim (`event.c`)**: NULL-pointer guards across the whole API,
  idempotent `event_init`, correct `event_base_free`, and `event_pending` reports
  the true remaining timeout (via `ev_timer_remaining`) honoring the events mask.
- **`ev_once`** validates its arguments and no longer leaks when the callback could
  never fire; **`ev_realloc_emul`** handles negative/zero sizes correctly.
- **`assert(("msg", expr))` comma-operator idiom** replaced with
  `EV_ASSERT_MSG(expr, msg)` (the string, not the condition, was being asserted).

### Hardening (undefined behaviour / robustness)

- **Array-growth integer overflow**: geometric doubling now runs in `size_t`
  (signed-int `<<=` overflow is UB), the narrowing is clamped to `INT_MAX`, and
  `array_realloc` rejects byte sizes over `LONG_MAX` via `ev_syserr`.
- **inotify read buffer aligned** to `struct inotify_event` via a union (was
  misaligned int loads — UB, faults on strict-alignment CPUs).
- **fd-range guards** before indexing `anfds[]` in the epoll/kqueue/poll/port paths.
- **Bounded EINTR retry loops** (cap 255) around `select()`, `kevent()` and the
  linuxaio `io_cancel` resubmit (was an unbounded `for(;;)`).
- **`offsetof` inline accessors** replace strict-aliasing watcher casts (paired with
  the compile-time ABI assertions above).

### Portability

- **Config-macro guards rewritten** from bare token tests to `defined()` checks
  (dozens of `__linux`/`__GLIBC__`/`_MSC_VER`/`SYS_*` conditions) — no `-Wundef`
  breakage under strict builds.
- **Time-conversion macros** (`EV_TV_SET`/`EV_TS_SET`/`…_GET`) made overflow- and
  type-safe (cast through `ev_tstamp`/`time_t`, platform-correct `tv_usec` type).
- **Dual config-header discovery** (CMake `ev_config.h` vs autotools `config.h`);
  `ev.h` is self-contained via `__has_include`.
- **`fd_valid` on Win32 uses `getsockopt(SO_ERROR)`** (mapping `WSAENOTSOCK` →
  `EBADF`) instead of comparing a SOCKET to `-1`.

### Build & modernization

- **Explicit parentheses in `ev_io_modify`**: `(ev)->events & EV__IOFDSET | (events_)`
  → `((ev)->events & EV__IOFDSET) | (events_)`. Behaviour is unchanged (`&` already
  binds tighter than `|`); this silences `-Wparentheses` under strict builds.
- **Warning-clean** under a strict `-Wall -Wextra -Wpedantic -Wshadow -Wcast-align …`
  set; passes ASan/UBSan; validated on Linux (GCC/Clang) and macOS.
- **MIT relicensing** (original libev/wepoll BSD-2 notices retained), SPDX headers,
  standalone CMake with `find_package(libev)`, pkg-config (`libev.pc`), version
  bumped to 5.0.

### wepoll fixes (on top of wepoll 1.5.8)

- **`epoll__create`** closes the IOCP handle before `port_delete` on the
  handle-collision path (upstream leaked it).
- **`epoll_ctl`/`epoll_wait`** reject NULL `event`/`events` buffers with `EINVAL`
  instead of dereferencing NULL.
- **`epoll_ctl` EBADF path** validates the SOCKET via `getsockopt(SO_ERROR)` rather
  than misapplying `GetHandleInformation` to a winsock SOCKET.
- **`port_wait`** guards `maxevents * sizeof` against overflow and returns `ENOMEM`
  on allocation failure instead of silently truncating to a 256-entry buffer.

---

Based on libev © Marc Alexander Lehmann and wepoll © Bert Belder; see
[THIRD-PARTY-NOTICES](THIRD-PARTY-NOTICES).

qev forks libev at 4.33. For the pre-5.0 (upstream libev) history, see the
[libev changelog](http://cvs.schmorp.de/libev/Changes?view=markup).

[Unreleased]: https://github.com/isndev/qev/compare/v5.2.0...HEAD
[5.2.0]: https://github.com/isndev/qev/compare/v5.1.0...v5.2.0
[5.1.0]: https://github.com/isndev/qev/compare/v5.0.0...v5.1.0
[5.0.0]: https://github.com/isndev/qev/releases/tag/v5.0.0
