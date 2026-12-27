#!/usr/bin/env bash
# tests/tsan_check.sh — the game's threads share no word without a rule: the game under ThreadSanitizer.
#
# The game build runs one world on three threads: the game thread (the simulation; it publishes a snapshot at
# every page flip), the presenter (the main thread: it composes the snapshots it shows and runs the options
# menu) and the audio device's callback (the sound driver's timer ticks, by the sample). What one of them writes
# and another reads goes under a lock (the driver's, the snapshot pool's, the display's), through an atomic word,
# or as a copy handed over with the snapshot — the flip's DS, its tile graphics, its parallax layer, its language
# bank. A word shared any other way is a report here.
#
# Three scenes on the ThreadSanitizer build (TSAN=1 make -> vikings_tsan) under SDL's dummy drivers:
#   canon   — a canon replay from its first frame to its last (REPLAY, default level1: the intro, the level's
#             load and the play — the three threads at work the whole way)
#   locale  — the content pack's title in Japanese and the demo after it. A scripted controller
#             (V2_UI_PAD_SCRIPT) brings up the title's menu and goes through the options menu's LANGUAGE twice
#             — the window's event loop writes the input words the game thread reads — and the debug hook
#             V2_TEST_LANGUAGE switches twice more while the game runs: the game thread loads a bank, and then
#             the demo's level with its parallax layer, while the presenter still paints the flips before.
#             Skipped without a content pack that has the language banks.
#   mt32    — the canon replay's first MT32_FRAMES frames (default 1500) with SOUND = MT-32 chosen in the options: the
#             game's MT-32 driver runs as a second instance on the audio thread, fed with the calls the game
#             thread makes to the audible driver (src/sdl/v2_mt32.h). It is built once the audible driver is up
#             — from the program's start on — with the game's DS as it stood then, and the game thread goes on storing
#             into that DS meanwhile. No ROM is needed: without one the instance still runs, unheard.
# A scene fails on any ThreadSanitizer report (the racing places are listed), or when the run did not end by
# itself with status 0; the locale scene also when the languages were not switched.
#
# ThreadSanitizer sees two threads at one word only when they meet there in the run; what a late composition
# would paint differently, whenever it runs, is tests/stale_flip_check.sh's to find.
#
# Needs: the ThreadSanitizer build (BIN, default ./vikings_tsan — TSAN=1 make), DATA.DAT; for the locale scene
# content/ with the language banks (make content with the collection's locale.strings at hand). The reports name
# functions and lines when llvm-symbolizer is on the PATH.
#   bash tests/tsan_check.sh
#   REPLAY=level2 bash tests/tsan_check.sh
#   SCENES=canon bash tests/tsan_check.sh
#   SCENES=mt32 MT32_FRAMES=3000 bash tests/tsan_check.sh
set -u
export V2_CONTENT=0   # the pack is given explicitly below (the store and the image of ONE tree)
BIN=${BIN:-vikings_tsan}
REPLAY=${REPLAY:-level1}
SCENES=${SCENES:-canon locale mt32}
MT32_FRAMES=${MT32_FRAMES:-1500}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CONTENT=${CONTENT:-$ROOT/content}
if [ ! -x "$ROOT/$BIN" ]; then echo "FAIL: $BIN not built (TSAN=1 make)"; exit 1; fi
if [ ! -f "$ROOT/DATA.DAT" ]; then echo "SKIP: no DATA.DAT in $ROOT"; exit 0; fi
D=$(mktemp -d /tmp/lv_tsan_XXXXXX)
ln -s "$ROOT/$BIN" "$D/vikings"
for f in ds_static.bin exe_static.bin vikings_keymap.cfg DATA.DAT; do ln -s "$ROOT/$f" "$D/$f"; done
# A sanitizer's dlopen is called from the sanitizer's own code in the binary, so a library that finds what it
# loads by its own RUNPATH no longer does — sdl2-compat and its SDL3, where every package has a directory of its
# own. The directory of SDL2's RUNPATH that holds SDL3 is given to the loader for the game's runs.
LIBPATH=${LD_LIBRARY_PATH:-}
SDL2=$(ldd "$ROOT/$BIN" 2>/dev/null | awk '/libSDL2/ { print $3; exit }')
if [ -n "$SDL2" ] && command -v readelf > /dev/null 2>&1; then
    for d in $(readelf -d "$SDL2" 2>/dev/null | awk -F'[][]' '/RUNPATH|RPATH/ { print $2; exit }' | tr ':' ' '); do
        if ls "$d"/libSDL3*.so* > /dev/null 2>&1; then LIBPATH="$d${LIBPATH:+:$LIBPATH}"; fi
    done
fi
export TSAN_OPTIONS="halt_on_error=0 history_size=4 report_signal_unsafe=0${TSAN_OPTIONS:+ $TSAN_OPTIONS}"
fail=0
verdict() {   # verdict <scene> <status>: the run's status and the reports in its log
    local log="$D/run_$1.log" n
    n=$(grep -a -c 'WARNING: ThreadSanitizer' "$log")
    if [ "$n" != 0 ]; then
        echo "FAIL: $1 — $n ThreadSanitizer report(s) (see $log):"
        grep -a 'SUMMARY: ThreadSanitizer' "$log" | sort | uniq -c | sort -rn | head -40
        fail=1
    elif [ "$2" != 0 ]; then
        echo "FAIL: $1 — the run ended with $2 (see $log)"; fail=1
    else
        echo "PASS: $1 — no report"
    fi
}
for scene in $SCENES; do
    case "$scene" in
    canon)
        inp="$ROOT/tests/replays/$REPLAY.inp"
        if [ ! -f "$inp" ]; then echo "FAIL: canon — no replay $inp"; fail=1; continue; fi
        frames=6000; [ -f "$ROOT/tests/replays/$REPLAY.frames" ] && frames=$(cat "$ROOT/tests/replays/$REPLAY.frames")
        printf '# options\n' > "$D/v2_options.cfg"
        ( cd "$D" && env LD_LIBRARY_PATH="$LIBPATH" SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_FAST_VSYNC=1 V2_NOVSYNC=1 V2_VIEW_W=320 \
            timeout -k 5 1800 ./vikings --replay-input="$inp" --max-frames="$frames" > "$D/run_canon.log" 2>&1 )
        verdict canon $?
        ;;
    locale)
        if [ ! -f "$CONTENT/.compiled/0768.bin" ]; then echo "SKIP: locale — no content pack with language banks at $CONTENT (make content with locale.strings + lv_snes_strings.json beside DATA.DAT)"; continue; fi
        printf 'language=ja\n' > "$D/v2_options.cfg"
        # The controller: A (button 0) is the game's action button — the title's menu comes up; R3 (8) opens and
        # closes the options menu, the d-pad's down (12) goes to LANGUAGE — the fifth line — and its right (14)
        # takes the next language. The game stands while the options menu is open and loads the new bank when it
        # closes. A line is applied when the game frame reaches its number — while the game stands the count goes
        # on by the presenter's iterations — and a press and its release applied in one iteration are no event at
        # all: the pairs the game runs under stand 40 frames apart, and the scene runs at the game's own pace
        # (no V2_FAST_VSYNC), where 40 frames are more than half a second.
        {
            echo '# frame  kind  id  value'
            echo '300 btn 0 1';  echo '340 btn 0 0'                      # the title's menu
            echo '342 btn 8 1';  echo '382 btn 8 0'                      # the options menu opens, the game stands
            for k in 0 1 2 3; do echo "$((384 + 4 * k)) btn 12 1"; echo "$((386 + 4 * k)) btn 12 0"; done
            echo '400 btn 14 1'; echo '402 btn 14 0'                     # LANGUAGE: the next one
            echo '404 btn 8 1';  echo '444 btn 8 0'                      # closed: the game goes on from 343
            echo '450 btn 8 1';  echo '490 btn 8 0'                      # and once more
            echo '492 btn 14 1'; echo '494 btn 14 0'
            echo '496 btn 8 1';  echo '536 btn 8 0'
        } > "$D/pad.txt"
        # ... and two switches by the debug hook while the game runs (the demo that follows the title): the bank
        # is loaded under the presenter's passes over the flips before
        ( cd "$D" && env LD_LIBRARY_PATH="$LIBPATH" SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_NOVSYNC=1 V2_START_LEVEL=39 \
            V2_ASSETS_DIR="$CONTENT/.compiled" V2_EXE_STATIC="$CONTENT/exe_static.bin" V2_UI_PAD_SCRIPT="$D/pad.txt" V2_TEST_LANGUAGE='600:zh-TW,640:ja' \
            timeout -k 5 900 ./vikings --max-frames=700 > "$D/run_locale.log" 2>&1 )
        rc=$?
        n=$(grep -a -c 'V2-LOCALE: .* active' "$D/run_locale.log")
        if [ "$n" -lt 5 ]; then echo "FAIL: locale — $n language activation(s) in the log, the scene has five: the controller's two visits to the options menu did not switch the language (see $D/run_locale.log)"; fail=1; fi
        verdict locale $rc
        ;;
    mt32)
        inp="$ROOT/tests/replays/$REPLAY.inp"
        if [ ! -f "$inp" ]; then echo "FAIL: mt32 — no replay $inp"; fail=1; continue; fi
        printf 'sound=3\n' > "$D/v2_options.cfg"
        # at the game's own pace (no V2_FAST_VSYNC): the instance is paced by the audio clock
        ( cd "$D" && env LD_LIBRARY_PATH="$LIBPATH" SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_NOVSYNC=1 V2_VIEW_W=320 \
            timeout -k 5 900 ./vikings --replay-input="$inp" --max-frames="$MT32_FRAMES" > "$D/run_mt32.log" 2>&1 )
        rc=$?
        grep -a -q 'V2-MT32: instance up' "$D/run_mt32.log" || { echo "FAIL: mt32 — the MT-32 instance was never built (see $D/run_mt32.log)"; fail=1; }
        verdict mt32 $rc
        ;;
    *) echo "FAIL: unknown scene $scene"; fail=1 ;;
    esac
done
if [ $fail = 0 ]; then rm -rf "$D"; echo "tsan_check: all PASS"; else echo "tsan_check: FAIL (stand kept: $D)"; fi
exit $fail
