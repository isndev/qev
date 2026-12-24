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
#                                                CTest rewrites its record on every invocation, `-N` included;
#                                                so is a call that names no record, which exits 2)
#   skip-list.sh suite <cell> <suite> <log>      the same for one suite's output, run without CTest
#   skip-list.sh compare <row> <file>...         the NOTRUN lines of the files against .github/ci/skips/<row>.txt,
#                                                exactly and both ways: a line not on the list fails, and so does a
#                                                listed line that did not happen; prints one RESULT line, exit 1 on
#                                                a difference, a MISCOUNT line, a file it cannot read, no suite
#                                                read at all, a missing list, no row named, or a tool that is not
#                                                there or stopped
#   skip-list.sh self-test                       this script's own cases, each rule below planted and required; its
#                                                last line counts the cases run and those this host cannot run, and
#                                                fewer cases run than the script holds is a failure
#
# A list holds one `<cell>|<suite>|<name> (<reason>)` a line, the case's name and its reason both compared, never a
# count. `#` comments and blank lines are ignored, and what an editor leaves unseen: a byte-order mark, and the blanks at
# a line's end, which are dropped from the lines read too. A backend the host refused is
# `per-backend-smoke|-|backend <name> refused by this host`, a cell that reported SKIP
# `<cell>|-|cell skipped: <its reason>`.
#
# The lines read are held against the suite's own count. A suite ends its output with one summary line,
# `== <suite>: N run, N failed, N skipped ==` (a suite that cannot skip prints no third number: none skipped), and the
# SKIP lines read above that line are as many as it says, or the suite's record gives a line
# `MISCOUNT|<cell>|<suite>|<both numbers>`: a SKIP line written in another form (one blank, a tab, a prefix) is not
# read as one, and an output cut before its summary holds no count to trust -- a record with no summary line, or with
# SKIP lines behind its last one, is a MISCOUNT too, and so is a summary of 0 run and none skipped: a suite that did
# nothing and says nothing. CTest numbers its tests (`3/14 Testing: loops`), so a record that holds fewer of them than
# its own number says lost a suite whole and is a MISCOUNT as well: the record read is one of every test, not of a
# selection (`ctest -R`). `compare` fails on every MISCOUNT line whatever the list holds (a list names what did not run,
# never a disagreement), on a file named that is missing or cannot be read (what it held was not compared), and when the
# files hold no summary line at all (no suite was read). Before it compares, `compare` feeds the reader two outputs of
# its own, one whose count agrees and one whose count does not, and the comparison two lines and a list of two, one of
# them common, and fails if any is answered otherwise: neither a reader that stopped counting nor a host without awk,
# comm, grep, sed or sort answers PASS.
#
# A line's CR is dropped wherever it is read (the Windows suites write CR LF: CTest's "Testing:" line, the SKIP lines,
# the summary). CTest's record held a passed test's output whole, whatever `--test-output-size-passed` and
# `--test-output-truncation` said: read on CTest 3.28.3 and 4.5.1 with 400 kB of output before a SKIP line (the limit
# was seen to cut the file `--output-junit` writes, not Testing/Temporary/LastTest.log). A record cut all the same
# does not pass: its summary gone, or its SKIP lines fewer than its summary says, it is a MISCOUNT. Under
# `ctest -T Test` the record is LastTest_<tag>.log, and LastTest.log is the one of an earlier run.
set -uo pipefail
export LC_ALL=C
bom=$'\xef\xbb\xbf'
here=$(cd "$(dirname "$0")/.." && pwd)

# The reader of both modes: stdin or the files named, `mode` ctest (the records of CTest's log, one a test) or suite
# (one output, one record).
reader() {
  awk -v cell="$1" -v suite="$2" -v mode="$3" '
    function miscount(words) { printf "MISCOUNT|%s|%s|%s\n", cell, suite, words }
    function close_record() {
      if (!inside) {
        if (seen) miscount(seen " SKIP line(s) read outside every test of the record")
      } else if (!summaries) {
        miscount("no summary line in its output, " seen " SKIP line(s) read: the output is not the suite whole")
      } else if (seen) {
        miscount(seen " SKIP line(s) read behind its last summary line, which counts none of them")
      }
      seen = 0; summaries = 0
    }
    BEGIN { inside = (mode == "suite"); seen = 0; summaries = 0; tests = 0; of = 0 }
    { sub(/\r$/, "") }
    mode == "ctest" && /^[0-9]+\/[0-9]+ Testing: / {
      close_record(); suite = $3; inside = 1
      split($1, number, "/")
      if (!(number[1] in had)) { had[number[1]]; ++tests }
      if (number[2] + 0 > of) of = number[2] + 0
      next
    }
    /^== [A-Za-z0-9_-]+: / { printf "SUITE|%s|%s|%s\n", cell, suite, $0 }
    /^== [A-Za-z0-9_-]+: [0-9]+ run, [0-9]+ failed(, [0-9]+ skipped)? ==$/ {
      said = 0
      if (match($0, /, [0-9]+ skipped ==$/)) said = substr($0, RSTART + 2) + 0
      if (said != seen) miscount("its summary says " said " skipped, " seen " SKIP line(s) read above it")
      else if (!said && $3 == 0) miscount("its summary says 0 run and none skipped: the suite did nothing")
      ++summaries; seen = 0
    }
    /^  SKIP  / { line = $0; sub(/^  SKIP  /, "", line); printf "NOTRUN|%s|%s|%s\n", cell, suite, line; ++seen }
    END {
      close_record()
      if (mode == "ctest" && !tests) printf "NOTRUN|%s|-|no test in the CTest record at %s\n", cell, FILENAME
      suite = "-"
      if (tests < of) miscount("the CTest record numbers its tests to " of ", " tests " of them read")
    }
  ' "${@:4}"
}

# The comparison, a step a function. Each one's status is read: a tool that is not there, or that stops, is no answer.
lines() { [ -z "$1" ] || printf '%s\n' "$1"; }                          # <text>: its lines, none of an empty one
of_kind() { sed -n -e 's/[[:space:]]*$//' -e "s/^$1|//p" | sort; }      # <kind>, stdin: its lines, without the word
listed() {                                                             # stdin, a list: the lines it is compared by
  sed -e "1s/^$bom//" -e 's/[[:space:]]*$//' -e '/^[[:space:]]*#/d' -e '/^$/d' | sort
}
alone() { comm "$1" <(lines "$2") <(lines "$3"); }                     # -23 or -13, <lines>, <lines>: one side's own
counted() { grep -cE -- "$1" || [ "$?" -eq 1 ]; }                      # <pattern>, stdin: how many lines, 0 no failure

# The reader and the comparison, live: an output whose count agrees gives no MISCOUNT line, one whose count does not
# gives one that names both numbers, and of two lines and a list of two, one is common and each side has one alone.
# Prints what is wrong, nothing when each is answered as it must.
live() {
  local agrees differs here_lines there
  here_lines=$(printf 'NOTRUN|c|s|b (why)\nSUITE|c|s|x\nNOTRUN|c|s|a (why)\n' | of_kind NOTRUN)
  there=$(printf 'c|s|z (why)\n# x\nc|s|b (why)\n' | listed)
  [ "$(alone -23 "$here_lines" "$there")/$(alone -13 "$here_lines" "$there")/$(lines "$here_lines" | counted .)" = \
    'c|s|a (why)/c|s|z (why)/2' ] ||
    printf 'a line that is on no list, and a listed one that did not happen, were not told from one that is on both '
  agrees=$(printf '  SKIP  a (why)\r\n  PASS  b\n== s: 1 run, 0 failed, 1 skipped ==\r\n' | reader c s suite)
  differs=$(printf '  SKIP  a (why)\n SKIP  b (why)\n== s: 1 run, 0 failed, 2 skipped ==\n' | reader c s suite)
  [ "$agrees" = "$(printf 'NOTRUN|c|s|a (why)\nSUITE|c|s|== s: 1 run, 0 failed, 1 skipped ==')" ] ||
    printf 'an output whose count agrees was read as: %s' "$(printf '%s' "$agrees" | tr '\n' ' ')"
  case "$differs" in
    *'MISCOUNT|c|s|its summary says 2 skipped, 1 SKIP line(s) read above it'*) ;;
    *) printf 'an output whose summary says 2 skipped with 1 SKIP line gave no MISCOUNT line: %s' \
      "$(printf '%s' "$differs" | tr '\n' ' ')" ;;
  esac
}

usage() { awk 'NR > 1 && !/^#/ { exit } NR > 1' "$0"; exit 2; } # the head above

case "${1:-}" in
  ctest)
    [ "$#" -ge 2 ] || usage
    cell=$2; shift 2
    [ "$#" -gt 0 ] || { printf 'NOTRUN|%s|-|no CTest record named\n' "$cell"; exit 2; }
    for log in "$@"; do
      [ -f "$log" ] || { printf 'NOTRUN|%s|-|no CTest record at %s\n' "$cell" "$log"; continue; }
      reader "$cell" "" ctest "$log"
    done ;;
  suite)
    [ "$#" -eq 4 ] || usage
    cell=$2; suite=$3; log=$4
    [ -f "$log" ] || { printf 'NOTRUN|%s|%s|no output at %s\n' "$cell" "$suite" "$log"; exit 0; }
    reader "$cell" "$suite" suite "$log" ;;
  compare)
    row=${2:-}
    fail() { printf 'RESULT|skip-list|FAIL|%s\n' "$1"; exit 1; }
    stopped() { fail "row $row: a tool of this script is not there, or stopped (awk, comm, grep, sed or sort): nothing was compared"; }
    [ -n "$row" ] || fail "no row named: compare <row> <file>..."
    shift 2
    list="$here/.github/ci/skips/$row.txt"
    unread=""; text=""
    [ "$#" -gt 0 ] || unread=" no file named ;;"
    for file in "$@"; do
      if [ -f "$file" ] && part=$(cat -- "$file" 2> /dev/null); then text="$text$part"$'\n'; else unread="$unread $file ;;"; fi
    done
    dead=$(live 2> /dev/null)
    [ -z "$dead" ] || fail "row $row: this script no longer reads a suite as it says, or compares as it says -- $dead"
    seen=$(lines "$text" | of_kind NOTRUN) || stopped
    n=$(lines "$seen" | counted .) || stopped
    [ -f "$list" ] || fail "row $row has no list at .github/ci/skips/$row.txt ($n not-run line(s) seen)"
    [ -z "$unread" ] || fail "row $row: missing, or cannot be read:$unread what it held was not compared"
    want=$(listed < "$list") || stopped
    extra=$(alone -23 "$seen" "$want") || stopped
    gone=$(alone -13 "$seen" "$want") || stopped
    miscounts=$(lines "$text" | of_kind MISCOUNT) || stopped
    suites=$(lines "$text" |
      counted '^SUITE\|[^|]*\|[^|]*\|== [A-Za-z0-9_-]+: [0-9]+ run, [0-9]+ failed(, [0-9]+ skipped)? ==$') || stopped
    if [ -z "$extra" ] && [ -z "$gone" ] && [ -z "$miscounts" ] && [ "$suites" -gt 0 ]; then
      printf 'RESULT|skip-list|PASS|row %s: %s not-run line(s), each on its list, none of the list missing; %s summary line(s), each counting the SKIP lines read\n' "$row" "$n" "$suites"
      exit 0
    fi
    printf 'RESULT|skip-list|FAIL|row %s:' "$row"
    [ -n "$extra" ] && printf ' not on the list: %s;' "$(printf '%s\n' "$extra" | sed 's/$/ ;;/' | tr '\n' ' ')"
    [ -n "$gone" ] && printf ' on the list, did not happen: %s' "$(printf '%s\n' "$gone" | sed 's/$/ ;;/' | tr '\n' ' ')"
    more=${gone:+;}
    [ -n "$miscounts" ] && printf '%s the SKIP lines read are not the number the suite says: %s' "$more" "$(printf '%s\n' "$miscounts" | sed 's/$/ ;;/' | tr '\n' ' ')"
    more=${gone:+;}${miscounts:+;}
    [ "$suites" -gt 0 ] || printf '%s no summary line of any suite in what was read: no suite was read' "${more:0:1}"
    printf '\n'
    exit 1 ;;
  self-test)
    # Each case plants one input in a scratch copy of this script's tree and requires the answer, word for word where a
    # line is the answer: a rule taken out of the script above turns a case of its own MISSED.
    work=$(mktemp -d) || exit 2
    trap 'rm -rf "$work"' EXIT
    mkdir -p "$work/scripts" "$work/.github/ci/skips" || exit 2
    cp "$0" "$work/scripts/skip-list.sh" || exit 2
    run() { bash "$work/scripts/skip-list.sh" "$@"; }
    cases=0; missed=0; unrun=0
    # The cases below, less the four a host may be without: one for a user who reads every file, three for an awk that
    # takes a CR off itself. A self-test that lost its cases, or stopped before them, answers no PASS.
    floor=72
    is() { # <what> <got> <wanted>
      cases=$((cases + 1))
      [ "$2" = "$3" ] && return 0
      missed=$((missed + 1)); printf 'MISSED  %s\n  got:    %s\n  wanted: %s\n' "$1" "$(printf '%s' "$2" | tr '\n' '~')" "$(printf '%s' "$3" | tr '\n' '~')"
    }
    holds() { # <what> <got> <a part it must hold>
      cases=$((cases + 1))
      case "$2" in *"$3"*) return 0 ;; esac
      missed=$((missed + 1)); printf 'MISSED  %s\n  got:    %s\n  wanted, within it: %s\n' "$1" "$(printf '%s' "$2" | tr '\n' '~')" "$3"
    }
    one='NOTRUN|c1|watchers|b (why)
SUITE|c1|watchers|== watchers: 1 run, 0 failed, 1 skipped =='

    # ---- a suite's output
    printf '  PASS  a\n  SKIP  b (why)\n\n== watchers: 1 run, 0 failed, 1 skipped ==\n' > "$work/s1.log"
    is "a suite: its SKIP line and its summary, the count agreeing" "$(run suite c1 watchers "$work/s1.log")" "$one"
    printf '  PASS  a\r\n  SKIP  b (why)\r\n\r\n== watchers: 1 run, 0 failed, 1 skipped ==\r\n' > "$work/s1-crlf.log"
    is "the same written CR LF reads as its LF twin" "$(run suite c1 watchers "$work/s1-crlf.log")" "$one"
    printf '  SKIP  b (why)\n SKIP  one-space (why)\n\tSKIP  tab (why)\n[stderr]   SKIP  prefixed (why)\n  SKIP b2 (one space after)\n\n== watchers: 1 run, 0 failed, 5 skipped ==\n' > "$work/s4.log"
    holds "five skipped by the summary, one SKIP line in the form read: both numbers named" \
      "$(run suite c1 watchers "$work/s4.log")" 'MISCOUNT|c1|watchers|its summary says 5 skipped, 1 SKIP line(s) read above it'
    printf '  SKIP  a (why)\n  SKIP  b (why)\n== watchers: 3 run, 0 failed, 1 skipped ==\n' > "$work/more.log"
    holds "more SKIP lines read than the summary says" "$(run suite c1 watchers "$work/more.log")" \
      'MISCOUNT|c1|watchers|its summary says 1 skipped, 2 SKIP line(s) read above it'
    printf '  SKIP  timer (why)\n' > "$work/cut.log"
    is "an output with no summary line: no count to hold its SKIP line against" "$(run suite c1 watchers "$work/cut.log")" \
      'NOTRUN|c1|watchers|timer (why)
MISCOUNT|c1|watchers|no summary line in its output, 1 SKIP line(s) read: the output is not the suite whole'
    printf '  PASS  a\n' > "$work/cut0.log"
    holds "an output with no summary line and no SKIP line is no whole output either" \
      "$(run suite c1 watchers "$work/cut0.log")" 'MISCOUNT|c1|watchers|no summary line in its output, 0 SKIP line(s) read'
    { for n in 1 2 3 4 5 6 7 8 9 10 11 12; do printf '  SKIP  c%s (why)\n' "$n"; done
      printf '== watchers: 0 run, 0 failed, 12 skipped ==\n'; } > "$work/twelve.log"
    is "a count of two digits is read whole: twelve said, twelve read" \
      "$(run suite c1 watchers "$work/twelve.log" | grep -c -e '^NOTRUN|' -e '^MISCOUNT|')" 12
    printf '== watchers: 2 run, 0 failed, 0 skipped ==\n  SKIP  late (why)\n' > "$work/behind.log"
    holds "a SKIP line behind the summary is counted by none" "$(run suite c1 watchers "$work/behind.log")" \
      'MISCOUNT|c1|watchers|1 SKIP line(s) read behind its last summary line'
    printf '== watchers: 0 run, 0 failed, 0 skipped ==\n' > "$work/nothing.log"
    is "a suite that ran nothing and skipped nothing" "$(run suite c1 watchers "$work/nothing.log")" \
      'SUITE|c1|watchers|== watchers: 0 run, 0 failed, 0 skipped ==
MISCOUNT|c1|watchers|its summary says 0 run and none skipped: the suite did nothing'
    printf '\n== event-compat: 9 run, 0 failed ==\n' > "$work/nothird.log"
    is "a summary with no third number: none skipped, none read" "$(run suite c1 event-compat "$work/nothird.log")" \
      'SUITE|c1|event-compat|== event-compat: 9 run, 0 failed =='
    printf '  SKIP  x (why)\n== event-compat: 9 run, 0 failed ==\n' > "$work/nothird1.log"
    holds "a summary with no third number and a SKIP line above it" "$(run suite c1 event-compat "$work/nothird1.log")" \
      'MISCOUNT|c1|event-compat|its summary says 0 skipped, 1 SKIP line(s) read above it'
    printf '  PASS  a\n== FAIL: only 4 checks ran; 9 are unconditional ==\n' > "$work/floor-alone.log"
    holds "a == line that is no summary does not stand for one" "$(run suite c1 watchers "$work/floor-alone.log")" \
      'MISCOUNT|c1|watchers|no summary line in its output, 0 SKIP line(s) read'
    printf '== watchers: 4 run, 1 failed, 0 skipped ==\n== FAIL: only 4 checks ran; 9 are unconditional ==\n' > "$work/floor.log"
    is "a suite's second == line is printed and is no summary" "$(run suite c1 watchers "$work/floor.log")" \
      'SUITE|c1|watchers|== watchers: 4 run, 1 failed, 0 skipped ==
SUITE|c1|watchers|== FAIL: only 4 checks ran; 9 are unconditional =='
    is "an output that is not there is a NOTRUN line" "$(run suite c1 watchers "$work/none.log")" \
      "NOTRUN|c1|watchers|no output at $work/none.log"

    # ---- CTest's record
    record() { # <line end> <number/of> <test> <output line>... : one test of a record, as CTest writes it
      local end=$1 number=$2 name=$3; shift 3
      printf '%s Testing: %s%b%s Test: %s%bOutput:%b----------%b' "$number" "$name" "$end" "$number" "$name" "$end" "$end" "$end"
      for line in "$@"; do printf '%s%b' "$line" "$end"; done
      printf '<end of output>%bTest time =   0.01 sec%b' "$end" "$end"
    }
    { printf 'Start testing: now\n'
      record '\n' 1/2 watchers '  SKIP  b (why)' '' '== watchers: 1 run, 0 failed, 1 skipped =='
      record '\n' 2/2 loops '  PASS  x' '== loops: 80 run, 0 failed, 0 skipped =='
      printf 'End testing: now\n'; } > "$work/LastTest.log"
    two="$one
SUITE|c1|loops|== loops: 80 run, 0 failed, 0 skipped =="
    is "a record of two tests: each suite named by its Testing: line" "$(run ctest c1 "$work/LastTest.log")" "$two"
    { printf 'Start testing: now\r\n'
      record '\r\n' 1/2 watchers '  SKIP  b (why)' '' '== watchers: 1 run, 0 failed, 1 skipped =='
      record '\r\n' 2/2 loops '  PASS  x' '== loops: 80 run, 0 failed, 0 skipped =='
      printf 'End testing: now\r\n'; } > "$work/LastTest-crlf.log"
    is "the same record written CR LF: no CR in a suite's name, a line or a summary" \
      "$(run ctest c1 "$work/LastTest-crlf.log")" "$two"
    for n in 1 2 3 4 5 6 7 8 9 10 11; do record '\n' "$n/12" "s$n" "== s$n: 1 run, 0 failed =="; done > "$work/LastTest-12.log"
    record '\n' 12/12 loops '  SKIP  y (why)' '== loops: 80 run, 0 failed, 1 skipped ==' >> "$work/LastTest-12.log"
    is "a test whose number has two digits is one like the others" "$(run ctest c1 "$work/LastTest-12.log" | sed -n '12,$p')" \
      'NOTRUN|c1|loops|y (why)
SUITE|c1|loops|== loops: 80 run, 0 failed, 1 skipped =='
    { record '\n' 1/2 watchers '  SKIP  b (why)' '== watchers: 1 run, 0 failed, 1 skipped =='
      record '\n' 2/2 loops '  SKIP  y (why)' '  SKIP  z (why)' '== loops: 80 run, 0 failed, 1 skipped =='; } > "$work/LastTest-2.log"
    holds "the count is each test's own: one agrees, the next does not" "$(run ctest c1 "$work/LastTest-2.log")" \
      'MISCOUNT|c1|loops|its summary says 1 skipped, 2 SKIP line(s) read above it'
    { record '\n' 1/2 watchers '  SKIP  b (why)' '== watchers: 1 run, 0 failed, 1 skipped =='
      record '\n' 2/2 loops '  SKIP  y (why)'; } > "$work/LastTest-cut.log"
    holds "a test whose output ends before its summary" "$(run ctest c1 "$work/LastTest-cut.log")" \
      'MISCOUNT|c1|loops|no summary line in its output, 1 SKIP line(s) read'
    { record '\n' 1/2 watchers '  PASS  a'
      record '\n' 2/2 loops '== loops: 80 run, 0 failed, 0 skipped =='; } > "$work/LastTest-first.log"
    holds "the first test's missing summary is not answered by the next test's" "$(run ctest c1 "$work/LastTest-first.log")" \
      'MISCOUNT|c1|watchers|no summary line in its output, 0 SKIP line(s) read'
    { printf 'Start testing: now\n  SKIP  early (why)\n'
      record '\n' 1/1 loops '== loops: 80 run, 0 failed, 0 skipped =='; } > "$work/LastTest-outside.log"
    holds "a SKIP line before the record's first test belongs to no suite" "$(run ctest c1 "$work/LastTest-outside.log")" \
      'MISCOUNT|c1||1 SKIP line(s) read outside every test of the record'
    record '\n' 1/2 watchers '  SKIP  b (why)' '== watchers: 1 run, 0 failed, 1 skipped ==' > "$work/LastTest-lost.log"
    is "a record that lost a suite whole: fewer tests than CTest numbered" "$(run ctest c1 "$work/LastTest-lost.log")" \
      "$one
MISCOUNT|c1|-|the CTest record numbers its tests to 2, 1 of them read"
    { record '\n' 2/3 loops '== loops: 80 run, 0 failed, 0 skipped =='; record '\n' 1/3 watchers '== watchers: 1 run, 0 failed =='
      record '\n' 2/3 loops '== loops: 80 run, 0 failed, 0 skipped =='; } > "$work/LastTest-again.log"
    holds "a test run again does not stand for one that was lost, in whatever order" "$(run ctest c1 "$work/LastTest-again.log")" \
      'MISCOUNT|c1|-|the CTest record numbers its tests to 3, 2 of them read'
    printf 'Start testing: now\nEnd testing: now\n' > "$work/LastTest-none.log"
    is "a record that holds no test" "$(run ctest c1 "$work/LastTest-none.log")" \
      "NOTRUN|c1|-|no test in the CTest record at $work/LastTest-none.log"
    is "a record that is not there" "$(run ctest c1 "$work/absent.log")" "NOTRUN|c1|-|no CTest record at $work/absent.log"
    is "no record named" "$(run ctest c1; echo "exit $?")" 'NOTRUN|c1|-|no CTest record named
exit 2'
    holds "a mode without what it needs prints the head" "$(run suite c1 watchers; echo "exit $?")" 'exit 2'
    holds "and so does a mode misspelt" "$(run compar row; echo "exit $?")" '#   skip-list.sh compare <row> <file>...'

    # ---- compare
    printf 'c1|watchers|b (why)' > "$work/.github/ci/skips/row.txt"
    printf '# a comment\r\n\r\n \t# one behind blanks\r\nc1|watchers|b (why)\r\n' > "$work/.github/ci/skips/crlf.txt"
    printf 'c1|watchers|b (why)\n' > "$work/.github/ci/skips/my row.txt"
    : > "$work/.github/ci/skips/empty.txt"
    printf 'c1|watchers|b (why)\nc1|watchers|c (why)\n' > "$work/.github/ci/skips/two.txt"
    printf '%s\n' "$one" > "$work/n1.log"
    pass='RESULT|skip-list|PASS|row %s: 1 not-run line(s), each on its list, none of the list missing; 1 summary line(s), each counting the SKIP lines read'
    # shellcheck disable=SC2059
    is "the line read is the list's one line (a list with no final newline)" "$(run compare row "$work/n1.log")" "$(printf "$pass" row)"
    # shellcheck disable=SC2059
    is "a CR LF list with two comments, one behind blanks, and a blank line" "$(run compare crlf "$work/n1.log")" "$(printf "$pass" crlf)"
    printf '%s# a comment behind a byte-order mark\nc1|watchers|b (why) \t\n' "$bom" > "$work/.github/ci/skips/editor.txt"
    # shellcheck disable=SC2059
    is "a list with a byte-order mark, and blanks at a line's end" "$(run compare editor "$work/n1.log")" "$(printf "$pass" editor)"
    printf '%sc1|watchers|b (why)\n' "$bom" > "$work/.github/ci/skips/marked.txt"
    # shellcheck disable=SC2059
    is "a byte-order mark before the list's first line" "$(run compare marked "$work/n1.log")" "$(printf "$pass" marked)"
    printf 'NOTRUN|c1|watchers|b (why) \t\nSUITE|c1|watchers|== watchers: 1 run, 0 failed, 1 skipped ==\n' > "$work/blanks.log"
    # shellcheck disable=SC2059
    is "blanks at the end of the line read" "$(run compare row "$work/blanks.log")" "$(printf "$pass" row)"
    is "no row named" "$(run compare 2>&1; echo "exit $?")" 'RESULT|skip-list|FAIL|no row named: compare <row> <file>...
exit 1'
    # shellcheck disable=SC2059
    is "a row whose name holds a blank" "$(run compare "my row" "$work/n1.log")" "$(printf "$pass" "my row")"
    run compare row "$work/n1.log" > /dev/null; is "PASS exits 0" "$?" 0
    is "a line not on the list" "$(run compare empty "$work/n1.log")" \
      'RESULT|skip-list|FAIL|row empty: not on the list: c1|watchers|b (why) ;; ;'
    run compare empty "$work/n1.log" > /dev/null; is "FAIL exits 1" "$?" 1
    is "a listed line that did not happen" "$(run compare two "$work/n1.log")" \
      'RESULT|skip-list|FAIL|row two: on the list, did not happen: c1|watchers|c (why) ;; '
    printf '%s\n%s\n' "$one" "$one" > "$work/n7.log"
    is "the same line twice against a list that holds it once" "$(run compare row "$work/n7.log")" \
      'RESULT|skip-list|FAIL|row row: not on the list: c1|watchers|b (why) ;; ;'
    is "a row with no list" "$(run compare nolist "$work/n1.log")" \
      'RESULT|skip-list|FAIL|row nolist has no list at .github/ci/skips/nolist.txt (1 not-run line(s) seen)'
    run compare nolist "$work/n1.log" > /dev/null; is "and exits 1" "$?" 1
    run suite c1 watchers "$work/s4.log" > "$work/n4.log"
    holds "a MISCOUNT line fails the row though its NOTRUN lines are the list's" "$(run compare row "$work/n4.log")" \
      'RESULT|skip-list|FAIL|row row: the SKIP lines read are not the number the suite says: c1|watchers|its summary says 5 skipped, 1 SKIP line(s) read above it ;; '
    run compare row "$work/n4.log" > /dev/null; is "and exits 1" "$?" 1
    printf 'NOTRUN|c1|loops|y (why)\nSUITE|c1|loops|== loops: 80 run, 0 failed, 1 skipped ==\n' > "$work/second.log"
    is "two files: a line of the second that is not on the list" "$(run compare row "$work/n1.log" "$work/second.log")" \
      'RESULT|skip-list|FAIL|row row: not on the list: c1|loops|y (why) ;; ;'
    printf 'SUITE|c1|loops|== loops: 80 run, 0 failed, 1 skipped ==\nMISCOUNT|c1|loops|its summary says 1 skipped, 0 SKIP line(s) read above it\n' > "$work/third.log"
    is "two files: a MISCOUNT line of the second" "$(run compare row "$work/n1.log" "$work/third.log")" \
      'RESULT|skip-list|FAIL|row row: the SKIP lines read are not the number the suite says: c1|loops|its summary says 1 skipped, 0 SKIP line(s) read above it ;; '
    printf 'NOTRUN|c1|watchers|x (why)\nMISCOUNT|c1|watchers|no summary line in its output, 1 SKIP line(s) read\n' > "$work/all.log"
    is "every difference at once, each said" "$(run compare row "$work/all.log")" \
      'RESULT|skip-list|FAIL|row row: not on the list: c1|watchers|x (why) ;; ; on the list, did not happen: c1|watchers|b (why) ;; ; the SKIP lines read are not the number the suite says: c1|watchers|no summary line in its output, 1 SKIP line(s) read ;; ; no summary line of any suite in what was read: no suite was read'
    is "a file that is not there, the list empty" "$(run compare empty "$work/absent.log")" \
      "RESULT|skip-list|FAIL|row empty: missing, or cannot be read: $work/absent.log ;; what it held was not compared"
    run compare empty "$work/absent.log" > /dev/null 2>&1; is "and exits 1" "$?" 1
    holds "one file there and one not: the row fails on the one missing" "$(run compare row "$work/n1.log" "$work/absent.log")" \
      "missing, or cannot be read: $work/absent.log ;;"
    holds "no file named" "$(run compare empty < /dev/null)" 'missing, or cannot be read: no file named ;;'
    holds "a directory named as a file" "$(run compare row "$work/scripts")" "missing, or cannot be read: $work/scripts ;;"
    if [ "$(id -u)" != 0 ] && chmod 000 "$work/n7.log" 2> /dev/null && ! cat "$work/n7.log" > /dev/null 2>&1; then
      holds "a file that cannot be read" "$(run compare row "$work/n7.log")" "missing, or cannot be read: $work/n7.log ;;"
    else
      unrun=$((unrun + 1)); printf 'SKIPPED a file that cannot be read (this user reads every file)\n'
    fi
    : > "$work/blank.log"
    is "files that hold no summary line of any suite, the list empty" "$(run compare empty "$work/blank.log")" \
      'RESULT|skip-list|FAIL|row empty: no summary line of any suite in what was read: no suite was read'
    printf 'SUITE|c1|watchers|== FAIL: only 4 checks ran; 9 are unconditional ==\n' > "$work/floor-only.log"
    is "a SUITE line that is no summary line is no suite read" "$(run compare empty "$work/floor-only.log")" \
      'RESULT|skip-list|FAIL|row empty: no summary line of any suite in what was read: no suite was read'
    printf 'NOTRUN|c1|watchers|b (why)\n' > "$work/n8.log"
    holds "NOTRUN lines with no summary line beside them" "$(run compare row "$work/n8.log")" \
      'no summary line of any suite in what was read'

    # ---- a reader that no longer reads as the head says: compare asks it first, and answers no PASS
    dead() { # <name> <sed expression>: a copy of this script with one rule of its reader taken out
      mkdir -p "$work/$1/scripts" "$work/$1/.github/ci/skips"
      cp "$work/.github/ci/skips/row.txt" "$work/$1/.github/ci/skips/row.txt"
      sed "$2" "$work/scripts/skip-list.sh" > "$work/$1/scripts/skip-list.sh"
      cmp -s "$work/scripts/skip-list.sh" "$work/$1/scripts/skip-list.sh" && printf 'the plant %s changed nothing\n' "$1"
    }
    is "the plant: a reader that compares no count" "$(dead uncounted 's/if (said != seen) miscount/if (0) miscount/')" ""
    holds "a reader that compares no count: the row fails before anything is compared" \
      "$(bash "$work/uncounted/scripts/skip-list.sh" compare row "$work/n1.log")" \
      'RESULT|skip-list|FAIL|row row: this script no longer reads a suite as it says, or compares as it says -- an output whose summary says 2 skipped with 1 SKIP line gave no MISCOUNT line'
    bash "$work/uncounted/scripts/skip-list.sh" compare row "$work/n1.log" > /dev/null; is "and exits 1" "$?" 1
    # A tool that is not there, or that stops: `compare` answers no PASS. A function of the tool's name stands for it in
    # the script it runs. The line read is on no list, so a PASS is a comparison that did not happen.
    printf 'NOTRUN|c1|watchers|other (new)\nSUITE|c1|watchers|== watchers: 1 run, 0 failed, 1 skipped ==\n' > "$work/other.log"
    for tool in awk comm grep sed sort; do
      holds "a host without $tool" "$(eval "$tool() { return 127; }"; export -f "${tool?}"; run compare row "$work/other.log")" \
        'RESULT|skip-list|FAIL|row row: this script no longer reads a suite as it says, or compares as it says -- '
    done
    stops() { # <tool> <pattern>: the tool prints all it should, and fails where what it is given matches
      export stop_at=$2
      if [ "$1" = comm ]; then
        comm() {
          local a b; a=$(< "$2"); b=$(< "$3")
          command comm "$1" <(printf '%s\n' "$a") <(printf '%s\n' "$b")
          # shellcheck disable=SC2254
          case "$1 $a $b" in $stop_at) return 3 ;; esac
        }
      else
        eval "$1() {
          local given; given=\$(cat; printf .); given=\${given%.}
          printf '%s' \"\$given\" | command $1 \"\$@\"
          case \"\$given\" in \$stop_at) return 3 ;; esac
        }"
      fi
      export -f "${1?}"
    }
    printf 'SUITE|c1|loops|== loops: 80 run, 0 failed, 0 skipped ==\n' > "$work/loops.log"
    printf 'SUITE|c1|loops|== loops: 80 run, 0 failed, 0 skipped ==\nMISCOUNT|c1|watchers|x\n' > "$work/loops-less.log"
    while IFS='~' read -r tool where row log what; do
      is "$tool stops $what" "$(stops "$tool" "$where"; run compare "$row" "$work/$log")" \
        "RESULT|skip-list|FAIL|row $row: a tool of this script is not there, or stopped (awk, comm, grep, sed or sort): nothing was compared"
    done << 'STOPS'
sed~*watchers*~row~n1.log~on the lines that did not run
sort~*watchers*~empty~n1.log~on the lines that did not run
grep~c1|watchers*~row~n1.log~as it counts them
sed~*watchers*~row~loops.log~on the list
sort~*watchers*~row~loops.log~on the list
comm~-23*watchers*~row~n1.log~on the lines no list holds
comm~-13*watchers*~row~n1.log~on the listed lines that did not happen
sort~*watchers*~empty~loops-less.log~on the MISCOUNT lines
grep~*SUITE*~row~n1.log~on the summary lines
STOPS
    # An awk that opens its input as text takes the CR off before the reader sees the line: the rule has nothing to do
    # there, and a reader without it is as good. No awk of Linux or macOS does: the case is run there.
    kept=$(printf 'x\r\n' | awk '/\r$/ { print "kept" }')
    case "$(uname -s)" in Linux | Darwin) is "this host's awk reads a line with its CR" "$kept" kept ;; esac
    if [ "$kept" = kept ]; then
      is "the plant: a reader that keeps a line's CR" "$(dead cr 's/^    { sub(.*r\$.*) }$//')" ""
      holds "a reader that keeps a line's CR: the row fails before anything is compared" \
        "$(bash "$work/cr/scripts/skip-list.sh" compare row "$work/n1.log")" \
        'RESULT|skip-list|FAIL|row row: this script no longer reads a suite as it says, or compares as it says -- an output whose count agrees was read as:'
    else
      unrun=$((unrun + 2)); printf 'SKIPPED a reader that keeps a line'"'"'s CR, 2 cases (this awk takes it off itself)\n'
    fi

    [ "$cases" -ge "$floor" ] || {
      printf 'RESULT|skip-list-self-test|FAIL|%s case(s) run, %s missed, %s not run on this host: %s are always run\n' \
        "$cases" "$missed" "$unrun" "$floor"; exit 1; }
    if [ "$missed" -eq 0 ]; then
      printf 'RESULT|skip-list-self-test|PASS|%s case(s), each as required; %s not run on this host\n' "$cases" "$unrun"; exit 0
    fi
    printf 'RESULT|skip-list-self-test|FAIL|%s of %s case(s) MISSED; %s not run on this host\n' "$missed" "$cases" "$unrun"; exit 1 ;;
  *) usage ;;
esac
