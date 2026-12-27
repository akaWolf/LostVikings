#!/usr/bin/env bash
# tests/leave_check.sh — what the game leaves behind when it ends (src/sdl/app/leave.h). The process ends by _exit, which
# runs no destructor and no atexit handler, from a dozen places; what has to be written at the end is written in one
# function they all go through.
#
# Three scenes on the game build, each in a directory of its own under SDL's dummy drivers:
#   record_budget   --record-input, the run ended by --max-frames: the recording's last line is `# end-frame <N>` with the
#                   budget's frame — tests/record.sh takes a scenario's length from it;
#   record_signal   the same ended by SIGTERM (Ctrl-C goes the same way): the line is there, the exit code 0;
#   snes_signal     the console's sound chosen (sound=1), a level entered — its sound set is loaded by a thread of its
#                   own —, then SIGTERM: the exit code 0. A thread nobody joined ended the process in std::terminate when
#                   main returned (exit code 134). Needs the content pack (content/, make content): SKIP without it.
#
# Needs: the game build (BIN, default ./vikings — make), DATA.DAT beside it.
#   bash tests/leave_check.sh
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${BIN:-vikings}
if [ ! -x "$ROOT/$BIN" ]; then echo "FAIL: $BIN not built (make)"; exit 1; fi
if [ ! -f "$ROOT/DATA.DAT" ]; then echo "SKIP: no DATA.DAT beside $BIN"; exit 0; fi
D=$(mktemp -d /tmp/lv_leave_XXXXXX)
fail=0

stand() {   # stand <name> <options line>: a directory with what the game reads, the options file in it
    local R="$D/$1" f
    mkdir -p "$R"
    ln -s "$ROOT/$BIN" "$R/vikings"
    for f in DATA.DAT ds_static.bin exe_static.bin vikings_keymap.cfg; do ln -s "$ROOT/$f" "$R/$f"; done
    printf '%s\n' "$2" > "$R/v2_options.cfg"
}

run_signal() {   # run_signal <name> <line of the log to wait for> [VAR=value ...] -- [arguments]: the game, SIGTERM a second behind the line
    local R="$D/$1" line=$2 vars=() i p; shift 2
    while [ $# -gt 0 ] && [ "$1" != -- ]; do vars+=("$1"); shift; done
    shift
    ( cd "$R" && exec env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "${vars[@]}" timeout -k 5 120 ./vikings "$@" > run.log 2>&1 ) & p=$!
    for i in $(seq 1 600); do
        grep -a -q "$line" "$R/run.log" 2>/dev/null && break
        kill -0 $p 2>/dev/null || break
        sleep 0.1
    done
    sleep 1
    kill -TERM $p 2>/dev/null                    # timeout hands the signal on, and gives back the game's exit code or 124
    wait $p; echo $? > "$R/rc.txt"
}

verdict() {   # verdict <name> <what is wrong, or nothing> <what is right>
    if [ -z "$2" ]; then echo "PASS $1: $3"; else echo "FAIL $1: $2 (see $D/$1/run.log)"; fail=1; fi
}

record_budget() {
    stand record_budget '# options'
    ( cd "$D/record_budget" && env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_CONTENT=0 V2_FAST_VSYNC=1 V2_NOVSYNC=1 \
        timeout -k 5 120 ./vikings --record-input=rec.inp --max-frames=60 > run.log 2>&1; echo $? > rc.txt )
}
record_signal() { stand record_signal '# options'; run_signal record_signal 'FPS-STATS' V2_CONTENT=0 -- --record-input=rec.inp; }
snes_signal() { stand snes_signal 'sound=1'; ln -s "$ROOT/content" "$D/snes_signal/content"; run_signal snes_signal 'V2-SNESSND-TRACE: .* play' V2_START_LEVEL=0 V2_SNESSND_TRACE=1 --; }   # an effect or the music has played: the level's set is in

record_budget &
record_signal &
[ -d "$ROOT/content" ] && { snes_signal & }
wait

last=$(tail -1 "$D/record_budget/rec.inp" 2>/dev/null); rc=$(cat "$D/record_budget/rc.txt")
bad=""; [ "$rc" -eq 0 ] || bad="exit code $rc"
[ "$last" = "# end-frame 60" ] || bad="$bad${bad:+, }the recording ends with \"$last\", not with \"# end-frame 60\""
verdict record_budget "$bad" "the recording ends with \"$last\""

last=$(tail -1 "$D/record_signal/rec.inp" 2>/dev/null); rc=$(cat "$D/record_signal/rc.txt")
bad=""; [ "$rc" -eq 0 ] || bad="exit code $rc"
[[ "$last" =~ ^"# end-frame "[0-9]+$ ]] || bad="$bad${bad:+, }the recording ends with \"$last\", not with an end-frame line"
verdict record_signal "$bad" "the recording ends with \"$last\""

if [ -d "$ROOT/content" ]; then
    rc=$(cat "$D/snes_signal/rc.txt")
    bad=""; [ "$rc" -eq 0 ] || bad="exit code $rc$(grep -a -m1 '^terminate called' "$D/snes_signal/run.log" | sed 's/^/: /')"
    grep -a -q 'V2-SNESSND-TRACE: .* play' "$D/snes_signal/run.log" || bad="$bad${bad:+, }the console's sound has played nothing"
    verdict snes_signal "$bad" "exit code 0 with the console's sound on"
else
    echo "SKIP snes_signal: no content/ beside $BIN"
fi

if [ "$fail" -eq 0 ]; then rm -rf "$D"; echo "PASS: what the game writes at its end is there"; else echo "FAIL (the stands are in $D)"; fi
exit $fail
