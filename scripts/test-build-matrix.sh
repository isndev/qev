#!/usr/bin/env bash
# qb-ev exhaustive build matrix.
#
# Usage:
#   scripts/test-build-matrix.sh native      # build on the host (macOS/Linux)
#   scripts/test-build-matrix.sh gcc|clang   # inside an Ubuntu container (apt-install first)
#
# Exercises: CMake static + shared, autotools ./configure && make (libtool static
# + shared), find_package(qev) consumer (static & shared), ASan/UBSan smoke,
# per-backend runtime probe, the C++ (ev++.h) wrapper suite against the library and in the
# single-loop (EV_MULTIPLICITY=0) embedding profile, the opt-in profile (linux aio backend +
# libevent compatibility layer) with its tests, and on Linux the internals test built as a host
# without <linux/aio_abi.h> would build it.
#
# Emits "RESULT|<cell>|<PASS|FAIL|SKIP>|<detail>" lines and a final summary.
# Exits 0 by default (the caller tallies RESULT lines). Set STRICT=1 to exit
# non-zero when any cell FAILs (used by CI).
#
# Env: CC/CXX override the compiler. seccomp=unconfined is recommended in Docker
# so the io_uring backend is actually reachable.
set -u

MODE="${1:-native}"
SRC_RO="${SRC_RO:-/src}"
[ "$MODE" = native ] && SRC_RO="${SRC_RO_NATIVE:-$PWD}"
WORK="${WORK:-/work}"
[ "$MODE" = native ] && WORK="$(mktemp -d "${TMPDIR:-/tmp}/qev-matrix.XXXXXX")"

PASS=0; FAIL=0; SKIP=0
res(){ printf 'RESULT|%s|%s|%s\n' "$1" "$2" "${3:-}"; case "$2" in PASS)PASS=$((PASS+1));; FAIL)FAIL=$((FAIL+1));; SKIP)SKIP=$((SKIP+1)); notrun "$1" - "cell skipped: ${3:-}";; esac; }
# What the row did not run (Huly QB-1283). Every SKIP line a suite prints, every backend the host refuses and every
# cell that reports SKIP is printed as a NOTRUN line and kept in notrun.log; the skip-list cell, last, holds them
# against the row's list (QEV_ROW names the row: .github/ci/skips/<row>.txt), exactly and both ways
# (scripts/skip-list.sh). A run with no row named prints them all and applies no list.
notrun(){ printf 'NOTRUN|%s|%s|%s\n' "$1" "$2" "$3" | tee -a "$WORK/notrun.log"; }
notrun_of(){ bash "$WORK/scripts/skip-list.sh" "$@" | tee -a "$WORK/notrun.log"; }
# Why a cell failed, from its logs (the configure or install log first): their first compiler, linker, CMake or CTest
# error lines, each with the line after it (a CMake error's message), else a word that they hold none and their last
# lines -- a configure failure is named, never an empty message or "Configuring incomplete" alone; a link error by the
# symbol the linker names before its own "error:" line; a suite by CTest's own list of the tests that failed, up to
# three, whatever their status -- an abort is one --, then by the checks of its own that failed (its `  FAIL  ` lines,
# four per log at most) and by a loop's own fatal error (`(libev) ...`, what ev_syserr prints before it aborts: a suite
# that died there printed no FAIL line) (qb Huly QB-1283).
why(){ local e f; e=$( { grep -h -E -m3 -A1 'error:|CMake Error|undefined reference|Undefined symbols|tests failed out of' "$@"; grep -h -A3 'The following tests FAILED:' "$@"; grep -h -m4 -E '^[[:space:]]+FAIL  ' "$@"; grep -h -m2 -E '^\(libev\) ' "$@"; } 2>/dev/null | grep -v '^--$' | tr -s ' \n\t' ' ')
  if [ -n "$e" ]; then printf '%s' "$e"
  else
    printf 'no error line in %s; their last lines: ' "$*"; for f in "$@"; do tail -n 3 "$f" 2>/dev/null; done | tr -s ' \n' ' '
    for f in "$@"; do [ -e "$f" ] || printf '(never made: %s) ' "$f"; done
  fi; }
have(){ command -v "$1" >/dev/null 2>&1; }

# ---- toolchain (container only) -------------------------------------------
if [ "$MODE" = gcc ] || [ "$MODE" = clang ]; then
  export DEBIAN_FRONTEND=noninteractive
  apt-get update -qq >/tmp/apt.log 2>&1
  PKGS="cmake make pkg-config git ca-certificates autoconf automake libtool m4 perl libssl-dev zlib1g-dev"
  if [ "$MODE" = gcc ]; then PKGS="$PKGS gcc g++"; export CC=gcc CXX=g++; else PKGS="$PKGS clang"; export CC=clang CXX=clang++; fi
  apt-get install -y -qq $PKGS >>/tmp/apt.log 2>&1 || { echo "APT FAILED"; tail -20 /tmp/apt.log; }
fi
: "${CC:=cc}"; : "${CXX:=c++}"
echo "== qb-ev matrix mode=$MODE  CC=$CC ($($CC --version 2>/dev/null|head -1))  on $(uname -srm) =="

rm -rf "$WORK"; mkdir -p "$WORK"; cp -a "$SRC_RO"/. "$WORK"/ 2>/dev/null
cd "$WORK" || { echo "no workdir"; exit 0; }

# ---- smoke sources --------------------------------------------------------
cat > smoke.c <<'EOF'
#include <qev/ev.h>
#include <stdio.h>
static int ticks=0;
static void tcb(struct ev_loop*l, ev_timer*w, int r){ (void)w;(void)r; if(++ticks>=3) ev_break(l, EVBREAK_ALL); }
int main(void){
  struct ev_loop*l=ev_default_loop(0);
  if(!l){ printf("NO DEFAULT LOOP\n"); return 1; }
  printf("default backend=0x%x ver=%d.%d\n", ev_backend(l), ev_version_major(), ev_version_minor());
  ev_timer t; ev_timer_init(&t,tcb,0.001,0.001); ev_timer_start(l,&t);
  ev_run(l,0);
  printf("ticks=%d %s\n", ticks, ticks>=3?"OK":"BAD");
  return ticks>=3?0:1;
}
EOF
cat > backend.c <<'EOF'
#include <qev/ev.h>
#include <stdio.h>
#include <stdlib.h>
int main(int argc,char**argv){
  unsigned want=(unsigned)strtoul(argv[1],0,0);
  if(!(ev_supported_backends()&want)){ printf("UNSUP 0x%x\n",want); return 2; }
  struct ev_loop*l=ev_loop_new(want);
  if(!l){ printf("NULL 0x%x\n",want); return 2; }
  unsigned got=ev_backend(l);
  printf("want=0x%x got=0x%x %s\n",want,got,got==want?"MATCH":"FALLBACK");
  ev_loop_destroy(l);
  return got==want?0:3;
}
EOF
cat > smoke.cpp <<'EOF'
// Constructing a loop proves the header parses and the archive links. It proves nothing about
// the watcher paths, and that gap is not hypothetical: `ev::io::set(int)` called ev_io_modify()
// where that name was only a MACRO writing w->events in memory, never telling the backend, and
// this cell watched it happen for two months without a word. So the wrapper is now DRIVEN --
// arm a watcher, retarget it with set(int) while it is ACTIVE (the exact path that broke), and
// require the callback to fire.
#include <qev/ev++.h>
#include <cstdio>
#include <cstdlib>

#if defined(_WIN32)
#  include <winsock2.h>
#else
#  include <unistd.h>
#endif

static int fired = 0;

struct probe {
    ev::io   io;
    ev::timer bail;
    int      wfd;

    void on_io(ev::io &w, int revents) { fired = 1; w.stop(); bail.stop(); }
    void on_bail(ev::timer &, int)     { std::puts("cxx FAIL: watcher never fired"); std::exit(3); }
};

int main() {
    ev::default_loop loop;
    std::printf("cxx backend=0x%x\n", loop.backend());

    int fds[2];
#if defined(_WIN32)
    // Winsock has no pipe(), and wepoll only watches SOCKETs anyway -- which is the point on
    // this platform. Build a connected loopback pair by hand.
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { std::puts("cxx FAIL: WSAStartup"); return 2; }
    SOCKET lsn = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = 0;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int alen = static_cast<int>(sizeof a);
    if (lsn == INVALID_SOCKET || bind(lsn, (sockaddr *) &a, alen) != 0 || listen(lsn, 1) != 0 ||
        getsockname(lsn, (sockaddr *) &a, &alen) != 0) { std::puts("cxx FAIL: listen"); return 2; }
    SOCKET cli = socket(AF_INET, SOCK_STREAM, 0);
    if (cli == INVALID_SOCKET || connect(cli, (sockaddr *) &a, alen) != 0) { std::puts("cxx FAIL: connect"); return 2; }
    SOCKET srv = accept(lsn, nullptr, nullptr);
    if (srv == INVALID_SOCKET) { std::puts("cxx FAIL: accept"); return 2; }
    closesocket(lsn);
    fds[0] = static_cast<int>(srv);   // read end  (watched)
    fds[1] = static_cast<int>(cli);   // write end (poked)
#else
    if (pipe(fds) != 0) { std::perror("pipe"); return 2; }
#endif

    probe p;
    p.wfd = fds[1];

    // Watch the WRITE end for READ: never ready, so nothing fires.
    p.io.set<probe, &probe::on_io>(&p);
    p.io.start(fds[1], ev::READ);

    // Flush that registration all the way into the backend FIRST. Without this the retarget
    // below is masked -- start() only MARKS the fd changed, and the pending fd_reify() would
    // read the already-updated mask and register the right thing even with the defect present.
    // Measured: the control planted the pre-87bb2e03 body and this cell still passed until the
    // pump was added, i.e. it was testing nothing.
    loop.run(EVRUN_NOWAIT);

    // Now retarget a watcher the backend has already registered. This is the path that broke:
    // set(int) must tell the backend, not just rewrite w->events.
    p.io.set(ev::WRITE);

    p.bail.set<probe, &probe::on_bail>(&p);
    p.bail.start(2.0);

    loop.run();
    if (!fired) { std::puts("cxx FAIL: loop returned without firing"); return 4; }
    std::puts("cxx io::set(int) retarget ok");
    return 0;
}
EOF

# ---- ver check ------------------------------------------------------------
# Six places carry this number by hand, and qb has been bitten three times by exactly that shape:
# a version literal that stopped agreeing with its source and nothing looked. There is no single
# source of truth to derive from here (autotools and CMake each want their own), so the next best
# thing is to make disagreement loud.
V=$(grep -m1 'EV_VERSION_MAJOR' ev.h | grep -o '[0-9]*')
Vm=$(grep -m1 'EV_VERSION_MINOR' ev.h | grep -o '[0-9]*')
# NOT `grep 'VERSION [0-9]'` -- that matches cmake_minimum_required(VERSION 3.22) first and
# yields an empty string, which then 'disagrees' with everything. The project() version is the
# one on its own indented line.
CMV=$(grep -m1 -E '^[[:space:]]*VERSION[[:space:]]+[0-9]+\.[0-9]+\.[0-9]+' CMakeLists.txt | grep -oE '[0-9]+\.[0-9]+\.[0-9]+')
# CMake's is the one full X.Y.Z (ev.h carries MAJOR and MINOR only): every other site is compared
# with what that triple DERIVES, not with a shape that happens to hold for X.0.0.
CX=${CMV%%.*}; CY=${CMV#*.}; CY=${CY%%.*}; CZ=${CMV##*.}
# AC_INIT spells X.Y.Z -- or X.Y when Z is 0, which is what 5.0.0 shipped with.
ACV=$(grep -m1 'AC_INIT' configure.ac | grep -oE '\[[0-9]+\.[0-9]+(\.[0-9]+)?\]' | head -1 | tr -d '[]')
LTV=$(grep -m1 'VERSION_INFO *=' Makefile.am | grep -oE '[0-9]+:[0-9]+:[0-9]+')
# libtool's -version-info is current:revision:age, and it names the object
# lib.so.(current-age).age.revision -- so X.Y.Z is (X+Y):Z:Y, which gives libqev.so.X.Y.Z with
# SONAME libqev.so.X, exactly what the CMake build makes of PROJECT_VERSION. This cell used to
# want X:Y:0, right at 5:0:0 and nowhere else (5:1:0 names libqev.so.5.0.1), and AC_INIT in two
# components only: the 5.1.0 release commit, whose sites were all correct, went red on three
# platforms and the train stopped before its tag.
LTW=""; [ -n "$CMV" ] && LTW="$((CX + CY)):$CZ:$CY"
# '^## \[[0-9]', not '^## \[': the first heading is now [Unreleased], which carries no number
# and would make this yield an empty string that then 'disagrees' with every other site.
CLV=$(grep -m1 -E '^## \[[0-9]' CHANGELOG.md | grep -oE '[0-9]+\.[0-9]+\.[0-9]+')
# The README no longer carries a hand-typed version: the badge is derived from the latest
# release by shields.io, so it cannot drift. What is checked instead is that it is STILL the
# derived one -- reverting to a literal would reintroduce the very site this cell guards.
RDV=$(grep -qF 'img.shields.io/github/v/release/isndev/qev' README.md && echo derived || echo MISSING)
detail="ev.h=$V.$Vm cmake=$CMV autoconf=$ACV libtool=$LTV (wants ${LTW:-?}) changelog=$CLV readme=$RDV"
bad=""
# An unreadable triple first: two empty strings compare EQUAL, and every derivation below
# would then agree with nothing at all.
[ -n "$CMV" ]              || bad="$bad cmake-unreadable"
[ "$V.$Vm" = "$CX.$CY" ]   || bad="$bad ev.h"
{ [ "$ACV" = "$CMV" ] || { [ "$CZ" = 0 ] && [ "$ACV" = "$CX.$CY" ]; }; } || bad="$bad autoconf"
[ "$LTV" = "$LTW" ]        || bad="$bad libtool"
[ "$CLV" = "$CMV" ]        || bad="$bad changelog"
[ "$RDV" = derived ]       || bad="$bad readme-badge-not-derived"
[ -z "$bad" ] && res version-surface PASS "$detail" \
               || res version-surface FAIL "disagree:$bad ($detail)"

# ---- cell: cmake static ---------------------------------------------------
if cmake -S . -B b-static -DCMAKE_BUILD_TYPE=Release >b-static-cfg.log 2>&1 \
   && cmake --build b-static -j >b-static.log 2>&1 && ls b-static/libqev.a >/dev/null 2>&1; then
  W=$(grep -ci 'warning:' b-static.log)
  [ "$W" = 0 ] && res cmake-static PASS "libqev.a, 0 warn" || res cmake-static FAIL "$W warnings: $(grep -i -m2 'warning:' b-static.log | tr '\n' ' ')"
else res cmake-static FAIL "build error: $(why b-static-cfg.log b-static.log)"; fi

# The ordinary POSIX lane must execute every registered suite, not only build them: watchers,
# loops, the ev++.h suite and the libevent layer's everywhere (Huly QB-1071) -- four at least --,
# wallclock everywhere (ev.c without a monotonic clock), and on Linux linux-internals and
# linux-internals-size, each by its name: the size build is the only one that compiles ev.c's
# syscall asm, and a count could not see a suite go (qb Huly QB-1283) -- once the suites were
# counted at all: a configure that failed is named by why(). Whether the Linux
# internals must be there is asked of the HOST -- does <sys/timerfd.h> compile -- never of the
# build's cache, the very input of the registration checked: a configure that lost the header
# while the host has it fails here. And the other disagreement -- the probe
# failing while CMake found the header -- is the probe's own failure, never the host's (a CC that
# takes no source from its standard input, a link that fails): named here and by the no-aio cell,
# which both fail; silent, the internals' names were not required and that cell skipped as on a
# host without the header.
REGISTERED=$(ctest --test-dir b-static -N 2>/dev/null | grep -c 'Test #' || true)
UNREGISTERED=""
HOST_TIMERFD=0
CACHE_TIMERFD=0
PROBE_WRONG=""
if [ "$(uname -s)" = Linux ]; then
  if printf '#include <sys/timerfd.h>\nint main(void) { return 0; }\n' | $CC -x c - -o /dev/null >/dev/null 2>&1; then
    HOST_TIMERFD=1
  fi
  grep -q '^HAVE_SYS_TIMERFD_H:INTERNAL=1' b-static/CMakeCache.txt 2>/dev/null && CACHE_TIMERFD=1
  if [ "$HOST_TIMERFD" = 0 ] && [ "$CACHE_TIMERFD" = 1 ]; then
    PROBE_WRONG="the host probe for <sys/timerfd.h> failed while CMake found it: the probe, not the host"
  fi
fi
if [ "$REGISTERED" -gt 0 ]; then
  SUITES=wallclock
  if [ "$HOST_TIMERFD" = 1 ] || [ "$CACHE_TIMERFD" = 1 ]; then SUITES="$SUITES linux-internals linux-internals-size"; fi
  for suite in $SUITES; do
    ctest --test-dir b-static -N 2>/dev/null | grep -qE "Test +#[0-9]+: $suite\$" || UNREGISTERED="$UNREGISTERED $suite"
  done
  if [ "$HOST_TIMERFD" = 1 ] && [ "$CACHE_TIMERFD" != 1 ]; then
    UNREGISTERED="$UNREGISTERED (the configure lost <sys/timerfd.h>, which the host has)"
  fi
fi
# A probe that is the one wrong is said as that, never under "not registered:" -- every suite may be registered then
# as well. And the suites' NOTE lines -- a signal leg's try that witnessed nothing and was made again -- are
# counted from CTest's own record of every test's output (Testing/Temporary/LastTest.log: a passing test's output is
# in no other log), the first one quoted: a RESULT line is all a CI job log shows of this cell, and a leg that needed
# two or three tries left no trace there.
if [ "$REGISTERED" -ge 4 ] && [ -z "$UNREGISTERED" ] && [ -z "$PROBE_WRONG" ] && ctest --test-dir b-static --output-on-failure >b-static-ctest.log 2>&1; then
  EXECUTED=$(grep -cE '^[[:space:]]*[0-9]+/[0-9]+ Test' b-static-ctest.log || true)
  notrun_of ctest cmake-full-suites b-static/Testing/Temporary/LastTest.log
  SKIPPED=$(grep -c '^  SKIP  ' b-static/Testing/Temporary/LastTest.log 2>/dev/null || true)
  NOTES=$(grep -c '^  NOTE  ' b-static/Testing/Temporary/LastTest.log 2>/dev/null || true)
  NOTED=" notes=${NOTES:-0}"
  [ "${NOTES:-0}" -gt 0 ] && NOTED="$NOTED (the first: $(grep -m1 '^  NOTE  ' b-static/Testing/Temporary/LastTest.log | sed 's/^ *NOTE *//' | cut -c1-200))"
  if [ "$EXECUTED" -ge 4 ]; then
    res cmake-full-suites PASS "registered=$REGISTERED executed=$EXECUTED skipped=$SKIPPED$NOTED"
  else
    res cmake-full-suites FAIL "registered=$REGISTERED executed=$EXECUTED skipped=$SKIPPED$NOTED"
  fi
elif [ -n "$UNREGISTERED" ]; then
  [ -f b-static/Testing/Temporary/LastTest.log ] && notrun_of ctest cmake-full-suites b-static/Testing/Temporary/LastTest.log
  res cmake-full-suites FAIL "registered=$REGISTERED; not registered:$UNREGISTERED${PROBE_WRONG:+; and $PROBE_WRONG}"
elif [ -n "$PROBE_WRONG" ] && [ "$REGISTERED" -ge 4 ]; then
  res cmake-full-suites FAIL "registered=$REGISTERED, wallclock and the two internals suites among them; $PROBE_WRONG"
else
  [ -f b-static/Testing/Temporary/LastTest.log ] && notrun_of ctest cmake-full-suites b-static/Testing/Temporary/LastTest.log
  res cmake-full-suites FAIL "registered=$REGISTERED skipped=$(grep -c '^  SKIP  ' b-static/Testing/Temporary/LastTest.log 2>/dev/null || echo 0); $(why b-static-cfg.log b-static.log b-static-ctest.log)"
fi

# ---- cell: cmake shared ---------------------------------------------------
if cmake -S . -B b-shared -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON >b-shared-cfg.log 2>&1 \
   && cmake --build b-shared -j >b-shared.log 2>&1; then
  SO=$(ls b-shared/libqev.so* b-shared/libqev*.dylib 2>/dev/null | head -1)
  W=$(grep -ci 'warning:' b-shared.log)
  if [ -n "$SO" ] && [ "$W" = 0 ]; then res cmake-shared PASS "$(basename "$SO"), 0 warn"; else res cmake-shared FAIL "so='$SO' warn=$W: $(grep -i -m2 'warning:' b-shared.log | tr '\n' ' ')"; fi
else res cmake-shared FAIL "build error: $(why b-shared-cfg.log b-shared.log)"; fi

# ---- cell: cmake install + find_package(qev) consumer (static) ------------
cmake --install b-static --prefix "$WORK/pfx-st" >inst-st.log 2>&1
mkdir -p consumer && cat > consumer/CMakeLists.txt <<'EOF'
cmake_minimum_required(VERSION 3.22)
project(c C)
find_package(qev 5 REQUIRED)
add_executable(c ../smoke.c)
target_link_libraries(c PRIVATE qb::ev)
EOF
if cmake -S consumer -B consumer/b -DCMAKE_PREFIX_PATH="$WORK/pfx-st" >con-st.log 2>&1 \
   && cmake --build consumer/b -j >>con-st.log 2>&1 && consumer/b/c >con-st-run.log 2>&1; then
  res findpackage-consumer-static PASS "$(head -1 con-st-run.log)"
else res findpackage-consumer-static FAIL "$(why inst-st.log con-st.log con-st-run.log)"; fi

# ---- cell: cmake install shared + consumer (links shared ev) --------------
cmake --install b-shared --prefix "$WORK/pfx-sh" >inst-sh.log 2>&1
if cmake -S consumer -B consumer/bsh -DCMAKE_PREFIX_PATH="$WORK/pfx-sh" >con-sh.log 2>&1 \
   && cmake --build consumer/bsh -j >>con-sh.log 2>&1; then
  if DYLD_LIBRARY_PATH="$WORK/pfx-sh/lib" LD_LIBRARY_PATH="$WORK/pfx-sh/lib" consumer/bsh/c >con-sh-run.log 2>&1; then
    res findpackage-consumer-shared PASS "$(head -1 con-sh-run.log)"
  else res findpackage-consumer-shared FAIL "run: $(tail -2 con-sh-run.log|tr '\n' ' ')"; fi
else res findpackage-consumer-shared FAIL "$(why inst-sh.log con-sh.log)"; fi

# ---- cell: autotools configure + make (libtool: static + shared) ----------
if have autoreconf; then
  # ./autogen.sh, not `autoreconf` directly: that is the entry point README and CONTRIBUTING
  # both document, and running the equivalent by hand meant the documented path was never
  # exercised. It was committed mode 644, so `./autogen.sh` answered "permission denied" for
  # anyone who followed the instructions, and every green run here went straight past it.
  if ./autogen.sh >auto-recon.log 2>&1 && ./configure --prefix="$WORK/pfx-auto" >auto-cfg.log 2>&1 && make -j >auto-make.log 2>&1; then
    LA=$(ls libqev.la 2>/dev/null); A=$(ls .libs/libqev.a 2>/dev/null)
    S=$(ls .libs/libqev.so* .libs/libqev*.dylib 2>/dev/null|head -1)   # .so on Linux, .dylib on macOS
    res autotools-configure-make PASS "la=$([ -n "$LA" ]&&echo y) a=$([ -n "$A" ]&&echo y) so=$(basename "${S:-none}")"
    # Compile against an INSTALLED autotools prefix rather than the build tree. The headers ship
    # at $(includedir)/qev/ now -- never loose at the include root -- so the build tree cannot
    # satisfy <qev/ev.h>, and testing the layout a packager actually gets is the better answer
    # anyway. `make install` also exercises the qevinclude_HEADERS rule itself.
    make install >auto-inst.log 2>&1
    APFX="$WORK/pfx-auto"
    if [ -n "$S" ] && $CC smoke.c -I"$APFX/include" -L"$APFX/lib" -lqev -o smoke_auto >auto-link.log 2>&1 \
       && DYLD_LIBRARY_PATH="$APFX/lib" LD_LIBRARY_PATH="$APFX/lib" ./smoke_auto >auto-run.log 2>&1; then
      res autotools-shared-run PASS "$(head -1 auto-run.log)"
    else res autotools-shared-run FAIL "$(why auto-link.log auto-run.log)"; fi
  else res autotools-configure-make FAIL "$(grep -iE 'error|no such|cannot' auto-recon.log auto-cfg.log auto-make.log 2>/dev/null|head -3|tr '\n' ' ')"; fi
else res autotools-configure-make SKIP "no autoreconf on host"; res autotools-shared-run SKIP "no autotools"; fi

# ---- cell: ASan/UBSan smoke ----------------------------------------------
# clang's -fsanitize=undefined enables -fsanitize=function for C, which flags
# libev's intentional callback function-pointer type-pun (the common-initial-
# sequence idiom central to the ev_* API). Exclude it on clang ONLY; gcc neither
# supports nor enables the function sanitizer for C. All other checks stay on.
# The flags go to C alone, as a consumer sanitizes a C library. The build still links the ev++.h
# suite, a C++ program, against this instrumented archive: it takes the C flags' sanitizer options
# itself (Huly QB-1071; clang++ has no runtime otherwise), and it runs here under them.
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -g"
case "$($CC --version 2>&1)" in *clang*) SAN="$SAN -fno-sanitize=function";; esac
if cmake -S . -B b-san -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="$SAN" >b-san-cfg.log 2>&1 \
   && cmake --build b-san -j >b-san.log 2>&1 \
   && SANLIB=$(ls b-san/libqev*.a 2>/dev/null | head -1) \
   && [ -n "$SANLIB" ] \
   && $CC $SAN smoke.c -Ib-san/include -Ib-san "$SANLIB" -lm -o smoke_san >san-link.log 2>&1; then
  LEAK=0; [ "$(uname -s)" = Linux ] && LEAK=1   # detect_leaks unsupported on macOS ASan
  if ASAN_OPTIONS=detect_leaks=$LEAK UBSAN_OPTIONS=halt_on_error=1 ./smoke_san >san-run.log 2>&1 \
     && ASAN_OPTIONS=detect_leaks=$LEAK UBSAN_OPTIONS=halt_on_error=1 ./b-san/qev-test-cxx >san-cxx.log 2>&1; then
    notrun_of suite asan-ubsan-smoke cxx san-cxx.log
    res asan-ubsan-smoke PASS "$(grep -m1 ticks san-run.log); $(grep '== cxx' san-cxx.log | tr -d '=' | sed 's/^ *//;s/ *$//')"
  else res asan-ubsan-smoke FAIL "sanitizer: $(grep -iE 'runtime error|ERROR|leak|FAIL' san-run.log san-cxx.log 2>/dev/null|head -1)"; fi
else res asan-ubsan-smoke FAIL "build/link: $(why b-san-cfg.log b-san.log san-link.log)"; fi

# ---- cell: per-backend smoke ---------------------------------------------
if $CC backend.c -Ib-static/include -Ib-static b-static/libqev.a -lm -o backendtest >be-link.log 2>&1; then
  detail=""; ok=1
  for be in 0x1:select 0x2:poll 0x4:epoll 0x8:kqueue 0x20:port 0x40:linuxaio 0x80:iouring; do
    code="${be%%:*}"; name="${be##*:}"
    out=$(./backendtest "$code" 2>&1); rc=$?
    case $rc in 0) detail="$detail $name=MATCH";; 2) detail="$detail $name=unsup"; notrun per-backend-smoke - "backend $name refused by this host";; *) detail="$detail $name=$out"; ok=0;; esac
  done
  [ "$ok" = 1 ] && res per-backend-smoke PASS "$detail" || res per-backend-smoke FAIL "$detail"
else res per-backend-smoke FAIL "link: $(why be-link.log)"; fi

# ---- cell: C++ ev++.h wrapper --------------------------------------------
if $CXX smoke.cpp -Ib-static/include -Ib-static b-static/libqev.a -lm -o smoke_cxx >cxx-link.log 2>&1 && ./smoke_cxx >cxx-run.log 2>&1; then
  res cxx-qevpp-drive PASS "$(tail -1 cxx-run.log)"
else res cxx-qevpp-drive FAIL "$(why cxx-link.log cxx-run.log)"; fi

# ---- cells: the whole wrapper, in both of its profiles --------------------
# The wrapper is templates, and a member nothing instantiates is never compiled: a direct call
# `w (revents)` that did not compile (QB-312), an `ev::embed::start (loop)` that moved the watcher
# to the loop it was meant to embed (QB-313) and a header that did not compile at all under
# EV_MULTIPLICITY=0 (QB-711) all lived for that reason. tests/test-cxx.cpp instantiates every
# callback form and drives it; it is built against the library, then in the single-loop
# embedding profile docs/ev.pod promises -- ev.c compiled in under EV_MULTIPLICITY=0 -- and must
# compile without a warning in both, since the thunks exist partly to silence one.
cxx_suite() { # <cell> <compile log> <binary>
  local W; W=$(grep -c 'warning:' "$2")
  if [ "$W" != 0 ]; then res "$1" FAIL "$W warnings: $(grep -m1 'warning:' "$2")"
  elif "./$3" >"$3.log" 2>&1; then notrun_of suite "$1" cxx "$3.log"; res "$1" PASS "$(grep '== cxx' "$3.log" | tr -d '=' | sed 's/^ *//;s/ *$//')"
  else res "$1" FAIL "$(grep -E 'FAIL|== cxx' "$3.log" | head -3 | tr '\n' ' ')"; fi
}
if $CXX -std=c++17 -Wall -Wextra tests/test-cxx.cpp -Ib-static/include b-static/libqev.a -lm -o cxx_suite_lib >cxx-suite-lib.log 2>&1; then
  cxx_suite cxx-wrapper-suite cxx-suite-lib.log cxx_suite_lib
else res cxx-wrapper-suite FAIL "compile: $(why cxx-suite-lib.log)"; fi
if $CC -std=gnu99 -c -DEV_STANDALONE=1 -DEV_MULTIPLICITY=0 -I. ev.c -o ev-single.o >cxx-single-ev.log 2>&1 \
   && $CXX -std=c++17 -Wall -Wextra -DQEV_TEST_EMBEDDED -DEV_MULTIPLICITY=0 -I. tests/test-cxx.cpp ev-single.o -lm -o cxx_suite_single >cxx-suite-single.log 2>&1; then
  cxx_suite cxx-single-loop-profile cxx-suite-single.log cxx_suite_single
else res cxx-single-loop-profile FAIL "compile: $(why cxx-single-ev.log cxx-suite-single.log)"; fi

# ---- cell: the opt-in profile (linux aio backend + libevent compatibility layer) ----
# Both are OFF by default, so no other cell ever compiled them, and neither had a test: the aio
# backend kept two of its arrays past teardown and past its fallback to epoll (QB-338), and
# event_del let a timeout made pending by event_active run after the removal (QB-712). This cell
# builds the profile, runs the loop suite over it -- on Linux the aio cases must run, not SKIP --
# and links and runs tests/test-event-compat.c against the layer. A failure says each program's
# exit status, the checks that failed and the loop's own fatal error line: a suite that aborts
# prints no FAIL line and no summary, and the cell's message was then empty (qb Huly QB-1283).
# test-event-compat that does not LINK is said as that, by the symbol the linker names: it was an
# exit status of 1 and nothing more, the linker's lines holding no "FAIL". And the
# loop suite's NOTE lines are counted, as the full-suites cell counts them.
if cmake -S . -B b-optin -DCMAKE_BUILD_TYPE=Release -DQB_EV_USE_LINUXAIO=ON -DQB_EV_LIBEVENT_COMPAT=ON >b-optin-cfg.log 2>&1 \
   && cmake --build b-optin -j >b-optin.log 2>&1; then
  W=$(grep -ci 'warning:' b-optin.log)
  ./b-optin/qev-test-loops >b-optin-loops.log 2>&1; OPT_RC=$?
  AIO_RAN=$(grep -c 'PASS  linux aio' b-optin-loops.log || true)
  ./b-optin/qev-test-wallclock >b-optin-wallclock.log 2>&1; WC_RC=$?
  notrun_of suite opt-in-profile loops b-optin-loops.log
  notrun_of suite opt-in-profile wallclock b-optin-wallclock.log
  OPT_NOTES=$(cat b-optin-loops.log b-optin-wallclock.log | grep -c '^  NOTE  ' || true)
  EVC_LINKED=1; EVC_RC=0
  if $CC tests/test-event-compat.c -Ib-optin/include b-optin/libqev.a -lm -o event_compat >event-compat-link.log 2>&1; then
    ./event_compat >event-compat-run.log 2>&1; EVC_RC=$?
  else EVC_LINKED=0; fi
  LOOPS_SUM="$(grep '== loops' b-optin-loops.log | tr -d '=' | sed 's/^ *//;s/ *$//')"
  WC_SUM="$(grep '== wallclock' b-optin-wallclock.log | tr -d '=' | sed 's/^ *//;s/ *$//')"
  detail="${LOOPS_SUM:-loops: no summary line}, ${WC_SUM:-wallclock: no summary line}, notes=$OPT_NOTES, aio cases passed=$AIO_RAN; $(grep '== event-compat' event-compat-run.log 2>/dev/null | tr -d '=' | sed 's/^ *//;s/ *$//')"
  if [ "$W" != 0 ]; then res opt-in-profile FAIL "$W warnings: $(grep -i -m2 'warning:' b-optin.log | tr '\n' ' ')"
  elif [ "$EVC_LINKED" = 0 ]; then res opt-in-profile FAIL "test-event-compat did not link (test-loops exit=$OPT_RC, ${LOOPS_SUM:-loops: no summary line}): $(why event-compat-link.log)"
  elif [ "$OPT_RC" -ne 0 ] || [ "$WC_RC" -ne 0 ] || [ "$EVC_RC" -ne 0 ]; then res opt-in-profile FAIL "test-loops exit=$OPT_RC, wallclock exit=$WC_RC, event-compat exit=$EVC_RC; $detail $(grep -h -E 'FAIL|^\(libev\) ' b-optin-loops.log b-optin-wallclock.log event-compat-run.log event-compat-link.log 2>/dev/null | head -8 | tr '\n' ' ')"
  elif [ "$(uname -s)" = Linux ] && [ "$AIO_RAN" -lt 2 ]; then res opt-in-profile FAIL "the linux aio cases did not run: $detail"
  else res opt-in-profile PASS "$detail"; fi
else res opt-in-profile FAIL "build error: $(why b-optin-cfg.log b-optin.log)"; fi

# ---- cell: the Linux internals test without <linux/aio_abi.h> --------------
# ev.c turns linux aio off without the header, and test-linux-internals then compiles its aio checks out: they read
# the loop's aio state, which exists only with the backend (qb Huly QB-1283 -- unguarded, they stopped
# the default build of such a host). Every runner has the header, so the cell plays a host without it:
# check_include_file keeps the cache entry it is given (HAVE_LINUX_AIO_ABI_H 0, read back from the generated
# ev_config.h), and a <linux/aio_abi.h> that is an #error comes before the system's on the include path
# (CMAKE_C_STANDARD_INCLUDE_DIRECTORIES, which CMake quotes) -- whatever still includes it stops the build. The test
# target carries -Wall -Wextra (CMakeLists) and may raise no warning of its own here; its aio checks must say once
# that they are compiled out.
if [ "$(uname -s)" = Linux ] && [ -n "$PROBE_WRONG" ]; then
  res no-aio-header-internals FAIL "$PROBE_WRONG"
elif [ "$(uname -s)" = Linux ] && [ "$HOST_TIMERFD" != 1 ]; then
  res no-aio-header-internals SKIP "no <sys/timerfd.h> on this host: CMake builds no linux-internals here"
elif [ "$(uname -s)" = Linux ]; then
  mkdir -p shadow-aio/linux
  printf '#error "<linux/aio_abi.h> is absent on the host this cell plays"\n' > shadow-aio/linux/aio_abi.h
  if cmake -S . -B b-noaio -DCMAKE_BUILD_TYPE=Release -DHAVE_LINUX_AIO_ABI_H=0 "-DCMAKE_C_STANDARD_INCLUDE_DIRECTORIES=$PWD/shadow-aio" >b-noaio-cfg.log 2>&1 \
     && cmake --build b-noaio -j --target qev-test-linux-internals >b-noaio.log 2>&1; then
    W=$(grep 'warning:' b-noaio.log | grep -c 'tests/test-linux-internals.c')
    ./b-noaio/qev-test-linux-internals >b-noaio-run.log 2>&1; NA_RC=$?
    notrun_of suite no-aio-header-internals linux-internals b-noaio-run.log
    detail="$(grep '== linux-internals' b-noaio-run.log | tr -d '=' | sed 's/^ *//;s/ *$//')"
    if ! grep -q '^#define HAVE_LINUX_AIO_ABI_H 0$' b-noaio/include/qev/ev_config.h; then res no-aio-header-internals FAIL "the cache entry did not reach ev_config.h: $(grep HAVE_LINUX_AIO_ABI_H b-noaio/include/qev/ev_config.h)"
    elif [ "$W" != 0 ]; then res no-aio-header-internals FAIL "$W warnings in the test file: $(grep 'warning:' b-noaio.log | grep -m2 'tests/test-linux-internals.c' | tr '\n' ' ')"
    elif [ "$NA_RC" -ne 0 ]; then res no-aio-header-internals FAIL "exit=$NA_RC ${detail:-linux-internals: no summary line} $(grep -m2 -E 'FAIL|^\(libev\) ' b-noaio-run.log | tr '\n' ' ')"
    elif [ "$(grep -c 'SKIP  linux aio: its own epoll fd, its two wake orders and its EINVAL fallback (not compiled in' b-noaio-run.log)" != 1 ]; then res no-aio-header-internals FAIL "linux aio not said compiled out, or said more than once: $detail"
    else res no-aio-header-internals PASS "$detail"; fi
  else res no-aio-header-internals FAIL "build error: $(why b-noaio-cfg.log b-noaio.log)"; fi
fi

# ---- cell: shared-prefix install ------------------------------------------
# qb embeds this loop and installs it too, so both products can land in one prefix. They must not
# share a single path, and the reason is not tidiness: qb compiles the REDUCED watcher profile and
# the standalone compiles all fourteen, so `ev_config.h` differs and with it the layout of
# `struct ev_loop` (1224 bytes against 1520). Same-named files with different content is exactly
# the collision this fork exists to close. Measured here rather than trusted:
#   qb           -> lib/libqb-ev.a  + include/qb/ev/
#   standalone   -> lib/libqev.a    + include/qev/  + lib/cmake/qev/ + lib/pkgconfig/qev.pc
PFXQ="$WORK/pfx-shared"
# stand in for a qb install: the same two paths qb would write
mkdir -p "$PFXQ/include/qb/ev" "$PFXQ/lib"
printf 'qb archive sentinel\n' > "$PFXQ/lib/libqb-ev.a"
printf 'qb header sentinel\n' > "$PFXQ/include/qb/ev/ev.h"
cp "$PFXQ/lib/libqb-ev.a" "$WORK/qb-ev-sentinel.a"
cp "$PFXQ/include/qb/ev/ev.h" "$WORK/qb-ev-sentinel.h"
cmake --install b-static --prefix "$PFXQ" >shared-inst.log 2>&1
CLASH=""
for p in lib/libqev.a include/qev/ev.h include/qev/ev_config.h; do
  [ -s "$PFXQ/$p" ] || CLASH="$CLASH $p(missing-or-emptied)"
done
cmp -s "$PFXQ/lib/libqb-ev.a" "$WORK/qb-ev-sentinel.a" || CLASH="$CLASH libqb-ev.a(overwritten-by-standalone)"
cmp -s "$PFXQ/include/qb/ev/ev.h" "$WORK/qb-ev-sentinel.h" || CLASH="$CLASH qb/ev/ev.h(overwritten-by-standalone)"
if [ ! -f b-static/libqev.a ]; then
  res shared-prefix-install FAIL "no static archive to install: the cmake-static build made none (b-static/libqev.a)"
elif [ -z "$CLASH" ]; then
  res shared-prefix-install PASS "libqev.a + include/qev/ coexist with qb's libqb-ev.a + include/qb/ev/"
else res shared-prefix-install FAIL "path(s) collide:$CLASH"; fi

# ---- cell: exported-symbol census -----------------------------------------
# The invariant, and it needs an ARCHIVE so it cannot live in a source-level guard.
#   * ev_*      EXPECTED. The fork keeps libev's own API names so a migrating consumer's sources
#               compile unchanged; only the header PATH and the artefact name are ours.
#   * qev_*     FORBIDDEN. That spelling was tried and abandoned; source says ev, artefact says qev,
#               and one file carrying both is how this tree lost three days.
#   * event_*   FORBIDDEN unless QB_EV_LIBEVENT_COMPAT is ON. Those 24 unprefixed names collide with
#               a real libevent, which is far more widely deployed than libev, and the two declare
#               the same names over incompatible struct layouts.
# Every defined kind counts: text (T), data (D), other sections (S) AND bss (B). ev_default_loop_ptr,
# the one exported variable, is zero-initialised and lives in .bss, so a [TDS] filter missed it and
# printed one ev_* less than the archive exports -- and than Symbols.ev lists (Huly QB-1071).
if [ ! -f b-static/libqev.a ]; then
  res symbol-census FAIL "no static archive: the cmake-static build made none (b-static/libqev.a)"
elif command -v nm >/dev/null 2>&1; then
  SYMS=$(nm -g b-static/libqev.a 2>/dev/null | grep -E ' [TDSB] ' | awk '{print $3}' | sed 's/^_//' | sort -u)
  NFN=$(nm -g b-static/libqev.a 2>/dev/null | grep -E ' T ' | awk '{print $3}' | sed 's/^_//' | sort -u | grep -c '^ev_' || true)
  NEV=$(printf '%s\n' "$SYMS" | grep -c '^ev_' || true)
  NQEV=$(printf '%s\n' "$SYMS" | grep -c '^qev_' || true)
  NEVT=$(printf '%s\n' "$SYMS" | grep -c '^event' || true)
  OTHER=$(printf '%s\n' "$SYMS" | grep -vE '^ev_|^event|^$' || true)
  NO=$(printf '%s' "$OTHER" | grep -c . || true)
  if   [ "$NEV" -lt 40 ]; then res symbol-census FAIL "only $NEV ev_* symbols — the archive is not what it should be"
  elif [ "$NQEV" -ne 0 ]; then res symbol-census FAIL "$NQEV qev_* symbol(s) — the abandoned spelling is back"
  elif [ "$NEVT" -ne 0 ]; then res symbol-census FAIL "$NEVT unprefixed event_* — the libevent shim must stay OFF"
  elif [ "$NO"  -ne 0 ]; then res symbol-census FAIL "$NO symbol(s) outside ev_*: $(printf '%s' "$OTHER" | tr '\n' ' ' | cut -c1-120)"
  else res symbol-census PASS "$NEV ev_* ($NFN functions, $((NEV - NFN)) data), 0 qev_*, 0 unprefixed event_*"
  fi
else res symbol-census SKIP "no nm on this host"; fi

# ---- cell: the reduced watcher profile, which qb builds --------------------
# CONTRIBUTING tells a contributor touching anything gated on EV_*_ENABLE to "test both:
# -DQB_EV_WATCHERS_FULL=ON and =OFF". =OFF did not compile: the watcher suite used idle,
# prepare, check, async, fork, child and embed unconditionally, so the profile qb actually
# ships could not build its own tests, and the documented verification step was impossible
# to carry out. Nothing measured it because nothing here had ever configured that way.
if cmake -S . -B b-reduced -DCMAKE_BUILD_TYPE=Release -DQB_EV_WATCHERS_FULL=OFF >b-red-cfg.log 2>&1 \
   && cmake --build b-reduced -j >b-red.log 2>&1; then
  W=$(grep -ci 'warning:' b-red.log)
  if [ "$W" != 0 ]; then res reduced-profile FAIL "$W warnings: $(grep -i -m2 'warning:' b-red.log | tr '\n' ' ')"
  else
    ./b-reduced/qev-test-watchers >b-reduced-watchers.log 2>&1
    RED_RC=$?
    notrun_of suite reduced-profile watchers b-reduced-watchers.log
    RED=$(grep '== watchers' b-reduced-watchers.log || true)
    # The reduced profile skips five watcher families by design. Require the
    # eight runnable cases, no failures, and no unexpected extra skips.
    if [ "$RED_RC" -eq 0 ] && printf '%s\n' "$RED" | grep -Eq '^== watchers: ([89]|[1-9][0-9]+) run, 0 failed, [0-5] skipped ==$'; then
      res reduced-profile PASS "$(echo "$RED" | tr -d '=' | sed 's/^ *//;s/ *$//')"
    else
      res reduced-profile FAIL "exit=$RED_RC ${RED:-no summary line} $(grep -m4 -E '^  FAIL  |^\(libev\) ' b-reduced-watchers.log | tr '\n' ' ')"
    fi
  fi
else res reduced-profile FAIL "build error: $(why b-red-cfg.log b-red.log)"; fi

# ---- cell: ev_wrap.h is reproducible from ev_vars.h -----------------------
# update_ev_wrap regenerates 129 accessor macros, and nothing had ever asked it to reproduce
# the file it maintains. It could not: its symbol regex was anchored at column 0, which the
# clang preprocessor does not oblige, so it collected ONE symbol -- a run of the script would
# have gutted a core header and the build would then have failed a long way from the cause.
# It is the kind of script that gets run once a year, which is exactly why a machine has to
# check it rather than a reader. Safe here because every cell already runs against $WORK, a
# copy of the tree, so regenerating never touches the checkout.
if have perl; then
  cp ev_wrap.h "$WORK/ev_wrap.committed"
  if sh ./update_ev_wrap >"$WORK/genwrap.log" 2>&1; then
    if diff -q "$WORK/ev_wrap.committed" ev_wrap.h >/dev/null 2>&1; then
      res ev-wrap-reproducible PASS "$(grep -c '^#define .* ((loop)' ev_wrap.h) accessors, byte-identical"
    else
      res ev-wrap-reproducible FAIL "regenerating changes ev_wrap.h ($(diff "$WORK/ev_wrap.committed" ev_wrap.h | grep -c '^[<>]') lines) - one of the two is wrong"
    fi
  else
    res ev-wrap-reproducible FAIL "update_ev_wrap failed: $(tail -1 "$WORK/genwrap.log")"
  fi
  cp "$WORK/ev_wrap.committed" ev_wrap.h
  mkdir -p "$WORK/fake-cc"
  cat > "$WORK/fake-cc/cc" <<'EOF'
#!/bin/sh
printf 'partial_name_1 partial_name_2\n'
exit 1
EOF
  chmod +x "$WORK/fake-cc/cc"
  if PATH="$WORK/fake-cc:$PATH" sh ./update_ev_wrap >"$WORK/genwrap-fail.log" 2>&1; then
    res ev-wrap-preprocessor-failure FAIL "generator accepted a failed preprocessor"
  elif cmp -s "$WORK/ev_wrap.committed" ev_wrap.h; then
    res ev-wrap-preprocessor-failure PASS "failed preprocessor left ev_wrap.h unchanged"
  else
    res ev-wrap-preprocessor-failure FAIL "failed preprocessor replaced ev_wrap.h"
  fi
else res ev-wrap-reproducible SKIP "no perl"; fi

# ---- cell: what the row did not run, against the row's list ---------------
# Each NOTRUN line above is a case, a backend or a cell this run did not run. A CI row names itself (QEV_ROW) and
# holds an exact list of what it is known not to run (.github/ci/skips/<row>.txt): the cell fails on a line not on
# the list and on a listed line that did not happen. A run that names no row prints them and applies no list.
touch notrun.log
NOTRUN_N=$(grep -c '^NOTRUN|' notrun.log || true)
echo "== NOT RUN: $NOTRUN_N line(s) (NOTRUN|cell|suite|what), each printed above =="
if [ -n "${QEV_ROW:-}" ]; then
  SL=$(bash scripts/skip-list.sh compare "$QEV_ROW" notrun.log)
  SL_DETAIL=${SL#RESULT|skip-list|*|}
  case "$SL" in RESULT\|skip-list\|PASS\|*) res skip-list PASS "$SL_DETAIL";; *) res skip-list FAIL "$SL_DETAIL";; esac
else
  printf 'RESULT|skip-list|SKIP|no row named (QEV_ROW unset): %s not-run line(s) printed above, no list applied\n' "$NOTRUN_N"
  SKIP=$((SKIP+1))
fi

echo "== SUMMARY mode=$MODE: PASS=$PASS FAIL=$FAIL SKIP=$SKIP =="
if [ "${STRICT:-0}" = 1 ] && [ "$FAIL" -gt 0 ]; then exit 1; fi
exit 0
