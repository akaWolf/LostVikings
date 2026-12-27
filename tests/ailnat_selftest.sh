#!/usr/bin/env bash
# tests/ailnat_selftest.sh — the native sequencer against the interpreted driver, function by function.
#
# The game's sound engine is a line-by-line C port of the DOS driver (src/sdl/v2_ail_native.cpp); the driver's own
# code runs in an interpreter beside it (v2_ail_interp.cpp). With V2_AILNAT_SELFTEST=1 the test build, right after
# the AIL boot, sweeps every ported function with randomized inputs through both on an identical data image and
# compares the returned registers, the OPL writes and the whole image (v2_ail_native_selftest.inc — the test build's
# alone: the game is built without it). This bench runs the sweeps on the canon binary and holds their number of
# cases: a sweep that came loose lowers it, a port that parts from the driver fails one.
#
# Needs: the canon binary (BIN, default ./vikings_headless — build: TEST=1 HEADLESS=1 RELEASE=1 make) and DATA.DAT.
#   bash tests/ailnat_selftest.sh
set -u
export V2_CONTENT=0   # the canon content: never the content/ pack of the repo root (v2_main.cpp)
cd "$(dirname "$0")/.."
BIN=${BIN:-vikings_headless}
CASES=3264            # AILNAT-SELFTEST: cases=... as of 2026-12
if [ ! -x "./$BIN" ]; then echo "FAIL: $BIN not built (TEST=1 HEADLESS=1 RELEASE=1 make)"; exit 2; fi
if [ ! -f DATA.DAT ]; then echo "SKIP: no DATA.DAT (the driver is a chunk of it)"; exit 0; fi
D=$(mktemp -d /tmp/lv_ailnat_XXXXXX)
V2_FAST_VSYNC=1 V2_AILNAT_SELFTEST=1 timeout -k 5 300 "./$BIN" --replay-input=tests/replays/empty.inp --max-frames=50 \
    --dump-dir="$D/dump" > "$D/run.log" 2>&1
rc=$?
line=$(grep -a '^AILNAT-SELFTEST:' "$D/run.log" | tail -1)
verdict=$(grep -a '^V2-AILNAT: selftest' "$D/run.log" | tail -1)
fail=0
if [ $rc -ne 0 ]; then echo "FAIL: the run ended with $rc (log: $D/run.log)"; fail=1; fi
if [ -z "$line" ]; then echo "FAIL: the self-test did not run — no AILNAT-SELFTEST line (log: $D/run.log)"; fail=1; fi
if [ -n "$line" ]; then
    cases=$(echo "$line" | sed -n 's/.*cases=\([0-9]*\).*/\1/p'); fails=$(echo "$line" | sed -n 's/.*fails=\([0-9]*\).*/\1/p')
    if [ "$fails" != 0 ]; then
        echo "FAIL: $fails of $cases cases differ between the port and the driver:"; grep -a '^AILNAT-DIFF' "$D/run.log" | head -8 | sed 's/^/    /'; fail=1
    fi
    if [ "$cases" != "$CASES" ]; then echo "FAIL: $cases cases, $CASES expected (a sweep left the self-test, or one was added: then set CASES here)"; fail=1; fi
    if [ "$verdict" != "V2-AILNAT: selftest PASS" ] && [ "$fails" = 0 ]; then echo "FAIL: the verdict line reads '$verdict'"; fail=1; fi
fi
if [ $fail = 0 ]; then echo "PASS: native AIL self-test — $cases cases, the port and the interpreted driver agree"; rm -rf "$D"; fi
exit $fail
