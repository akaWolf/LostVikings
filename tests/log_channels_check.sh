#!/usr/bin/env bash
# tests/log_channels_check.sh — the log's channels on a run of the game. Every log line of the port goes through
# src/sdl/app/log.h on a channel, and V2_LOG chooses the channels that are written; what is printed whatever
# was chosen is a fatal error, a start-up failure or a verdict — a difference from the original, a violated
# invariant. A line printed past the channels would come out under V2_LOG=none: this test is what notices it.
#
# One replay of the canon (tests/replays/level1.inp, its first 700 frames: the start-up, the title chain, the
# first loads) on the game binary under SDL's dummy drivers, four times:
#   all      without V2_LOG — lines of the game's, the memory model's, the script machines', the sound
#            driver's, the renderer's, the probes', the program's, the audio device's and the presenter's
#            channels are there;
#   none     V2_LOG=none — nothing is printed but verdicts (this range of the replay has none: both streams
#            are empty);
#   game     V2_LOG=game — the game channel's lines alone, and they are lines the run without V2_LOG has;
#   minus    V2_LOG=-probe,-render — the others are there, no probe's and no renderer's line is.
#
# Needs: the game build (BIN, default ./vikings — make), DATA.DAT beside it.
#   bash tests/log_channels_check.sh
set -u
export V2_CONTENT=0   # the canon content: never the content/ pack of the repo root (v2_main.cpp)
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${BIN:-vikings}
if [ ! -x "$ROOT/$BIN" ]; then echo "FAIL: $BIN not built (make)"; exit 1; fi
if [ ! -f "$ROOT/DATA.DAT" ]; then echo "SKIP: no DATA.DAT beside $BIN"; exit 0; fi
D=$(mktemp -d /tmp/lv_logch_XXXXXX)
fail=0
bad() { echo "  $1"; fail=1; }

run_case() {   # run_case <name> [V2_LOG value]: the replay on a stand of its own; out.log, err.log and rc.txt there
    local R="$D/$1"
    mkdir -p "$R"
    ln -s "$ROOT/$BIN" "$R/vikings"; ln -s "$ROOT/ds_static.bin" "$R/ds_static.bin"; ln -s "$ROOT/exe_static.bin" "$R/exe_static.bin"
    ln -s "$ROOT/vikings_keymap.cfg" "$R/vikings_keymap.cfg"; ln -s "$ROOT/DATA.DAT" "$R/DATA.DAT"
    printf '# options\n' > "$R/v2_options.cfg"
    # V2_VIEW_W=320: the canon's replays are recordings at 320 px (tests/wide_canon.sh)
    ( cd "$R" && env ${2:+V2_LOG="$2"} SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_FAST_VSYNC=1 V2_NOVSYNC=1 V2_VIEW_W=320 \
        timeout -k 5 300 ./vikings --replay-input="$ROOT/tests/replays/level1.inp" --max-frames=700 > out.log 2> err.log; echo $? > rc.txt )
}
has() {   # has <case> <pattern>: a line of the case's two streams matches
    grep -a -q -E -- "$2" "$D/$1/out.log" "$D/$1/err.log"
}
# a verdict: what the invariants of src/sdl/debug print — never on a channel
VERDICT='^V2-(REF|OBJ|PAGE): |^V2-INPUT-POST-11080: '

unset V2_LOG
run_case all & run_case none none & run_case game game & run_case minus -probe,-render & wait

for c in all none game minus; do
    [ "$(cat "$D/$c/rc.txt")" = 0 ] || bad "$c: the run ended with $(cat "$D/$c/rc.txt")"
done

# all: a line of each of these channels
while IFS='|' read -r chan pat; do
    has all "$pat" || bad "all: no line of the $chan channel ($pat)"
done <<'EOF'
game|^V2-STARTUP: complete$
memory|^V2-CHUNK: id=
vm|^V2-VM: opcode table initialized$
ail|^V2-AIL: boot OK
render|^V2-DRAWT-DBG\[
probe|^V2-SPRINIT: 
main|^V2_ONLY:
sound|^SOUND-INIT:
present|^render_v2:
EOF

# none: nothing but verdicts
n=$(cat "$D/none/out.log" "$D/none/err.log" | grep -a -c -v -E -- "$VERDICT")
[ "$n" -eq 0 ] || { bad "none: $n lines were printed past the channels:"; cat "$D/none/out.log" "$D/none/err.log" | grep -a -v -E -- "$VERDICT" | head -5 | sed 's/^/      /'; }

# game: its channel's lines alone, each of them a line of the run without V2_LOG
has game '^V2-STARTUP: complete$' || bad "game: no V2-STARTUP line"
n=$(cat "$D/game/out.log" "$D/game/err.log" | grep -a -v -E -- "$VERDICT" | grep -a -c -v -E '^(V2|V2-STARTUP|V2-INIT-SYNC|V2-QUIT): ')
[ "$n" -eq 0 ] || { bad "game: $n lines of other channels:"; cat "$D/game/out.log" "$D/game/err.log" | grep -a -v -E -- "$VERDICT" | grep -a -v -E '^(V2|V2-STARTUP|V2-INIT-SYNC|V2-QUIT): ' | head -5 | sed 's/^/      /'; }
for s in out err; do
    n=$(grep -a -c -v -x -F -f "$D/all/$s.log" "$D/game/$s.log")
    [ "$n" -eq 0 ] || bad "game: $n lines of $s.log are not lines of the run without V2_LOG"
done

# minus: the two channels left out are silent, the others are not
has minus '^V2-STARTUP: complete$' || bad "minus: no line of the game channel"
has minus '^V2-AIL: boot OK'       || bad "minus: no line of the ail channel"
has minus '^V2-CHUNK: id='         || bad "minus: no line of the memory channel"
for pat in '^V2-SPRINIT: ' '^V2-DRAWT-DBG\[' '^V2-UI-COUNT\['; do
    has minus "$pat" && bad "minus: a line of a channel that was left out ($pat)"
done

if [ "$fail" -eq 0 ]; then
    echo "PASS: every channel writes without V2_LOG, V2_LOG=none prints nothing but verdicts ($(cat "$D/none/out.log" "$D/none/err.log" | wc -l) lines), V2_LOG=game the game channel alone ($(cat "$D/game/out.log" "$D/game/err.log" | wc -l) lines), V2_LOG=-probe,-render all but those two"
    rm -rf "$D"
    exit 0
fi
echo "FAIL (see $D)"
exit 1
