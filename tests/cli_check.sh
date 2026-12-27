#!/usr/bin/env bash
# tests/cli_check.sh — the command line is read by a table of keys (src/sdl/app/cli.h): an argument outside the
# table ends the run before anything starts — it used to be passed over in silence, and a misspelt key ran the
# game without what it asked for — and --help prints the table.
#
# On the binary given (BIN, default ./vikings — any build), without game data: nothing here gets as far as
# opening DATA.DAT.
#   --help            exit 0, the usage on stdout with the keys every build has;
#   --debug-vars      exit 0, the table of the environment variables (src/sdl/debug/vars.cpp);
#   --log-channels    exit 0, the channels of the log (src/sdl/app/log.cpp);
#                     — each with nothing on stderr;
#   an unknown key, a bare word, a key without the value it takes, a key with a value it does not take:
#                     exit 2, the complaint and the usage on stderr and nothing else, nothing on stdout.
# A start of these kinds has run nothing: the test builds' exit reports (the coverage of the opcodes, the judge's counts)
# are not part of what it prints.
#
#   bash tests/cli_check.sh
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${BIN:-vikings}
if [ ! -x "$ROOT/$BIN" ]; then echo "FAIL: $BIN not built (make)"; exit 1; fi
D=$(mktemp -d /tmp/lv_cli_XXXXXX)
fail() { echo "FAIL: $1 (see $D)"; exit 1; }
run() {   # run <name> <args...>: stdout, stderr and the exit status of one start, in an empty directory
    local name=$1; shift
    ( cd "$D" && env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy timeout -k 5 30 "$ROOT/$BIN" "$@" > "$name.out" 2> "$name.err"; echo $? > "$name.rc" )
}

run help --help
[ "$(cat "$D/help.rc")" = 0 ] || fail "--help ended with $(cat "$D/help.rc")"
grep -q '^Usage: ' "$D/help.out" || fail "--help printed no usage"
for key in '--replay-input=<file>' '--keymap=<file>' '--debug ' '--debug-vars' '--help'; do
    grep -q -- "^  $key" "$D/help.out" || fail "--help does not list $key"
done
[ ! -s "$D/help.err" ] || fail "--help wrote to stderr"

run vars --debug-vars
[ "$(cat "$D/vars.rc")" = 0 ] || fail "--debug-vars ended with $(cat "$D/vars.rc")"
grep -q '^The environment variables of this build' "$D/vars.out" || fail "--debug-vars printed no table"
grep -q '^V2_DUMP_DIR=<dir>$' "$D/vars.out" || fail "--debug-vars does not list V2_DUMP_DIR"
[ ! -s "$D/vars.err" ] || fail "--debug-vars wrote to stderr"

run chans --log-channels
[ "$(cat "$D/chans.rc")" = 0 ] || fail "--log-channels ended with $(cat "$D/chans.rc")"
grep -q '^present ' "$D/chans.out" || fail "--log-channels does not list the presenter's channel"
[ ! -s "$D/chans.err" ] || fail "--log-channels wrote to stderr"

refused() {   # refused <name> <what the complaint says> <args...>
    local name=$1 says=$2; shift 2
    run "$name" "$@"
    [ "$(cat "$D/$name.rc")" = 2 ] || fail "$* ended with $(cat "$D/$name.rc"), not 2"
    grep -q -- "$says" "$D/$name.err" || fail "$*: the complaint does not say '$says'"
    grep -q '^Usage: ' "$D/$name.err" || fail "$*: no usage after the complaint"
    # the complaint and the usage are all of it: a start that ran nothing has nothing else to report
    [ -z "$(grep -v -e "$says" -e '^Usage: ' -e '^  ' "$D/$name.err")" ] || fail "$*: stderr has more than the complaint and the usage"
    [ ! -s "$D/$name.out" ] || fail "$*: something started (stdout is not empty)"
}
refused unknown 'unknown argument --replay$' --replay tests/replays/level1.inp
refused word 'unknown argument level1.inp$' level1.inp
refused novalue '--keymap takes a value: --keymap=<file>$' --keymap
refused value '--debug takes no value$' --debug=1
refused late 'unknown argument --nonsense$' --keymap=none.cfg --nonsense

echo "PASS: --help, --debug-vars and --log-channels print and exit 0; an unknown key, a bare word, a missing and an unexpected value are refused with exit 2 before anything starts"
rm -rf "$D"
exit 0
