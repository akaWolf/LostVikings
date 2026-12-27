#!/usr/bin/env bash
# tests/snes_sound_check.sh — the console's sound (SOUND < SNES >, src/sdl/v2_snes_sound.cpp) hears what the scripts ask of
# the sound. The scripts are the console's own: their opcodes carry its operands, and the engine hands each sound call to
# both drivers — the PC's by its number, the console's by the number of its twin.
#
#   finale_fade   the ship of the end, level 2Dh: a script starts the ship's hum (the PC's effect 4Fh, the console's 8Dh)
#                 and ends it by opcode D7h with the word 0100h. The PC's driver stops the effect; the console's lets it
#                 fade by that step a tick (its function 4). The engine told the PC's driver alone: the hum went on
#                 through the rest of the scene.
#
# Read from the sound engine's own trace (V2_SNESSND_TRACE: "play <id>", "param <id> <word>").
#
# Needs: the game build (BIN, default ./vikings — make), DATA.DAT beside it, the content pack (content/, make content):
# SKIP without the last two.
#   bash tests/snes_sound_check.sh
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${BIN:-vikings}
if [ ! -x "$ROOT/$BIN" ]; then echo "FAIL: $BIN not built (make)"; exit 1; fi
if [ ! -f "$ROOT/DATA.DAT" ]; then echo "SKIP: no DATA.DAT beside $BIN"; exit 0; fi
if [ ! -d "$ROOT/content" ]; then echo "SKIP: no content/ beside $BIN"; exit 0; fi
D=$(mktemp -d /tmp/lv_snes_XXXXXX)
for f in DATA.DAT ds_static.bin exe_static.bin vikings_keymap.cfg content; do ln -s "$ROOT/$f" "$D/$f"; done
ln -s "$ROOT/$BIN" "$D/vikings"
printf 'sound=1\n' > "$D/v2_options.cfg"

# the scene stands in its script's words for some 1800 frames; the sound engine takes its commands at the audio device's pace,
# so the run goes on for a second's worth of callbacks behind them
( cd "$D" && env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_FAST_VSYNC=1 V2_NOVSYNC=1 V2_START_LEVEL=45 V2_SNESSND_TRACE=1 \
    timeout -k 5 100 ./vikings --max-frames=1960 > run.log 2>&1 )
rc=$?
got=$(grep -a -o 'V2-SNESSND-TRACE: t[0-9]* \(play\|param\) 8D.*' "$D/run.log" | sed 's/^.*: t[0-9]* //' | tr '\n' ';')
if [ "$rc" -eq 0 ] && [ "$got" = "play 8D vol 20;param 8D 0100;" ]; then
    echo "PASS finale_fade: the ship's hum starts and fades ($got)"; rm -rf "$D"; exit 0
fi
echo "FAIL finale_fade: exit code $rc, the hum's calls: \"$got\", expected \"play 8D vol 20;param 8D 0100;\" (see $D/run.log)"
exit 1
