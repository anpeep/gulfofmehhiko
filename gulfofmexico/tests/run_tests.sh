#!/bin/sh
# SPDX-License-Identifier: MIT
# Written with assistance from Claude (Anthropic); reviewed by the author.
#
# Runs every tests/cases/NAME.gom and tests/readme/NAME.gom (the examples from the
# language README) and compares stdout with NAME.expected.
# NAME.exit holds the expected exit code (default 0); NAME.args holds extra options;
# NAME.stderr_has lists text (one piece per line) that stderr must contain.
# GOM_TEST_OPTS adds options to every run, e.g. GOM_TEST_OPTS=--gc-stress to collect garbage
# before every statement.
# Run from the project root:  sh tests/run_tests.sh

BIN=${BIN:-./gulfofmexico}
DIR=tests/cases
tmp=$(mktemp) || exit 1
trap 'rm -f "$tmp" "$tmp.err"' EXIT

pass=0
fail=0
for src in "$DIR"/*.gom tests/readme/*.gom; do
    base=${src%.gom}
    want_code=0
    [ -f "$base.exit" ] && want_code=$(cat "$base.exit")
    extra=""
    [ -f "$base.args" ] && extra=$(cat "$base.args")

    # shellcheck disable=SC2086  # $extra is meant to be split into words
    "$BIN" --seed 1 --no-tariff --no-persist $GOM_TEST_OPTS $extra "$src" >"$tmp" 2>"$tmp.err"
    got_code=$?

    if [ "$got_code" -ne "$want_code" ]; then
        echo "FAIL $src: exit code $got_code, expected $want_code"
        fail=$((fail + 1))
    elif ! diff -u "$base.expected" "$tmp" >/dev/null 2>&1; then
        echo "FAIL $src: output differs"
        diff -u "$base.expected" "$tmp" | head -20
        fail=$((fail + 1))
    elif [ -f "$base.stderr_has" ] && ! grep -qFf "$base.stderr_has" "$tmp.err"; then
        echo "FAIL $src: stderr does not contain the expected text"
        fail=$((fail + 1))
    else
        pass=$((pass + 1))
    fi
done

# Values that outlive the program: const const const and <Infinity>.
state=$(mktemp -u)
trap 'rm -f "$tmp" "$tmp.err" "$state" "$state.tmp"' EXIT
check() {  # check NAME EXPECTED_EXIT EXPECTED_STDOUT PROGRAM
    out=$(printf '%s\n' "$4" | "$BIN" --state "$state" --seed 1 - 2>/dev/null)
    code=$?
    if [ "$code" -ne "$2" ] || [ "$out" != "$3" ]; then
        echo "FAIL persistence: $1 (exit $code, output '$out')"
        fail=$((fail + 1))
    else
        pass=$((pass + 1))
    fi
}
check "first run saves" 0 "3.14" 'const const const pi = 3.14!
const const name<Infinity> = "Luke"!
print(pi)!'
check "second run sees them" 0 "3.14
Luke" 'print(pi)!
print(name)!'
check "same value again is fine" 0 "ok" 'const const const pi = 3.14!
print("ok")!'
check "pi can never change" 70 "" 'const const const pi = 3!'

# Problems with files the program is asked to use are reported, not ignored.
expect_exit() {  # expect_exit NAME EXPECTED_EXIT OPTIONS...  (the program is read from stdin)
    name=$1
    want=$2
    shift 2
    echo 'print("hi")!
const const const kept = 1!' | "$BIN" --seed 1 "$@" - >/dev/null 2>&1
    code=$?
    if [ "$code" -ne "$want" ]; then
        echo "FAIL $name: exit code $code, expected $want"
        fail=$((fail + 1))
    else
        pass=$((pass + 1))
    fi
}
expect_exit "missing events file" 66 --no-persist --events /nonexistent/events.txt
expect_exit "state file that cannot be written" 66 --state /nonexistent/dir/state
expect_exit "state file that can be written" 0 --state "$state"

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
