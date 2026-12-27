#!/usr/bin/env bash
# The game is the program test mode judges. Test mode holds its engine against the original's own code; the game is another
# build of the same engine: it has no original beside it, its state is the fields without an image, it takes the program's
# constants from exe_static.bin, asks its own model of DOS for the segments, and plays through the native sound driver where
# test mode's engine runs the driver's own code. A replay has to give the same data segment in both, all of its 64K, at every
# flip (V2_DSHASH=1, src/sdl/v2_render_funcs.cpp).
#
#   bash tests/two_builds_check.sh [replay ...|all]     default: one replay of each kind
#
#   TEST_BIN, GAME_BIN   the two binaries (default ./vikings_headless and ./vikings: `TEST=1 HEADLESS=1 RELEASE=1 make`
#                        and `make`, each in a tree of its own or one behind the other with `make clean` between them)
#   JOBS                 replays at a time (default 4)
#
# The game's driver ticks by frames here, as test mode's does (V2_AIL_FRAME_TICKS=1). A difference: V2_DSHASH_DUMP=<dir>
# with V2_DSHASH_FRAMES=<frame> on both binaries writes the two segments.
set -u
cd "$(dirname "$0")/.." || exit 2
ROOT=$PWD
TEST_BIN=$(readlink -f "${TEST_BIN:-./vikings_headless}"); GAME_BIN=$(readlink -f "${GAME_BIN:-./vikings}")
for b in "$TEST_BIN" "$GAME_BIN"; do if [ ! -x "$b" ]; then echo "FAIL: no binary $b"; exit 2; fi; done
if [ ! -f DATA.DAT ]; then echo "SKIP: no DATA.DAT"; exit 0; fi
if [ $# = 0 ]; then set -- intro level1 pw_12_PHR0 synth_inventory synth_pause_item synth_tab_switch; fi
if [ "$1" = all ]; then set -- $(ls tests/replays/*.inp | xargs -n1 basename | sed 's/\.inp$//'); fi
D=$(mktemp -d /tmp/lv_two_builds_XXXXXX)
export ROOT TEST_BIN GAME_BIN D V2_CONTENT=0 V2_FAST_VSYNC=1 V2_DSHASH=1
one() {
    n=$1; inp="$ROOT/tests/replays/$n.inp"; F=10000
    [ -f "$inp" ] || { echo "FAIL: $n — no such replay"; return; }
    [ -f "$ROOT/tests/replays/$n.frames" ] && F=$(cat "$ROOT/tests/replays/$n.frames")
    mkdir -p "$D/$n"; cd "$D/$n" || return
    for f in DATA.DAT ds_static.bin exe_static.bin; do ln -sf "$ROOT/$f" $f; done
    timeout -k 5 1800 "$TEST_BIN" --replay-input="$inp" --max-frames="$F" --dump-dir="$D/$n" > test.log 2>&1; a=$?
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_NOVSYNC=1 V2_AIL_FRAME_TICKS=1 \
        timeout -k 5 1800 "$GAME_BIN" --replay-input="$inp" --max-frames="$F" > game.log 2>&1; b=$?
    if [ $a -ne 0 ] || [ $b -ne 0 ]; then echo "FAIL: $n — test mode ended with $a, the game with $b (see $D/$n)"; return; fi
    python3 - "$n" <<'PY'
import re, sys
line = re.compile(rb"V2-DSHASH f(-?\d+) n=(\d+) ([0-9A-F]+)")
def stream(p):
    with open(p, "rb") as f:
        return [(int(m[1]), int(m[2]), m[3]) for m in line.finditer(f.read())]
a, b = stream("test.log"), stream("game.log")
at = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
if at == len(a) == len(b) and at:
    print("PASS: %s — %d flips, the data segment the same at every one" % (sys.argv[1], at))
else:
    print("FAIL: %s — test mode has %d flips, the game %d; the first that differs: %s" % (
        sys.argv[1], len(a), len(b), " against ".join("f%d n=%d %s" % (x[0], x[1], x[2].decode()) for x in a[at:at + 1] + b[at:at + 1]) or "none"))
PY
}
export -f one
ulimit -s unlimited 2>/dev/null
printf '%s\n' "$@" | xargs -P "${JOBS:-4}" -I{} bash -c 'one {}' | tee "$D/verdicts"
if grep -q '^FAIL' "$D/verdicts" || [ "$(grep -c '^PASS' "$D/verdicts")" -ne $# ]; then echo "FAIL: two builds (see $D)"; exit 1; fi
rm -rf "$D"
echo "PASS: two builds — $# replays"
