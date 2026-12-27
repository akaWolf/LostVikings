#!/usr/bin/env bash
# tests/bundle_dir_check.sh — the game finds what it ships with from wherever it is started, and says so when a
# file is not there.
#
# A release bundle is one directory: the binary, DATA.DAT put beside it, and the two images of the original's
# static data — ds_static.bin, its data segment, and exe_static.bin, the executable's image with the text
# segment. The archive was looked for in the working directory and then beside the binary; the two images in
# the working directory alone. A game started from anywhere else — a desktop launcher, a shell standing in
# another directory — found the archive and not the images: the startup printed a line, went on with an empty
# data segment, and the window stayed black with the frame counter running (or the text renderer hung on the
# missing text segment).
#
# The scenes, on the game build under SDL's dummy drivers:
#   elsewhere   the bundle in one directory, the game started from another, empty one: it runs its frames and
#               ends by itself — with the key map that lies beside the binary
#   no_ds       a bundle without ds_static.bin: the game ends at once with status 1 and names the file
#   no_exe      a bundle without exe_static.bin: likewise
#
# The player's settings — v2_options.cfg, which the options menu writes, and vikings_keymap.cfg — are looked for
# in the working directory, beside the binary and in the user's settings directory of the system
# ($XDG_CONFIG_HOME/lostvikings here), and the options are written back where they were read while that can be
# done, into the settings directory otherwise (src/sdl/app/config_dir.h). A scripted controller opens the options
# menu and switches PARALLAX, which saves the options:
#   settings_new       no options file anywhere: the save makes the settings directory and the file in it, and
#                      the next start reads that file
#   settings_here      an options file in the working directory: it is read and written back, and no settings
#                      directory is made
#   settings_bundle    an options file beside the binary, the game started elsewhere: read and written back there
#   settings_readonly  the file beside the binary cannot be written: it gives the values the game starts with, the
#                      save goes to the settings directory and leaves it alone, and the next start reads the
#                      player's file (not run by the superuser, who writes any file)
#   roms               the sound modules' ROM directories beside the binary are the ones a game started elsewhere
#                      looks into (empty here: each module names the directory it found no ROM in)
#
# Needs: the game build (BIN, default ./vikings — make), DATA.DAT.
#   bash tests/bundle_dir_check.sh
#   SCENES=elsewhere bash tests/bundle_dir_check.sh
set -u
export V2_CONTENT=0   # the canon's content: no pack is looked for beside the binary
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${BIN:-vikings}
SCENES=${SCENES:-elsewhere no_ds no_exe settings_new settings_here settings_bundle settings_readonly roms}
if [ ! -x "$ROOT/$BIN" ]; then echo "FAIL: $BIN not built (make)"; exit 1; fi
D=$(mktemp -d /tmp/lv_bundle_XXXXXX)
if [ -z "$D" ] || [ ! -d "$D" ]; then echo "FAIL: no temporary directory"; exit 1; fi
# the user's settings directory is the stand's own, a fresh one for every scene: the account's is neither read
# nor written
export HOME="$D/home"
RUN="SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_FAST_VSYNC=1 V2_NOVSYNC=1 V2_AIL_FRAME_TICKS=1"
# the settings scenes run at the game's own pace: a press of the scripted controller and its release must not
# fall into one iteration of the window's loop
RUN_PACED="SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy V2_NOVSYNC=1 V2_AIL_FRAME_TICKS=1"
fail=0
# the controller: the options menu opens (the right stick's button), A switches its first item — PARALLAX — and
# B closes it
printf '%s\n' '# frame kind id value' '100 btn 8 1' '140 btn 8 0' '150 btn 0 1' '190 btn 0 0' '200 btn 1 1' '240 btn 1 0' > "$D/pad.txt"
# play <scene> <working directory> <binary> [log suffix]: 320 frames with the controller; the log is $D/<scene><suffix>.log
play() {
    ( cd "$2" && env $RUN_PACED V2_UI_PAD_SCRIPT="$D/pad.txt" timeout -k 5 300 "$3" --max-frames=320 > "$D/$1${4:-}.log" 2>&1 )
}
# start <scene> <working directory> <binary> <log suffix>: a start without the controller
start() {
    ( cd "$2" && env $RUN timeout -k 5 300 "$3" --max-frames=60 > "$D/$1$4.log" 2>&1 )
}
value() { grep -a -m1 "^$2=" "$1" 2>/dev/null | cut -d= -f2; }   # value <file> <key>

# bundle <dir> [file to leave out]: the binary is a copy — the directory of the executable is that of the file
# itself, a link would lead back into the tree
bundle() {
    mkdir -p "$1"
    cp "$ROOT/$BIN" "$1/vikings"
    ln -s "$ROOT/DATA.DAT" "$1/DATA.DAT"
    for f in ds_static.bin exe_static.bin vikings_keymap.cfg; do
        [ "$f" = "${2:-}" ] || cp "$ROOT/$f" "$1/$f"
    done
}

for scene in $SCENES; do
    export XDG_CONFIG_HOME="$D/$scene.config"
    case "$scene" in
    elsewhere)
        bundle "$D/bundle"; mkdir -p "$D/elsewhere"
        ( cd "$D/elsewhere" && env $RUN timeout -k 5 300 "$D/bundle/vikings" --max-frames=300 > "$D/elsewhere.log" 2>&1 )
        rc=$?
        if [ $rc -ne 0 ]; then echo "FAIL: elsewhere — the game started from another directory ended with $rc (see $D/elsewhere.log)"; fail=1
        elif ! grep -a -q 'max-frames reached' "$D/elsewhere.log"; then echo "FAIL: elsewhere — the game did not run to its last frame (see $D/elsewhere.log)"; fail=1
        elif grep -a -q 'cannot open ds_static.bin\|exe_static.bin not found' "$D/elsewhere.log"; then
            echo "FAIL: elsewhere — an image beside the binary was not found: $(grep -a -m1 'cannot open ds_static.bin\|exe_static.bin not found' "$D/elsewhere.log" | cut -c1-120)"; fail=1
        elif ! grep -a -q "v2_keymap: loaded .* from '$D/bundle/vikings_keymap.cfg'" "$D/elsewhere.log"; then
            echo "FAIL: elsewhere — the key map beside the binary was not the one loaded: $(grep -a -m1 'v2_keymap:' "$D/elsewhere.log" | cut -c1-140)"; fail=1
        else echo "PASS: elsewhere — started from another directory, the game found its images and its key map beside the binary and ran 300 frames"
        fi
        ;;
    no_ds|no_exe)
        missing=ds_static.bin; [ "$scene" = no_exe ] && missing=exe_static.bin
        bundle "$D/$scene" "$missing"
        ( cd "$D/$scene" && env $RUN timeout -k 5 60 ./vikings --max-frames=300 > "$D/$scene.log" 2>&1 )
        rc=$?
        if [ $rc -ne 1 ]; then echo "FAIL: $scene — without $missing the game ended with $rc, not with 1 (124 = it ran on until the timeout; see $D/$scene.log)"; fail=1
        elif ! grep -a -q "$missing" "$D/$scene.log"; then echo "FAIL: $scene — the exit does not name $missing (see $D/$scene.log)"; fail=1
        elif grep -a -q 'max-frames reached' "$D/$scene.log"; then echo "FAIL: $scene — the game ran its frames without $missing (see $D/$scene.log)"; fail=1
        else echo "PASS: $scene — without $missing the game ends with status 1: $(grep -a -m1 "$missing" "$D/$scene.log" | cut -c1-110)"
        fi
        ;;
    settings_new)
        bundle "$D/$scene"; mkdir -p "$D/$scene.work"
        play $scene "$D/$scene.work" "$D/$scene/vikings"; rc=$?
        cfg="$XDG_CONFIG_HOME/lostvikings/v2_options.cfg"
        if [ $rc -ne 0 ]; then echo "FAIL: $scene — the game ended with $rc (see $D/$scene.log)"; fail=1
        elif [ ! -f "$cfg" ]; then echo "FAIL: $scene — the save made no $cfg (see $D/$scene.log)"; fail=1
        elif [ "$(value "$cfg" parallax)" != 0 ]; then echo "FAIL: $scene — $cfg has parallax=$(value "$cfg" parallax), the menu switched it off"; fail=1
        elif [ -e "$D/$scene.work/v2_options.cfg" ] || [ -e "$D/$scene/v2_options.cfg" ]; then echo "FAIL: $scene — an options file was written into the working directory or beside the binary"; fail=1
        else
            start $scene "$D/$scene.work" "$D/$scene/vikings" .again; rc=$?
            if [ $rc -ne 0 ]; then echo "FAIL: $scene — the second start ended with $rc (see $D/$scene.again.log)"; fail=1
            elif ! grep -a -q "V2-OPTIONS: read from $cfg" "$D/$scene.again.log"; then echo "FAIL: $scene — the second start did not read $cfg (see $D/$scene.again.log)"; fail=1
            else echo "PASS: $scene — with no options file anywhere the save went to the settings directory, and the next start read it"
            fi
        fi
        ;;
    settings_here)
        bundle "$D/$scene"
        printf 'parallax=1\nmusic_volume=40\n' > "$D/$scene/v2_options.cfg"
        play $scene "$D/$scene" ./vikings; rc=$?
        cfg="$D/$scene/v2_options.cfg"
        if [ $rc -ne 0 ]; then echo "FAIL: $scene — the game ended with $rc (see $D/$scene.log)"; fail=1
        elif [ "$(value "$cfg" parallax)" != 0 ] || [ "$(value "$cfg" music_volume)" != 40 ]; then
            echo "FAIL: $scene — the working directory's file has parallax=$(value "$cfg" parallax) music_volume=$(value "$cfg" music_volume); it was read with 1 and 40 and the menu switched the first off"; fail=1
        elif [ -e "$XDG_CONFIG_HOME" ]; then echo "FAIL: $scene — a settings directory was made though the working directory's file can be written"; fail=1
        else echo "PASS: $scene — the working directory's options file was read and written back, no settings directory was made"
        fi
        ;;
    settings_bundle)
        bundle "$D/$scene"; mkdir -p "$D/$scene.work"
        printf 'parallax=1\nmusic_volume=40\n' > "$D/$scene/v2_options.cfg"
        play $scene "$D/$scene.work" "$D/$scene/vikings"; rc=$?
        cfg="$D/$scene/v2_options.cfg"
        if [ $rc -ne 0 ]; then echo "FAIL: $scene — the game ended with $rc (see $D/$scene.log)"; fail=1
        elif ! grep -a -q "V2-OPTIONS: read from $cfg" "$D/$scene.log"; then echo "FAIL: $scene — the file beside the binary was not read (see $D/$scene.log)"; fail=1
        elif [ "$(value "$cfg" parallax)" != 0 ] || [ "$(value "$cfg" music_volume)" != 40 ]; then
            echo "FAIL: $scene — the file beside the binary has parallax=$(value "$cfg" parallax) music_volume=$(value "$cfg" music_volume); it was read with 1 and 40 and the menu switched the first off"; fail=1
        elif [ -e "$XDG_CONFIG_HOME" ] || [ -e "$D/$scene.work/v2_options.cfg" ]; then echo "FAIL: $scene — the options were written somewhere else as well"; fail=1
        else echo "PASS: $scene — started elsewhere, the game read the options file beside the binary and wrote it back there"
        fi
        ;;
    settings_readonly)
        if [ "$(id -u)" = 0 ]; then echo "PASS: $scene — not run by the superuser (no file is closed to it)"; continue; fi
        bundle "$D/$scene"; mkdir -p "$D/$scene.work"
        printf 'parallax=1\nmusic_volume=40\n' > "$D/$scene/v2_options.cfg"; chmod 0444 "$D/$scene/v2_options.cfg"
        play $scene "$D/$scene.work" "$D/$scene/vikings"; rc=$?
        cfg="$XDG_CONFIG_HOME/lostvikings/v2_options.cfg"
        if [ $rc -ne 0 ]; then echo "FAIL: $scene — the game ended with $rc (see $D/$scene.log)"; fail=1
        elif [ "$(value "$cfg" parallax)" != 0 ] || [ "$(value "$cfg" music_volume)" != 40 ]; then
            echo "FAIL: $scene — $cfg has parallax=$(value "$cfg" parallax) music_volume=$(value "$cfg" music_volume): the save of the values read beside the binary (1 and 40, the first switched off) did not come here (see $D/$scene.log)"; fail=1
        elif [ "$(value "$D/$scene/v2_options.cfg" parallax)" != 1 ]; then echo "FAIL: $scene — the file beside the binary was changed"; fail=1
        else
            start $scene "$D/$scene.work" "$D/$scene/vikings" .again; rc=$?
            if [ $rc -ne 0 ]; then echo "FAIL: $scene — the second start ended with $rc (see $D/$scene.again.log)"; fail=1
            elif ! grep -a -q "V2-OPTIONS: read from $cfg" "$D/$scene.again.log"; then echo "FAIL: $scene — the second start read $(grep -a -m1 'V2-OPTIONS: read from' "$D/$scene.again.log" | cut -c1-140), not the player's file"; fail=1
            else echo "PASS: $scene — a file that cannot be written gave the starting values, the save went to the settings directory, and the next start read the player's file"
            fi
        fi
        chmod 0644 "$D/$scene/v2_options.cfg"
        ;;
    roms)
        bundle "$D/$scene"; mkdir -p "$D/$scene.work" "$D/$scene/roms/mt32" "$D/$scene/roms/sc55"
        bad=""
        for snd in 2:sc55 3:mt32; do
            printf 'sound=%s\n' "${snd%%:*}" > "$D/$scene.work/v2_options.cfg"
            ( cd "$D/$scene.work" && env $RUN timeout -k 5 300 "$D/$scene/vikings" --max-frames=120 > "$D/$scene.${snd##*:}.log" 2>&1 ); rc=$?
            if [ $rc -ne 0 ]; then bad="$bad ${snd##*:}: the game ended with $rc;"
            elif ! grep -a -q " in $D/$scene/roms/${snd##*:}" "$D/$scene.${snd##*:}.log"; then bad="$bad ${snd##*:}: the module did not look into the directory beside the binary;"
            fi
        done
        if [ -n "$bad" ]; then echo "FAIL: $scene —$bad (see $D/$scene.*.log)"; fail=1
        else echo "PASS: $scene — started elsewhere, each sound module looked for its ROMs in its directory beside the binary"
        fi
        ;;
    *) echo "FAIL: unknown scene $scene"; fail=1 ;;
    esac
done
if [ $fail = 0 ]; then rm -rf "$D"; echo "bundle_dir_check: all PASS"; else echo "bundle_dir_check: FAIL (stand kept: $D)"; fi
exit $fail
