#!/usr/bin/env bash
# What a CI row did not run, named, and held against the row's list.
#
# Every qev suite prints a case it could not run as a line `  SKIP  <name> (<reason>)` and still exits 0, and CTest
# counts no such case as skipped: a row that stopped running a case -- an image that no longer grants io_uring, a
# pseudo-terminal, a linux aio context -- stays green unless something reads those lines. This script reads them.
#
#   skip-list.sh ctest <cell> <LastTest.log>...  every suite's summary line (SUITE|...) and every SKIP line
#                                                (NOTRUN|<cell>|<suite>|<name> (<reason>)) of CTest's own record of
#                                                each test's output, the suite named by CTest's "Testing:" line
#                                                (a record that holds no test is a NOTRUN line of its own:
#                                                CTest rewrites its record on every invocation, `-N` included)
#   skip-list.sh suite <cell> <suite> <log>      the same for one suite's output, run without CTest
#   skip-list.sh compare <row> <file>...         the NOTRUN lines of the files against .github/ci/skips/<row>.txt,
#                                                exactly and both ways: a line not on the list fails, and so does a
#                                                listed line that did not happen; prints one RESULT line, exit 1 on
#                                                a difference or a missing list
#
# A list holds one `<cell>|<suite>|<name> (<reason>)` a line (`#` comments and blank lines ignored), the case's name and
# its reason both compared, never a count. A backend the host refused is `per-backend-smoke|-|backend <name> refused by
# this host`, a cell that reported SKIP `<cell>|-|cell skipped: <its reason>`.
set -u
export LC_ALL=C
here=$(cd "$(dirname "$0")/.." && pwd)

case "${1:-}" in
  ctest)
    cell=$2; shift 2
    for log in "$@"; do
      [ -f "$log" ] || { printf 'NOTRUN|%s|-|no CTest record at %s\n' "$cell" "$log"; continue; }
      awk -v cell="$cell" '
        /^[0-9]+\/[0-9]+ Testing: / { suite = $3; ++tests }
        /^== [A-Za-z0-9_-]+: / { printf "SUITE|%s|%s|%s\n", cell, suite, $0 }
        /^  SKIP  / { line = $0; sub(/^  SKIP  /, "", line); sub(/\r$/, "", line); printf "NOTRUN|%s|%s|%s\n", cell, suite, line }
        END { if (!tests) printf "NOTRUN|%s|-|no test in the CTest record at %s\n", cell, FILENAME }
      ' "$log"
    done ;;
  suite)
    cell=$2; suite=$3; log=$4
    [ -f "$log" ] || { printf 'NOTRUN|%s|%s|no output at %s\n' "$cell" "$suite" "$log"; exit 0; }
    awk -v cell="$cell" -v suite="$suite" '
      /^== [A-Za-z0-9_-]+: / { printf "SUITE|%s|%s|%s\n", cell, suite, $0 }
      /^  SKIP  / { line = $0; sub(/^  SKIP  /, "", line); sub(/\r$/, "", line); printf "NOTRUN|%s|%s|%s\n", cell, suite, line }
    ' "$log" ;;
  compare)
    row=$2; shift 2
    list="$here/.github/ci/skips/$row.txt"
    seen=$(cat "$@" 2>/dev/null | grep '^NOTRUN|' | sed 's/^NOTRUN|//' | sort)
    n=$(printf '%s' "$seen" | grep -c . || true)
    if [ ! -f "$list" ]; then
      printf 'RESULT|skip-list|FAIL|row %s has no list at .github/ci/skips/%s.txt (%s not-run line(s) seen)\n' "$row" "$row" "$n"
      exit 1
    fi
    want=$(grep -v '^[[:space:]]*#' "$list" | grep -v '^[[:space:]]*$' | sed 's/\r$//' | sort)
    extra=$(comm -23 <(printf '%s\n' "$seen" | grep .) <(printf '%s\n' "$want" | grep .))
    gone=$(comm -13 <(printf '%s\n' "$seen" | grep .) <(printf '%s\n' "$want" | grep .))
    if [ -z "$extra" ] && [ -z "$gone" ]; then
      printf 'RESULT|skip-list|PASS|row %s: %s not-run line(s), each on its list, none of the list missing\n' "$row" "$n"
      exit 0
    fi
    printf 'RESULT|skip-list|FAIL|row %s:' "$row"
    [ -n "$extra" ] && printf ' not on the list: %s;' "$(printf '%s\n' "$extra" | sed 's/$/ ;;/' | tr '\n' ' ')"
    [ -n "$gone" ] && printf ' on the list, did not happen: %s' "$(printf '%s\n' "$gone" | sed 's/$/ ;;/' | tr '\n' ' ')"
    printf '\n'
    exit 1 ;;
  *)
    sed -n '2,25p' "$0"; exit 2 ;;
esac
