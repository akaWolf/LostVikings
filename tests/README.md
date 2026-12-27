# HEADLESS Test Infrastructure

Automated correctness testing for Lost Vikings v2 port via headless build that
runs orig (ground truth) + v2 (mirror) in parallel, ловит divergences,
дампит buffers как PPM images.

См. также: `../HEADLESS_MODE_ANALYSIS.md` — архитектурный анализ + design rationale.

---

## Quick Start

```bash
# 1. Build the headless test-mode binary (no SDL display / MIDI; `make` alone is the game)
TEST=1 HEADLESS=1 RELEASE=1 make -j$(nproc)
# → produces vikings_headless (~8.6MB)

# 2. Run smoke test (1 sec, basic sanity)
./tests/smoke.sh
# → PASS: smoke test ...  OR  FAIL: divergence detected (dump path printed)

# 3. Record a curated scenario (test mode, needs DATA.DAT) — see SCENARIOS.md
TEST=1 make -j$(nproc)
./tests/record.sh level0_walk     # play, then quit (Alt+X). Writes replays/level0_walk.inp

# 4. Run all curated scenarios under headless verify
./tests/scenarios.sh
# → PASS/FAIL per replay file

# 4b. Golden end-state channel (direction V, phase-D oracle)
# Every scenarios.sh run also dumps the FINAL shadow-DS named-field snapshot
# (V2_GOLDEN_DUMP → v2_gs_dump_text at the max-frames exit) and compares it
# against tests/golden_states/<name>.txt when that file exists — a mismatch
# is a FAIL with an inline diff head. The catalog is the state oracle that
# survives the verify-scaffolding teardown: "replay N to its frame budget →
# end state == golden".
GOLDEN=update ./tests/scenarios.sh   # (re)take the catalog from a green run
./tests/scenarios.sh                 # normal runs now also check golden

# If DATA.DAT differs from the reference only in SETUP audio settings, each
# scenario first verifies the supplied archive in lockstep. A separate replay
# uses a temporary, checksum-verified reference-settings copy for the existing
# golden comparison. The supplied file is never modified. GOLDEN=update
# requires the exact reference archive; other variants are not normalized.
# The reference replay runs in a temporary working directory, with the keymap,
# options and static images linked from the project root. Other relative files
# are not mirrored; custom configurations relying on them require separate
# validation. The variant's final state is not compared with a variant golden.

# 4c. Teleport save/load (direction V step 2, phase-D tooling)
# Any headless run can snapshot the FULL v2 world at its clean exit:
V2_SAVE_STATE=/tmp/state.bin ./vikings_headless --replay-input=... --max-frames=...
# The game build loads it before the first frame (game thread parked):
V2_LOAD_STATE=/tmp/state.bin ./vikings          # play on from that point
# With BOTH env vars set, the game saves back immediately after loading —
# the file pair must be byte-identical (load/save roundtrip channel; the
# DS block passes through the phase-D serializer in both directions, so
# every save AND load re-proves the typed model).
# v1 limits: AIL/audio state is not captured; input latches reset on load.

# 4d. Run random fuzz (100 seeds, ~10 min)
./tests/fuzz_harness.sh 100

# 5. Run coverage-guided fuzz (long-running, finds rare paths)
python3 tests/fuzz_coverage.py 10000 5000
```

---

## How It Works

**Setup**: Test mode runs the game twice: the original's translation (m2c) and
the engine, each on a memory of its own and in a thread of its own, on the
same keys. The engine runs the very loop the game build runs. The two meet at
places of the original's program — the steps of a frame, every turn of a loop
that waits for a key, the steps of a level's load (`src/sdl/engine/watch.h`,
`V2Place`; the original names them with `v2_orig_at` in
`src/vikings.exe_seg000.cpp`): the original comes first and stands, the engine
runs up to the same place, their worlds are compared, both go on
(`src/sdl/verify/meet.cpp`). They never run at a time, and nothing is compared
with a copy taken earlier.

**Headless build**: skips SDL display + audio (uses SDL dummy drivers).
adlmidi excluded from link (stubbed). Input from replay file (frame-based,
deterministic). Game logic + render + verify run as in test mode.

**Divergence detection**, at every place:
- place — the two have come to the same one
- world — the data segment, the ten blocks of DOS memory, the VGA and the start
  the CRT controller shows it from, the DAC, the counts of the calls: byte for
  byte (`verify/world.cpp`)
- trace, coll-trace — the script machines' instructions since the last place,
  one by one: object, opcode, PC, accumulator, hashes (`verify/vm_trace.cpp`)
- anim-cmd — every animation command of the original replayed by the engine's
  handler on a copy of the original's state; anim-count — how many there were
- sfx — the effects started, by number and object
- sprite-stream — the bytes a sprite is about to be painted from
- picture — at every flip: the picture the game would present, composed from the
  map, the display list and the text, against the page of the VGA the flip shows
  (`verify/picture.cpp`)
- ail-call-parity, opl-stream — a frame's calls into the sound driver and its
  register writes

**On first divergence**: dump both render buffers as PPM, DS bin dumps,
diff text, context.txt → exit code 1.

---

## Scripts

| Script | Purpose | Runtime | When |
|--------|---------|---------|------|
| `twin_check.sh` | A running game is its state and its engine: a second engine of the process, given what the first one was answered by the host, stands where the first one stands. `V2_TWIN=1` makes that second engine — a state, the level's segments, a frame, pages, a shadow VGA a sound driver and the co-op players' words of its own — and runs the game on it too: the entry, and after every frame of the game the same frame, the keys and the other players' pads from a tape of the game's answers (`src/sdl/engine/host.h`), nothing published, the driver on a silent chip. `canon`: every replay of `tests/replays` — the two are compared at the entry and after every frame (the DS, the level's segments, the shadow VGA and DAC, the HUD band, the pages' words, the timbre cache, the engines' own words), and the game's DS hash at every publish is what the replay gives without the twin. `coop`: the three-player replays of `tests/coop`, the same way. `poke`: one bit of the twin's DS is turned (`V2_TWIN_POKE`) and the run must end naming it. | ~8 min | After changes to what a frame reads or stores outside the state and the engine, to the host's functions, to the sound bridge |
| `smoke.sh` | Quick sanity (empty input, 200 frames) | ~1 sec | Every commit |
| `scenarios.sh` | Iterate all `replays/*.inp`, pass/fail each | ~10 sec × N replays | Every PR |
| `test_chunk_fatal.py` | The fatal exits a damaged archive leads to (`VIKINGS_TEST_EXE=./vikings_headless python3 tests/test_chunk_fatal.py`, or the game): a chunk that does not fit its buffer ends the start with the original's text; an entry behind the file's end is no read error to DOS; a timbre bank without the timbre the first music asks for ends in `sub_10DBA` — in test mode both programs have to come there, and their worlds are compared | ~5 s | After changes to the archive's reader or to the ways out (CI, with the replays) |
| `judge_alive.sh` | The canon judge still judges. (1) How much it compared: the `JUDGE-COUNTS` line — a number per sensor (`src/sdl/verify/judge.h`) — of two clean runs (the title chain, a level played by hand) against `tests/judge_counts.txt`; a sensor that a change of the code detached lowers its number while every replay stays green. (2) Whether a difference found still ends a run: one bit planted in the mirror's world (`V2_JUDGE_FAULT=<frame>:<hex address>`: the DS; `@block0`..`@block9` a block, `@dac`, `@vga`; `@15546`, `@strips`, `@anim` at a place of its own) must end the run with the divergence exit through the sensor named — the worlds compared whole for every kind of byte, and, with that one muted (`V2_JUDGE_MUTE`), each sensor behind it. `JUDGE_ALIVE=update` retakes the counts (the reference archive only) | ~1.5 min | After changes to the verification layer or to the places that call it (CI, with the replays) |
| `ailnat_selftest.sh` | The game's sound engine — the C port of the DOS driver — against the driver's own code in the interpreter, function by function: `V2_AILNAT_SELFTEST=1` on the canon binary sweeps every ported function with randomized inputs through both on an identical data image (registers, OPL writes, the whole image); the number of cases is held (3264). The sweeps are the test build's alone (`v2_ail_native_selftest.inc`) | ~5 sec | After changes to `v2_ail_native.cpp` |
| `two_builds_check.sh` | The game is the program test mode judges: a replay gives the same data segment in the two builds, all of its 64K, at every flip (`V2_DSHASH=1`) — the native sound driver's words, the segments and the program's constants with it. `all` runs every replay | ~40 sec | After changes to the engine, the sound driver or the start-up |
| `fuzz_harness.sh [N=100]` | N random-seed sessions | ~30 sec × N | Nightly |
| `fuzz_coverage.py [iter=10000]` | Coverage-guided mutation, B5-driven | Hours | Weekly |
| `quit_chain_check.sh` | The game build's quit to DOS runs the original's loc_10e35 chain: two canon replays (the title's F10, the prompt's "End game"), the state image's [92FF]/[9300] at the exit | ~20 sec | After changes to the exit paths |
| `snes_sound_check.sh` | The console's sound (`SOUND < SNES >`) hears what the scripts ask: the hum of the ship in level 2Dh starts (the console's effect 8Dh) and fades out by the word of opcode D7h; read from the engine's trace (SKIP without `content/`) | ~5 sec | After changes to the sound opcodes or `src/sdl/v2_snes_sound.cpp` |
| `leave_check.sh` | What the game build writes when it ends (`src/sdl/app/leave.h`): the last line of an input recording, `# end-frame <N>`, behind the frame budget and behind SIGTERM; the exit code 0 of a SIGTERM with the console's sound on, whose loader thread nobody joins (SKIP without `content/`) | ~10 sec | After changes to the exit paths, the recorder, the threads |
| `camera_scene_check.sh` | The presenter's own camera (CAMERA SMOOTH) leads and leashes in interactive play only: two canon replays on the game build with `V2_CAMERA_TRACE` — the attract chain (no composition with the presentation camera off the logical one, a demo level scrolled) and a level played by hand (the lead alive) | ~20 sec | After changes to the presenter's camera or to the scene rule |
| `stale_flip_check.sh` | A flip shown late is the flip as it was captured. The game thread publishes a snapshot at every page flip and runs on, the presenter composes the snapshots in its own time: a composition reads its snapshot and nothing of the game's state of the moment. `V2_STALE_PASS=1` composes every flip once more at the flip after it and compares the two frames index for index (`V2-STALE-DIFF` for one that differs, `V2-STALE` the count) — a canon replay through the intro's last scene (800 records on a page), the Prehistoria interlude and the title with the language switched by `V2_TEST_LANGUAGE` and two demo levels loaded; the content scenes need `content/` | ~2 min | After changes to the snapshot, the passes or the page lists |
| `tsan_check.sh` | The game's three threads — the game, the presenter, the audio callback — share no word without a lock, an atomic or a copy handed over with the snapshot: the ThreadSanitizer build (`TSAN=1 make` → `vikings_tsan`) on a canon replay, then on the content pack's title with a scripted controller (`V2_UI_PAD_SCRIPT`) in the options menu and the language switched under way, then on the canon replay's first 1500 frames with the MT-32 world (`sound=3`), which the audio thread builds at the driver's start from the game's DS while the game thread goes on storing into it (no ROM is needed: without one the instance runs unheard) — no report; the second scene needs `content/` | ~3 min | After changes to what the threads share |
| `blocking_loop_check.sh` | A menu left alone waits. The original's blocking loops turn until something answers and count nothing — the inventory (sub_11ba5) and the level's Yes/No prompt (sub_1041c): on the game build, the first level, TAB or ESC at frame 3800 and nothing after it, `V2_DRAIN_LOG`'s `LOOPTICK` lines say that the loop is still turning 10400 frames later, when the run's frame budget ends it | ~30 sec | After changes to the blocking loops of `engine/loop.cpp` |
| `sound_keys_check.sh` | The original's sound hotkeys work in the game: ALT+S switches the effects off and on, ALT+M the music (sub_108c8's XOR of the low byte of ds:0304h and ds:0302h). On the game build, the first level, ALT held and S or M tapped for one frame: the run reaches its last frame and the end state (`V2_GOLDEN_DUMP`) has the tapped key's mute word as 1, the other as 0. (The mirror's XOR went behind the state carrier and the frame's check ended the game.) And a key held down: the game clears the key's byte once it has switched and the keyboard interrupt sets it again at the next make code only — S held for 40 frames switches once, with two typematic repeats (`KR`) three times, and S down before ALT switches once when ALT comes. (The port's keyboard filled the byte from the key's state before every read: a held key switched at every frame.) The canon side of the same keys is the replays `synth_sound_keys` and `synth_sound_keys_held` | ~30 sec | After changes to `v2_audio_tick_108c8`, to the keyboard's bytes (`render.cpp`) or to the carrier's accessors |
| `state_image_check.sh` | A state image (`src/sdl/app/state_image.cpp`: the debug SAVE's file, the lockstep's image, the rewind's slots) is a function of the world and the whole of it. `twice`: a canon replay to its last frame, twice — the pages' records hold nothing where no field stands, and the two images are the same bytes. `fresh` and `content`: the debug SAVE at a UI tick, then a fresh process from that state (`V2_LOAD_STATE`) — its first two frames are the saver's two frames after the save, the DS at every flip and the pixels (the HUD band and the parallax layer were not in the image). `sound`: the content pack's first level with the PC's sound and with the SNES sound world — one image of the game but for the PC driver's own blocks (the SNES world read its chunks through the game's reader, whose stream and ring went into the game's FS segment). `content` and `sound` need `content/` | ~1 min | After changes to the state image, to what the port keeps beside the DS, or to the chunk readers |
| `bundle_dir_check.sh` | The game finds what it ships with from wherever it is started: a bundle directory (the binary — a copy —, `DATA.DAT`, `ds_static.bin`, `exe_static.bin`) and the game started from another, empty directory runs its frames, with the key map that lies beside the binary; a bundle without `ds_static.bin` or without `exe_static.bin` ends at once with status 1 and names the file. (The two images were looked for in the working directory alone, and a game without them went on with an empty data segment.) The settings files' three directories (`src/sdl/app/config_dir.h`), with a scripted controller that switches an option in the menu: with no options file anywhere the save makes the user's settings directory (`$XDG_CONFIG_HOME/lostvikings`, the stand's own) and the next start reads the file in it; a file in the working directory, and one beside the binary of a game started elsewhere, is read and written back; a file beside the binary that cannot be written gives the starting values, the save goes to the settings directory and the next start reads the player's file. The sound modules' ROM directories beside the binary are the ones a game started elsewhere looks into. | ~1 min | After changes to the startup or to where a file is looked for |
| `snes_sfx_map_check.sh` | `tools/assets/snes_sfx_map.json` — the PC → SNES effect map the content pack carries — is what its tool derives: the anim VM's corpus of every canon replay (`V2_ANIM_DUMP`) made with the game build, then `tools/assets/snes_sfx_map.py --anim-dump … --check`. Needs the SNES DE ROM (`roms/LostVikingsDE.sfc` or `LV_SNES_ROM`) and `assets_raw/` | ~2.5 min | After changes to the tool, to the anim VM, or to the canon replays |
| `obj_trace_check.sh` | The per-object script trace (`V2_TRACE_OBJECT`) prints what the VM held: the attract chain on the game build, object slot 0 — every jump's line with the accumulator unchanged, every field one word | ~5 sec | After changes to the executors' macros or to the trace |
| `dump_dir_check.sh` | The dumps the sources name themselves go where `src/sdl/debug/dumps.h` says: the frame snapshot of `V2_LADDER_SNAP` on the game build, the attract chain — in `V2_DUMP_DIR` (with and without a separator at its end, and before `TMPDIR`), in `TMPDIR` without it (`make dump-dir-check`) | ~5 sec | After changes to the dump paths or to the level editor's playtest |
| `cli_check.sh` | The command line is read by a table of keys (`src/sdl/app/cli.h`): `--help`, `--debug-vars` and `--log-channels` print and exit 0 with nothing on stderr; an unknown key, a bare word, a key without the value it takes and one with a value it does not take end the run with the complaint, the usage and exit status 2 before anything starts — and with nothing else on stderr: a start that ran nothing does not write the test builds' exit reports. Any build, no game data (`make cli-check`; `BIN=vikings_headless` for the headless test build) | ~1 sec | After changes to an entry point's keys |
| `log_channels_check.sh` | Every log line of the port is on a channel of `src/sdl/app/log.h`: the first 700 frames of a canon replay on the game build four times — without `V2_LOG` (lines of nine channels are there), under `V2_LOG=none` (nothing is printed but verdicts: a line printed past the channels fails here), `V2_LOG=game` (that channel's lines alone, each a line of the first run) and `V2_LOG=-probe,-render` (`make log-channels-check`) | ~10 sec | After adding a log line or a channel |
| `unit/*.cpp` (`make unit-tests`) | The unit tests of the port's pure parts, one binary (`vikings_unit`: the game's own objects with the tests' main — nothing of the game starts): the command line's table (`app/cli.h`), the LZSS decompressor of the private reads on hand-made streams (literals, references into the untouched ring and across its end, overlapping references, the size that ends a reference in its middle, a stream that ends early, a room too small, the chunk of 64K), the options file's lines (the file's numbers, the defaults of values out of range, the key of an older file), the keymap file (both lookups, write and read back, a file of one's own, no file) the lockstep's batch line (text, read back, what is no batch), the choice `V2_LOG` makes among the log's channels, the word helpers of `engine/words.h` (every value at an odd and at an even address, the signed read, the store's two bytes, the wrap of the offset after FFFF) and the instructions of `engine/x86.h` (each against a model written out bit by bit, over every 16-bit value), the fields of the map cell and of the render word of `engine/tile_words.h` (each against the original's instructions for it, over every 16-bit value), the segment handle of `engine/memory.h` on a world of the tests' own (at every offset of eleven segments the byte and the word the far walk gives, a store seen by the walk, the control block between two allocations, a word at FFFFh, two engines, a segment word a script has overwritten), and the typed state carrier of `v2_gamestate.h` on an image of the tests' own (a bound image fills the members; a store goes into the member and the image and a store into the image alone is found; a word at a computed address reaches the members of its bytes, at FFFFh without a wrap — its high byte goes behind the segment, where a state keeps sixteen bytes: a bound image fills them, a store into the image alone is found there too, a loaded state has them cleared, a copy of a state takes them with the segment; an array's index past its field is the word at that address of the DS, the address 16 bits wide; a state that is its own fields and no image is read and stored by the same names and at the same addresses, and a state copies another of either kind), and the settings files' directories of `app/config_dir.h` (the user's directory for the environment's cases, the order of the directories, a file that can be written before one that cannot, the write back, the settings directory made with its parents when it is first needed, a read-only file left as it was). `./vikings_unit <word>` runs the tests whose name has the word. Needs the game build's objects, no game data | ~1 sec after the build | Every commit (CI, the Linux game job) |
| `content_tools_check.sh` | The console content pack does not depend on where it is built: `build_content.py` in this tree, in its tracked files alone (a fresh checkout) and in `content-tools/` as the release bundles carry it — the same `.compiled/` and `exe_static.bin` from all three, then the bundle's judge on its pack. Needs `DATA.DAT` and the console images (`make content-tools-check`) | ~30 sec | After changes to `tools/assets`, `tools/data` or `content_tools_bundle.sh` |
| `declarations_check.py`, `test_declarations_check.py` | What a module gives the others is declared once, in its header: no source file (the port's or the original's side) declares a name a header of `src/sdl` declares, the port's sources declare nothing they do not define themselves (forward declarations pass), no name sits in two headers. A text scan — no compiler, no game data (`make declarations-check`) | ~5 sec | Every commit (CI) |
| `debug_vars_check.py`, `test_debug_vars_check.py` | The environment variables the sources read and the table `--debug-vars` prints (`src/sdl/debug/vars.cpp`) agree: no source of the port calls `getenv` on its own (the reads go through `debug/vars.h`), every read names its variable and has a row, every row is read, a row's builds are the builds that compile a read — by the Makefile's source lists and the `#if` conditions on `V2_ONLY` / `HEADLESS` around it — and its form agrees with how the value is taken. A text scan — no compiler, no game data (`make debug-vars-check`); the second file is its unit test | ~5 sec | Every commit (CI) |
| `opcode_names_check.py`, `test_opcode_names_check.py` | The script VM's opcode handlers carry the words of the decompiler's table: `OP_IDENT` of `tools/data/lvsd.py` has a word for every opcode 00..D7, the engine's table gives each a handler named `v2_vm_op_<XX>_<word>` (a handler of several opcodes by the first of them), every handler the engine defines is in the table, and the generated executors call no other. A text scan — no compiler, no game data (`make opcode-names-check`); the second file is its unit test | ~5 sec | Every commit (CI) |
| `state_access_check.py`, `test_state_access_check.py` | The engine's functions reach the game's state through `GameState` (`src/sdl/v2_gamestate.h`): no file moved to it (the engine's files with the script VM's, the probes, the co-op, the application's services, the sound bridge, the render passes and the presenter's compositor) takes the DS as a pointer, builds a view of it by hand (`v2gs()` of the game's DS) or addresses its image — a word helper, an index, a bulk store, pointer arithmetic or a local pointer on `g.ds` / `v2_vm_shadow_ds` — or copies or writes it out whole; the places that do are listed in the check with their reasons — a pointer overload of a moved function has a caller that still passes a pointer, and the generated executors name no image. A text scan — no compiler, no game data (`make state-access-check`) | ~1 sec | Every commit (CI) |
| `unused_functions_check.py`, `test_unused_functions_check.py` | Every function of the port has a caller: no function of `src/sdl` (the generated files and the third parties' aside) whose name nobody uses in the port, the runtime or the unit tests; and a `[[maybe_unused]]` one has none, is a replica of the original's code and names the procedure above it. A text scan — no compiler, no game data (`make unused-functions-check`); the second file is its unit test | ~10 sec | Every commit (CI) |
| `test_fnasm.py` | `tools/dev/fnasm.py` — the function-by-function compare of the compiler's output before and after a change that only moves code: what its comparison takes out (the internal-linkage marks of a function that lost `static`, also inside the names of its local statics and lambdas; the numbers of the per-unit initialiser functions; a zero-filled variable as a common symbol or as a block of zeros), what it reports in a class of its own (the same code with its frame slots in another order) and what it must still report (a changed instruction, a function that is gone) | ~1 sec | Every commit (CI unit step) |
| `test_content_tools_bundle.py` | `content-tools/` as shipped is enough for the builder, on a synthetic archive and without game data: its modules load, the pack's judge starts, the judge reads the archive of the pack it judges, the sprite palette rows are matched against the archive's own palette chunks | ~1 sec | Every commit (CI) |

---

## Replay File Format

Frame-based event log. SDL-independent (action names not keycodes).

```
# Comments start with #
# Format: <frame> <KD|KU|KR> <ACTION> [seq]
13 KD SPACE      # press SPACE at frame 13 (the engine's game_frame == 13)
15 KU SPACE      # release at frame 15
21 KD LEFT
45 KU LEFT
100 KD F10       # menu trigger
102 KU F10
```

The optional 4th column (`seq`) is the sub_12352 call number — recordings
made by the current recorder carry it on every event and replay at exact
intra-frame positions. Legacy 3-column files replay on the frame clock.
`KR` (#86) is a typematic repeat of a held key: recorded only for keys the
INT9 [28C] letter channel maps, and replayed as exactly that — the [28C]
note with no edge/latch side effects (mirrors the live event loops, where
everything except the [28C] note is `!repeat`-gated).

**Actions** (game-action names; mapped to SDL keycodes by recorder):
- Movement: `LEFT`, `RIGHT`, `UP`, `DOWN`
- Action: `SPACE`, `RETURN`, `TAB`, `LCTRL`, `RCTRL`, `LALT`, `RALT`
- Letters: `E`, `S`, `D`, `F`, `Q`, `R`, `Y`, `A`, `N`
- Function: `F4`, `F5`, `F6`, `F10`, `ESC`, `M`, `X`, `DEL`
- Numbers: `1`, `2`, `3`
- Debug: `F12` (PGM dump)
- Plus raw single letters/digits (`a`-`z`, `0`-`9`) for password typing —
  the recorder logs any such key even without a keymap entry.

Frame `0` = before any sub_12352 input call has run.

---

## Recording New Scenarios

Record in **test mode** (orig + v2 mirror), so the replay reproduces
bit-for-bit under headless verify. Requires `DATA.DAT` in the repo root.
See `replays/SCENARIOS.md` for the scenario table.

```bash
# 1. Build test mode (orig + v2 mirror)
TEST=1 make -j$(nproc)

# 2. Record — play the scenario, then quit (Alt+X or close window)
./tests/record.sh my_scenario
#   → writes replays/my_scenario.inp  + replays/my_scenario.frames

# 3. Verify it replays clean under headless
TEST=1 HEADLESS=1 RELEASE=1 make -j$(nproc)
./tests/scenarios.sh
# Exit 0 = OK, Exit 1 = divergence found (good — bug to investigate!)

# 4. Commit (auto-picked up by scenarios.sh)
git add tests/replays/my_scenario.inp tests/replays/my_scenario.frames
```

`record.sh` runs test-mode `vikings --record-input=...`. The recorder
is also available directly (`./vikings --record-input=<f>`), plus with
`--debug` if the scenario needs the F4/F5/F6 cheats. The game
(`v2_main.cpp`) records too, but a recording is verified against the
original only in test mode — record there.

**Recommended scenario library** (full list + what each exercises in
`replays/SCENARIOS.md`):
- `empty.inp` — no input baseline ✓ (exists)
- `level0_walk` — walk/scroll the opening level
- `viking_switch` — cycle vikings 1/2/3
- `pause` — F10 pause loop entry/exit
- `inventory` — Tab inventory nav + pickup
- `dialog` — open + scroll + dismiss dialog
- `jump_fall` — gravity / collision
- `item_use` — per-viking action
- `level_transition` — complete level → next level load

---

## Dump Directory Format

On divergence, dump created at `--dump-dir=<path>/diverge_f<N>_<source>/`:

```
diverge_f1_world/
├── context.txt           # Human-readable summary (source, frame, level, addr)
├── ds_orig.bin           # 64KB orig DS dump
├── ds_v2.bin             # 64KB v2 shadow DS dump
├── ds_diff.txt           # ASCII: first 100 byte differences (addr, orig, v2)
├── orig_buffer.ppm       # 320×176 PPM of orig drawBuffer (current page)
├── v2_buffer.ppm         # 320×176 PPM of the engine's `frame.render_buf`
└── diff.ppm              # RED pixels where buffers differ, original elsewhere
```

Plus parent dump dir has `run.log` (full stderr/stdout).

**Sources** (verify mechanism that triggered):
- `world` — the worlds differ; the detail names the place, the first address and
  its two values
- `place` — the original and the engine have come to different places
- `trace`, `coll-trace` — an instruction of a script machine
- `anim-cmd`, `anim-count` — an animation command, their number
- `sfx` — an effect started by one of the two
- `picture` — the composition of a flip differs from the page it shows
- `sprite-stream` — the bytes a sprite is painted from
- `ail-call-parity`, `opl-stream` — the sound driver
- `gs-invariant` — an invariant of the engine's own state
- `SEGFAULT` — process crash (best-effort dump)

**Inspect PPM** (any image viewer):
```bash
feh diverge_f1_world/diff.ppm        # RED = diff pixels
xdg-open diverge_f1_world/orig_buffer.ppm
# Compare side by side: orig_buffer.ppm vs v2_buffer.ppm
```

**Inspect DS binary diff**:
```bash
cmp -l diverge_f1_world/ds_orig.bin diverge_f1_world/ds_v2.bin | head -20
# Or use xxd for hex view
xxd diverge_f1_world/ds_orig.bin > /tmp/orig.hex
xxd diverge_f1_world/ds_v2.bin   > /tmp/v2.hex
diff /tmp/orig.hex /tmp/v2.hex | less
```

---

## Exit Codes

| Code | Meaning | Action |
|------|---------|--------|
| **0** | Clean (replay ran, no divergence) | Test passed |
| **1** | Divergence detected | Investigate dump dir |
| **2** | Setup error (missing replay, etc.) | Fix invocation |
| **3** | Max frames timeout reached | Adjust `--max-frames` or expected |
| **4** | Process crashed (SIGSEGV/SIGBUS/SIGABRT) | Investigate dump + log |

CI template:
```bash
./tests/smoke.sh
case $? in
    0) echo "PASS";;
    1) echo "FAIL: divergence"; exit 1;;
    2|3|4) echo "ERROR: setup/timeout/crash"; exit 2;;
esac
```

---

## CLI Reference

```
./vikings_headless --replay-input=<file> [options]

Required:
  --replay-input=<file>       Recorded input file (frame-based events)

Options:
  --dump-dir=<path>           Output dir for divergence dumps
                              (default: /tmp/headless_<pid>/)
  --max-frames=<N>            Exit cleanly after N frames (default: from env)
  --seed=<N>                  PRNG seed for determinism (default: 0)
  --debug                     Enable F4/F5/F6 debug cheats
```

---

## Coverage-Guided Fuzz Deep Dive (`fuzz_coverage.py`)

**Concept**: Use B5 opcode coverage report to direct fuzz toward rare code paths.

**Algorithm**:
1. Bootstrap: run existing corpus inputs (`tests/replays/*.inp` + `/tmp/headless_corpus/*.inp`)
   to establish baseline coverage (which opcodes execute).
2. Each iteration:
   - Pick random corpus input, mutate (insert/delete/swap/duplicate events)
   - Run through headless, parse B5 coverage report from `run.log`
   - If mutated input executes new opcodes → save to corpus
   - If divergence/crash → save to `/tmp/headless_bugs/`
3. Periodically print stats: coverage growth, corpus size, bugs found

**Target**: 209/216 main VM opcodes never executed in typical gameplay → massive
untested surface. Coverage-guided fuzz progressively reaches into these branches.

**Output**:
- `/tmp/headless_corpus/cov_<timestamp>_<seed>.inp` — inputs that found new coverage
- `/tmp/headless_bugs/cov_bug_<timestamp>_<seed>/` — failing inputs + dump

**Mutation operators**:
- `insert` — add random event at random frame
- `delete` — remove random event
- `swap_frame` — shift event timing ±50 frames
- `change_action` — swap action (LEFT → RIGHT etc.)
- `duplicate` — clone event nearby

**Stop conditions**:
- N iterations completed
- Ctrl-C (corpus + bugs preserved)

---

## Bug Triage Workflow

When fuzz finds divergence:

```bash
# 1. Reproduce locally with exact seed + input
./vikings_headless \
    --replay-input=/tmp/headless_bugs/cov_bug_*/replay.inp \
    --seed=<same-seed-from-dir-name> \
    --dump-dir=/tmp/triage
# Same divergence at same frame → 100% reproducible

# 2. Examine dump
cat /tmp/triage/diverge_*/context.txt
# source: ... frame: ... detail: ...

# 3. Visual diff
feh /tmp/triage/diverge_*/diff.ppm

# 4. DS state diff
head -20 /tmp/triage/diverge_*/ds_diff.txt

# 5. Minimize input (binary search):
# Copy replay, delete second half → re-run, if still fails → smaller
# Iterate until minimal reproducer

# 6. Classify:
#   - trace / coll-trace → the exact instruction (object, opcode, pc)
#   - world → the place before it was clean: what ran between the two places wrote the word
#   - place → a branch one of the two took and the other did not; the log line V2-PARTED names both
#   - sfx → an effect only one of them starts

# 7. Fix root cause OR document expected divergence with --skip pattern
```

---

## Performance Notes

**Headless speed** (no SDL_Delay, no display sync):
- Single empty replay run: ~0.5 sec for 200 frames
- Full level walkthrough (~5000 frames): ~10 sec
- Fuzz harness 100 seeds: ~5-10 min
- Coverage fuzz 10000 iter: ~2-3 hours

**Determinism**:
- Same `--seed` + same input → IDENTICAL output every run
- Verified: rerun seed=42 produces bit-exact same divergence at same frame
- Required for CI: failed test must repro on developer machine

---

## File Layout

```
tests/
├── README.md              # This file
├── smoke.sh               # Tier 0
├── scenarios.sh           # Tier 1
├── fuzz_harness.sh        # Tier 2 (random)
├── fuzz_gen.py            # Random input generator (used by fuzz_harness)
├── fuzz_coverage.py       # Tier 3 (coverage-guided)
└── replays/
    ├── empty.inp          # baseline: no input
    └── <your_scenarios>.inp
```

Implementation source files:
```
src/sdl/headless/
├── headless_main.cpp      # CLI parse + init
├── headless_dump.h        # PPM writer + divergence hook API
├── headless_dump.cpp      # Implementation
└── headless_audio_stub.cpp # AudioPool stubs (no adlmidi)
```

---

## CI Integration

### GitHub Actions example

```yaml
# .github/workflows/headless-tests.yml
name: HEADLESS tests
on: [push, pull_request]
jobs:
  smoke:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4
      - run: sudo apt-get install -y libsdl2-dev
      - run: TEST=1 HEADLESS=1 RELEASE=1 make -j$(nproc)
      - run: ./tests/smoke.sh

  scenarios:
    if: github.event_name == 'pull_request'
    runs-on: ubuntu-latest
    needs: smoke
    steps:
      - uses: actions/checkout@v4
      - run: sudo apt-get install -y libsdl2-dev
      - run: TEST=1 HEADLESS=1 RELEASE=1 make -j$(nproc)
      - run: ./tests/scenarios.sh
      - uses: actions/upload-artifact@v4
        if: failure()
        with:
          name: divergence-dumps
          path: /tmp/headless_scenario_*/
```

### Pre-commit hook

```bash
# .git/hooks/pre-commit
#!/bin/bash
TEST=1 HEADLESS=1 RELEASE=1 make -j$(nproc) > /dev/null 2>&1 || { echo "Build broken"; exit 1; }
./tests/smoke.sh || { echo "Smoke test failed — see /tmp/headless_smoke_*/run.log"; exit 1; }
```

### `git bisect` integration

```bash
# Find which commit broke smoke test
git bisect start
git bisect bad HEAD
git bisect good <known-good-sha>
git bisect run ./tests/smoke.sh
# → identifies regressing commit automatically
```

---

## Math Contract

```
HEADLESS_PASS(input, seed) ⟺ ∀ frame f ∈ [0, max_frames]:
    π_DS(T_orig^f(S₀(seed), input))    ≡ π_DS(T_v2^f(S₀(seed), input))
  ∧ π_render(T_orig^f(S₀(seed), input)) ≡ π_render(T_v2^f(S₀(seed), input))
  ∧ π_audio(T_orig^f(S₀(seed), input))  ≡ π_audio(T_v2^f(S₀(seed), input))

Exit code 0 ⟺ HEADLESS_PASS
```

I.e., headless reduces "is v2 correct for input I" to a decidable property
with shell exit code. See `HEADLESS_MODE_ANALYSIS.md` §3.2 for full formalism.

---

## Troubleshooting

**`vikings_headless: command not found`** → не собран. `TEST=1 HEADLESS=1 RELEASE=1 make -j$(nproc)`.

**`--replay-input is REQUIRED`** → headless всегда нужен replay file. Use `empty.inp` для smoke.

**Smoke test always fails at f=1** → baseline render divergence (known issue,
orig/v2 first-frame mismatch). Investigation needed before fuzz finds new bugs.

**No B5 report in run.log** → divergence fired before any opcodes executed.
Common with f=1 render divergence. Run smaller test scenarios to gather coverage.

**Fuzz finds only same bug repeatedly** → all mutations hit same baseline issue.
Fix baseline first, then fuzz finds new unique bugs.

**Dump dir empty after FAIL** → headless crashed before reaching divergence hook
(SIGSEGV during init). Check `run.log` for backtrace.

---

## Related Docs

- **`../HEADLESS_MODE_ANALYSIS.md`** — full architectural analysis + math
- **`../V2_ONLY_REIMPLEMENTATION_AUDIT.md`** — V2_ONLY divergence sources
- **`../CLAUDE.md`** — project rules (100% bit-exact orig)
