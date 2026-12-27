// vars.cpp — the environment variables the sources read: the table `--debug-vars` prints. One row per variable: its
// name, the form of its value (none: any value turns it on), the builds that read it, what it does. The reads stand
// where they are needed and go through debug/vars.h; tests/debug_vars_check.py holds every row to them — the name,
// the builds (from the Makefile's source lists and the #if conditions around each read) and the form.
// A new variable: its read in the source and its row here, in alphabetical order.
#include <cstdio>
#include <cstring>
#include "debug/vars.h"

namespace {
// A build is one bit: the game or the test build (the original and its mirror in step), each windowed or headless.
// (The names are lower-case: HEADLESS is a macro of the headless builds.)
enum : unsigned { gw = 1, gh = 2, tw = 4, th = 8,
                  all = gw | gh | tw | th, game = gw | gh, test = tw | th, headless = gh | th, windowed = gw | tw };
#if defined(V2_ONLY) && defined(HEADLESS)
const unsigned k_this_build = gh;
const char* const k_this_name = "the game, headless";
#elif defined(V2_ONLY)
const unsigned k_this_build = gw;
const char* const k_this_name = "the game";
#elif defined(HEADLESS)
const unsigned k_this_build = th;
const char* const k_this_name = "the test build, headless";
#else
const unsigned k_this_build = tw;
const char* const k_this_name = "the test build";
#endif

struct Var {
    const char* name;
    const char* form;       // what stands after `=`; empty: the variable is a flag any value turns on
    unsigned builds;
    const char* what;
};

const Var k_vars[] = {
    { "APPDATA", "<dir>", all,
      "on Windows: the account's application data — its directory LostVikings is the settings directory, where the "
      "options file and the key map are looked for behind the working directory and the binary's, and where the "
      "options are written when their file cannot be (src/sdl/app/config_dir.h)" },
    { "FNSELFTEST", "<name>[,<name>...] or all", test,
      "runs the units of the named functions against the original in isolation and exits, without the game" },
    { "FNSELFTEST_FZ_ONLY", "<i>", test,
      "the search units run fuzz case i of the share alone, without the grid and the exhaustive sweeps" },
    { "FNSELFTEST_SHARD", "<i>/<n>", test, "the i-th of n shares of the units' exhaustive sweeps" },
    { "FNTEST", "<name>[,<name>...] or all", test,
      "during a game run the named functions are compared call by call with the original" },
    { "FNTEST_XCHECK", "", test,
      "with FNTEST: each captured call is also run on the original in isolation and checked against the ground "
      "truth" },
    { "FT_FUZZ_SEED", "<n>", test, "overrides the seed of every unit runner (tests/fn_fuzz_guided.sh)" },
    { "FT_NO_FORK", "", test, "the units run the original in the same process, without a fork per case" },
    { "FT_SS_TRACE", "", test, "the units' return routing through the shadow stack (ESC lines)" },
    { "HEADLESS_KEEP_GOING", "", headless, "the first divergence is dumped and the run goes on" },
    { "HOME", "<dir>", all,
      "the account's home directory: its .config/lostvikings — on macOS its Library/Application Support/LostVikings "
      "— is the settings directory when XDG_CONFIG_HOME names none (src/sdl/app/config_dir.h; not read on Windows)" },
    { "NO_AUDIO_WORK", "", windowed, "the audio callback produces silence only" },
    { "TEMP", "<dir>", all,
      "on Windows: the temporary directory of the named dumps when neither V2_DUMP_DIR nor TMP is set (the working "
      "directory without it)" },
    { "TMP", "<dir>", all, "on Windows: the temporary directory the named dumps go to when V2_DUMP_DIR is not set" },
    { "TMPDIR", "<dir>", all,
      "the system's temporary directory, where the named dumps go when V2_DUMP_DIR is not set (/tmp without it; not "
      "read on Windows)" },
    { "V2_10813_LOG", "", all,
      "V2-10813: the state at the entry of the HUD blink gate (pairs with ORIG-10813 of the original's side)" },
    { "V2_115D2_VERBOSE", "", test,
      "the unit of sub_115d2 prints the anatomy of its VGA channel even when the channel is clean" },
    { "V2_11BA5_GATE", "", test,
      "GATE-11BA5: the inputs of the original's sub_11ba5 gate while an input edge is up (40 lines at most)" },
    { "V2_12352_LOG", "", test,
      "the original's sub_12352: every input read with its key words, and the level and edge words it publishes" },
    { "V2_A2_DUMP", "", test,
      "at the first frame with hard differences: both frames as PGM and the raw VGA memory (<dumps>/v2_a2_*), the "
      "pixel-pair histogram and the Y-shift autodetect" },
    { "V2_A2_DUMP_HARD", "<n>", test,
      "with V2_A2_DUMP: the first frame with exactly n hard differences is the one dumped" },
    { "V2_A2_DUMP_HARD_MIN", "<n>", test,
      "with V2_A2_DUMP: the first frame with n hard differences or more is the one dumped" },
    { "V2_A2_WP", "", all,
      "a soft watch on one letter pixel byte of the traced object's page: polled at every phase point, the phase "
      "whose window changed the byte is reported" },
    { "V2_A2_WP_MOFF", "<offset>", all,
      "with V2_A2_WP: watches that exact tile-map word instead of the cell derived from the traced object" },
    { "V2_AILNAT_SELFTEST", "", test,
      "at the driver's boot the native sequencer's self-test runs against the interpreted driver "
      "(tests/ailnat_selftest.sh)" },
    { "V2_AIL_FRAME_TICKS", "1", game,
      "the sound driver ticks by game frames, not by the audio clock: a deterministic register stream" },
    { "V2_AIL_NATIVE", "0", game, "the interpreted sound driver in place of the native sequencer" },
    { "V2_AIL_PCTRACE", "<file>", all, "the interpreted driver's `ip opcode` per step, two million steps at most" },
    { "V2_AIL_TRACE", "", all, "AIL-T: every instruction of the interpreted driver with its registers" },
    { "V2_AIL_TRACE_TICK", "<n>", all,
      "the interpreted driver's full register and data-write log of its n-th tick, to V2_AIL_TRACE_TICKF" },
    { "V2_AIL_TRACE_TICKF", "<file>", all, "the file of V2_AIL_TRACE_TICK (<dumps>/ail_tick.trace)" },
    { "V2_ANIM_DUMP", "<file>", all,
      "the unique (template chunk, offset, command, next offset) of the anim commands executed, rewritten at every "
      "32 new ones: the length oracle of the anim disassembler" },
    { "V2_ASSETS_DIR", "<dir>", all,
      "the asset store: a chunk is read from <dir>/<number>.bin (a tree compiled by tools/assets/assetc.py); one "
      "that is not there comes from DATA.DAT" },
    { "V2_AUDIO_DUMP", "<file>", windowed,
      "the mix as the device gets it: raw signed 16-bit stereo at the obtained rate" },
    { "V2_BLOCK_DIAG", "", all,
      "V2-BLOCK-DIAG at every 60th frame end: the counters of the two threads (which of them is blocked)" },
    { "V2_CAMERA_TRACE", "", all,
      "CAMERA SMOOTH: one V2-CAMERA line per composition (the flip's viewport, the exact logical camera, the "
      "target, the presentation camera, the leash, the step)" },
    { "V2_CC_TRACE", "<id> or all", all,
      "the stream of counted procedure entries in <dumps>/v2_cc_trace.log: one counter by its id, or all (the "
      "golden trace tests/m2_golden_compare.py compares between builds)" },
    { "V2_CHUNK_TRACE", "<file>", all,
      "appends every chunk read to the file: its id, the destination's class and offset, the size, the caller" },
    { "V2_CH_TRACE", "", all,
      "V2-2850A-VMOP: the channel dispatch of the text ops (mode, result, text pointer); in the units, the cases "
      "skipped for the original's undefined behaviour (UBSKIP)" },
    { "V2_CMDQ_LOG", "", all,
      "the command queue: every enqueue of both worlds (CMDQ-<world>), the queue pointers after the VM "
      "(CMDQ-POSTVM) and the text record of each box (V2-TEXT41)" },
    { "V2_CONTENT", "0", game,
      "the content pack beside the executable or in the working directory is not looked for" },
    { "V2_COOP_TRACE", "", all,
      "co-op: the first input reads served per player and word, and every change of the players' input state" },
    { "V2_DILOG", "", all,
      "the VGA offsets the glyph flush computes for the top rows of a text box (30 lines at most)" },
    { "V2_DP_TRAP", "<offset>[,<offset>...]", test,
      "every writer of those VGA memory offsets on the original's side, with a short backtrace (8 offsets at most)" },
    { "V2_DRAIN_LOG", "", all,
      "LOOPTICK at every tick of a blocking loop, and every input event the recorder applies (DRAIN lines)" },
    { "V2_DSHASH", "1 or 2", all,
      "one V2-DSHASH line per publish: the game frame, the publish counter and the FNV-1a hash of the shadow DS; 2 "
      "leaves out what differs between the test build and the game by design" },
    { "V2_DSHASH_DUMP", "<dir>", all,
      "with V2_DSHASH: the whole shadow DS as <dir>/ds_f<frame>_n<publish>.bin at the first publish and at every "
      "publish of the frames of V2_DSHASH_FRAMES" },
    { "V2_DSHASH_FRAMES", "<a>[-<b>][,...]", all, "the game frames V2_DSHASH_DUMP writes" },
    { "V2_DSHASH_MASK", "<hex>[-<hex>][,...]", all, "more DS ranges left out of the V2_DSHASH=2 hash" },
    { "V2_DUMP_DIR", "<dir>", all,
      "<dumps>: the directory of the dumps the sources name themselves (v2_cc_trace.log, ladder_f<frame>.ppm, a "
      "render divergence's pictures, a headless run's dump directory); without it the system's temporary directory" },
    { "V2_EXE_STATIC", "<file>", game, "the static image of the executable in place of exe_static.bin" },
    { "V2_FAST_VSYNC", "1", th, "the original's vsync wait naps 200 microseconds in place of 4 ms" },
    { "V2_FLIPRING", "", all,
      "at a headless run's end the ring of page flips and vsync waits is printed too (it always goes to "
      "<dumps>/v2_flipring_last.txt)" },
    { "V2_FLIPTRACE", "", all,
      "V2-FLIP at every page flip (the vsync counter, the level, the caller) and V2-WAIT at every vsync wait" },
    { "V2_FLIP_CELLS", "<col>,<row>,<w>,<h>", test,
      "with V2_VGA_DUMP: the FS words of those tile cells in each V2-VGADUMP line" },
    { "V2_FLIP_DSDUMP", "<dir>", all,
      "with V2_FLIP_DUMP and V2_FLIP_OBJ: the whole shadow DS of every dumped flip as <dir>/ds_<n>_f<frame>.bin" },
    { "V2_FLIP_DUMP", "<dir>:<from>-<to>", all,
      "the frame published by every flip of the game-frame range as <dir>/flip_<n>_f<frame>.ppm; set to anything, "
      "also V2-DRAWTILES (the path of each level's frames), V2-VPCHUNK (every picture blit) and the raw picture "
      "chunks the game shows" },
    { "V2_FLIP_OBJ", "<slot>[,<slot>...]", all,
      "with V2_FLIP_DUMP, up to 4 slots: V2-FLIPCAM (camera, tile-window origin, DS hash) and V2-FLIPOBJ (the "
      "object's sprite and dirty-rectangle fields) at every dumped flip" },
    { "V2_FRAMESUM", "", all,
      "V2-FRAMESUM at every page flip: a hash of the frame (the two builds' streams compare line for line)" },
    { "V2_FRAME_DELAY_TRACE", "", game,
      "V2-FDELAY per frame: the sleep, the work to the first flip, its average, a miss" },
    { "V2_GENCODE", "0", all,
      "the VM's interpreter loop runs the world scripts in place of the generated executors" },
    { "V2_GOLDEN_DUMP", "<file>", all,
      "at the run's end the golden state (the game state's named fields) goes to the file" },
    { "V2_GS_DUMP_DS", "<file>", all, "with V2_GS_ROUNDTRIP: the shadow DS once, at game frame V2_GS_DUMP_FRAME" },
    { "V2_GS_DUMP_FRAME", "<frame>", all, "the game frame of V2_GS_DUMP_DS and V2_GS_DUMP_TEXT (300)" },
    { "V2_GS_DUMP_TEXT", "<file>", all,
      "with V2_GS_ROUNDTRIP: the game state as named fields, once at game frame V2_GS_DUMP_FRAME" },
    { "V2_GS_EVAC_STRICT", "0", all,
      "a divergence of the state carrier from the DS image is reported and the run goes on (it ends the run "
      "otherwise)" },
    { "V2_GS_IMAGE_REBUILD", "", all,
      "the DS image is rewritten from the state carrier's members at every frame's start, before the carrier check" },
    { "V2_GS_ROUNDTRIP", "1", all,
      "every frame the shadow DS goes through the typed game state and back and must come out byte-identical; a "
      "headless build ends the run on a break" },
    { "V2_HARD_OBJDUMP", "", test,
      "at the first 8 frames with hard differences: the object-trace ring and the object table of both sides" },
    { "V2_INPUT_LOG", "1", all,
      "INPUT at every read of the input words: held, edges, previous, what fed them, and the active viking's "
      "position" },
    { "V2_INT9_LOG", "", all,
      "INT9-DRAIN: the scan code of the letter channel each drain delivers, with its game frame" },
    { "V2_JUDGE_FAULT", "<n>:<hex addr>[@<point>]", test,
      "flips bit 0 of that shadow DS byte at the n-th pass of the named point (frame by default): the judge must "
      "report it (tests/judge_alive.sh)" },
    { "V2_KX_SELFTEST", "", all,
      "the sub-pixel presentation's self-test: every present of the k-times target against the flat frame scaled by "
      "k (the first 20 differing presents, a summary every 100)" },
    { "V2_KX_SELFTEST_DUMP", "<dir>", all,
      "with V2_KX_SELFTEST: the first 6 differing presents as PPM pairs, kx_<n>_f<frame>_got.ppm and _want.ppm" },
    { "V2_LADDER_SNAP", "<frame>[,<frame>...]", all,
      "the render buffer through the DAC as <dumps>/ladder_f<frame>.ppm with the raw indices beside it (.idx), at "
      "each listed game frame and the one after it (32 frames at most)" },
    { "V2_LADDER_TRACE", "", all,
      "the palette cycle's forensics (LADDER lines): requests, the palette path of each vsync, publishes, the "
      "enable mask, rotations, the gate table 93BC, the pixels and the DAC of indices 0x75..0x78" },
    { "V2_LATCH_MARGIN_MS", "<ms>", all, "pins the margin of the presenter's vsync latch" },
    { "V2_LINCMP", "", test,
      "the linear composition buffer against the shadow-VGA page of the same flip, map rows 0..175: one line per "
      "differing flip, V2-LINCMP-SUMMARY at exit" },
    { "V2_LOAD_STATE", "<file>", game, "the game starts from that state snapshot" },
    { "V2_LOG", "<name>[,<name>...]", all,
      "the channels of the log that are written (--log-channels lists them): the named ones alone; -<name> leaves "
      "one out of all; none silences every channel" },
    { "V2_LVX_TRACE", "", all,
      "LVX-TRACE: the camera pin of a level-extension slot and the scroll limits set at a level's load" },
    { "V2_MAP_ROWDUMP", "<frame>[,<row>]", all,
      "one screen row's cells at that game frame (row 11; every row with -1): the visible column, the render-map "
      "cell, the map word and the page's word" },
    { "V2_MIDI_DUMP", "<file.mid>", all, "the driver's MIDI events as a standard MIDI file, written at exit" },
    { "V2_MOTION_TRACE", "", all,
      "MOTION EXACT: the active viking's first sub-sprite at every composition, and every restart of an object's "
      "history" },
    { "V2_MT32_DUMP", "<file.mid>", all,
      "the MT-32 module's MIDI stream, SysEx uploads included, as a standard MIDI file" },
    { "V2_MT32_TRACE", "<text>", all,
      "the MT-32 world's diagnostics (V2-MT32 lines): what the emulated module and its MIDI parser report, the MPU "
      "commands, the driver's boot data, handles and channel tables" },
    { "V2_MVM6", "", test, "the original's opcode trace of object 6 on level 0x2B (20000 lines at most)" },
    { "V2_NATIVE_AIL", "1", all, "read by v2_ail_interp_enabled(), which nothing calls: no effect" },
    { "V2_NEXTLVL_TRACE", "1", all,
      "every VM write into the next-level word (DS_LEVEL_LOAD) with the writing object and its bytecode pc" },
    { "V2_NOPL_LATE", "1", all,
      "the timing of the queued OPL writes against the mixer: a summary line every 1000 audio callbacks" },
    { "V2_NOVSYNC", "1", all, "no real-time pacing: the game runs at CPU speed" },
    { "V2_NO_BG_READOUT", "<n>", all,
      "set: the tile pass without the readout of the background page (the map pass alone); 2: without the page's "
      "words too (the map's tiles alone)" },
    { "V2_NO_PRESENT_VSYNC", "1", all, "the renderer without present vsync: the free-running 15 ms presenter" },
    { "V2_OBJTRACE_DI", "<slot>", all,
      "the object slot the per-object diagnostics follow: the trace ring, the page watch, the compare's per-object "
      "lines" },
    { "V2_OPL_TRACE", "<file>", all,
      "every OPL register write as `<tick> <chip> <reg> <value>`: the sound's verification channel" },
    { "V2_PAGELIST_TRACE", "<hex slot>", all,
      "the page-list records of one object slot: draws, bakes and the slot's sprite fields (V2-PL)" },
    { "V2_PAGELOG", "", test,
      "the page roles, the CRTC offset and the scroll of each compared frame while the map is scrolled (50 lines at "
      "most)" },
    { "V2_PARALLAX", "0", all, "no parallax layers, whatever the option says" },
    { "V2_PC_DUMP", "<file>", all,
      "the unique (template chunk, pc, opcode) triples executed, rewritten at every 32 new ones: the ground truth "
      "of the static walker" },
    { "V2_PHASE_LOG", "1", all,
      "V2-PHASE every 50 frames: the frame counter and the DS words that define the game's phase (for authoring "
      "scenario inputs); set to anything, also PHASE at every phase the frame loop signals" },
    { "V2_PIXWATCH", "<y*320+x>", all,
      "every stage, across all render passes, that changes that pixel of the render buffer (PIXWATCH)" },
    { "V2_PL_CELL_TRACE", "<col>,<row> or <hex offset>", all,
      "every write of one render-map cell on any page (fills, quadrants, span copies) and the words the composition "
      "sees there (V2-PLC)" },
    { "V2_PL_ERASE_TRACE", "<from>-<to>", all,
      "every erase of page-list cells in the game-frame range, with its writer" },
    { "V2_PL_HIST", "<n>", all,
      "once per page, when its draw list reaches n records: the records by slot and kind (V2-PL-HIST)" },
    { "V2_PL_WINGDUMP", "<frame>", all,
      "every record of the shown page that reaches beyond the erased window at that game frame (V2-PLW)" },
    { "V2_PL_WINGSTALE", "1", all,
      "on a wide level, the records with live cells in the visible wing whose object is gone and whose erase "
      "countdown has run out (V2-PLWS, at most 200 lines)" },
    { "V2_PRESENT_DIAG", "", all,
      "once a second the sums of the presented pixel bytes and of the palette (which stage of a black window is "
      "dark)" },
    { "V2_PRESENT_DUMP", "<dir>:<from>-<to>", all,
      "every presented frame of the game-frame range as a PPM in <dir> (what the user saw, present by present)" },
    { "V2_PRESENT_SHOT", "<path.ppm>[:<n>] or <path.ppm>:f<frame>", all,
      "the composed output once, at the n-th present (the first by default) or at the first present from that game "
      "frame" },
    { "V2_PWD_DUMP", "", all, "V2-PWD-TABLE: the password of each of the 37 levels, as the table is loaded" },
    { "V2_PW_TRACE", "1", all,
      "V2-PW: every change of the four password characters and of the selector word; set to anything, also the "
      "characters op D3 verifies" },
    { "V2_RAWTRACE", "<lo>[,<hi>]", test,
      "every write of the original to the VGA memory in game frames lo..hi, as binary records in /tmp/rawtrace.bin" },
    { "V2_RBUF_CMP", "", test,
      "the render buffer without the glyph layer against the original's frame, beside the full compare" },
    { "V2_RENDER_ALT_PAGE", "", test,
      "the original's other pages against the same mirror frame: a page-selection lag or a render divergence (40 "
      "lines at most)" },
    { "V2_RENDER_DIFF_DUMP", "1 or multi", th,
      "set to anything: at a render divergence <dumps>/v2_rdiff_orig.ppm and v2_rdiff_v2.ppm with the commonest "
      "colour pairs; multi: a pair of pictures for each of the first 6 divergent frames too" },
    { "V2_RENDER_DIFF_DUMP_AT", "<n>", th, "the divergence event V2_RENDER_DIFF_DUMP takes (the first)" },
    { "V2_SAVE_STATE", "<file>", all,
      "the full state snapshot at the run's end; with V2_LOAD_STATE, right after the load (a byte round trip)" },
    { "V2_SC55_TRACE", "<text>", all, "the SC-55 world's diagnostics: boot, UART, ring" },
    { "V2_SMOOTH_DUMP", "<dir>", all,
      "SMOOTH forensics in <dir>: flip_log.txt (every flip as the game thread made it), smooth_log.txt (every "
      "interpolated composition) and the first 48 presented frames from game frame 100 (V2_SMOOTH_DUMP_FROM) as PPM" },
    { "V2_SMOOTH_DUMP_FROM", "<frame>", all, "the game frame V2_SMOOTH_DUMP's pictures start at (100)" },
    { "V2_SMOOTH_TIME", "", all, "the presenter's composition cost per present, avg/max ms every 2 s" },
    { "V2_SNAP_WAIT", "<text>", game,
      "the frame shown during the first dialog or viking-switch wait as <dumps>/ladder_wait.ppm (a level's password "
      "box sits in this wait)" },
    { "V2_SNESSND_TRACE", "1", all,
      "the console sound world: every effect request with the id it maps to, and every function the sound manager "
      "issues" },
    { "V2_SPAWN_SWEEP", "<n>", all,
      "above 0: every entry of the level's spawn table is spawned once, one per frame, after each new world "
      "(tests/content_smoke.sh: V2-SPAWN-FAIL, V2-ANIM-RES-MISS, V2-SWEEP)" },
    { "V2_SPC_PORT_LOG", "<file>", all,
      "every write to the console sound engine's ports as `W f<frame> <port> <value>`" },
    { "V2_SPRITE_TRACE", "<file>", all,
      "appends the sprites in use to the file (S <offset> <type> <strips> per draw, T <chunk> <offset> <size> per "
      "sprite bank loaded): the map for slicing sprites offline" },
    { "V2_SPR_TRACE", "<from>-<to>", all,
      "every sprite draw (V2-SPRDRAW) and every entry of the sprite layer with its gates (V2-SPRPASS) in the "
      "game-frame range" },
    { "V2_STALE_DUMP", "<dir>", game,
      "with V2_STALE_PASS: the two frames of each flip V2-STALE-DIFF names, stale_f<frame>_{then,now}.{ppm,bin}" },
    { "V2_STALE_PASS", "1", game,
      "before each flip is captured, the snapshot of the flip before it is composed once more on the game thread (a "
      "composition must leave the game's state alone: tests/locale_box.sh) and compared with the frame it gave at its "
      "capture: V2-STALE-DIFF for each that differs, V2-STALE the count" },
    { "V2_START_LEVEL", "<level>", all,
      "once, at game frame 2, that level is requested as a transition would request it" },
    { "V2_START_PREV", "<level>", all,
      "with V2_START_LEVEL: the level the jump comes from, which the scene scripts dispatch on" },
    { "V2_TEST_GAMEOVER", "<frame>", all,
      "raises the all-dead flag at that game frame: the real game-over path without playing it" },
    { "V2_TEST_LANGUAGE", "<frame>:<code>[,<frame>:<code>...]", all,
      "sets the LANGUAGE option to that language's bank (en: none) at those game frames, as the options menu "
      "would — the game running on, where the menu holds it" },
    { "V2_TEST_SOUND_MODE", "<frame>:<mode>", all,
      "sets the SOUND option to mode 0..3 at that game frame, as the options menu would" },
    { "V2_TICKDBG", "", all, "TICKDBG once per 1000 pumps of the sound tick: the pump, frame and tick counters" },
    { "V2_TITLE_DBG", "", windowed, "TITLE-SET at every change of the window's title" },
    { "V2_TRACE_LEN_LOG", "", test, "TRACE-LEN at every compared frame: the lengths of the two VM traces" },
    { "V2_TRACE_OBJECT", "<hex slot>", all,
      "the traced object: one line per VM instruction of the object in that slot" },
    { "V2_TWIN", "1", game,
      "a second engine of the process runs the same game beside the game's own, given what the host answered the "
      "game; the two are compared at the entry and after every frame (V2-TWIN): the test of the engine as an "
      "instance" },
    { "V2_TWIN_POKE", "<n>", game,
      "with V2_TWIN: after the twin's n-th frame one bit of its DS is turned, and the comparison must end the run "
      "(tests/twin_check.sh)" },
    { "V2_UI_BOXSHOT", "<dir>", all,
      "the indexed frame with the glyph layer as <dir>/uibox_<n>.ppm each time the text box changes while non-empty "
      "(the game thread's passes, up to 16 shots)" },
    { "V2_UI_PAD_SCRIPT", "<file>", game,
      "a scripted controller on a virtual joystick: lines `<frame> btn <button> 1|0` and `<frame> axis <axis> "
      "<value>`, applied when the game frame is reached" },
    { "V2_UI_SHOT", "<path.ppm>", all, "the presented frame once while the options menu is open" },
    { "V2_UI_TEST", "<n>", all, "the options menu opens by itself after n presented frames" },
    { "V2_UI_TESTLOAD", "<tick>[:<slot>]", all,
      "the debug load of v2_save_<slot>.state requested at that tick (slot 1 by default)" },
    { "V2_UI_TESTREWIND", "<tick>", all, "holds the rewind for 100 ticks from that tick of the UI service" },
    { "V2_UI_TESTSAVE", "<tick>[:<slot>]", all,
      "the debug save of v2_save_<slot>.state requested at that tick (slot 1 by default)" },
    { "V2_UI_TRACE", "", all,
      "every controller event and what became of it (V2-PAD-EV) and the menu's handling of it" },
    { "V2_VGAPARITY", "", all,
      "VGAPARITY: the byte parity of the shadow VGA against the original's VGA memory at every compared frame, and "
      "the marks of the mirror's tile rows and scroll movers" },
    { "V2_VGAPARITY_DUMP", "<n>", all,
      "once the shadow VGA differs from the original's in n covered bytes or more, the differing addresses go to "
      "<dumps>/v2_vga_diffs.txt; 0 rewrites the file at every check" },
    { "V2_VGAW_TRAP", "<addr>", all,
      "the writers of one shadow-VGA byte address, with return addresses: VGAW-TRAP (first 12 writes) and SPAN-TRAP "
      "(first 40 span copies over it)" },
    { "V2_VGA_DUMP", "<dir>:<from>-<to>", test,
      "the whole shadow VGA at every flip of the game-frame range as <dir>/vga_<n>_f<frame>.bin, the original's VGA "
      "memory beside it, and a V2-VGADUMP line with the page roles and the CRTC start" },
    { "V2_VGA_PIXTRAP", "<x>,<y>,<frame>[,<page hex>]", all,
      "at every flip of that game frame arms V2_VGAW_TRAP with the shadow-VGA byte of screen pixel (x, y) of the "
      "page shown (with a page: only the flips showing it)" },
    { "V2_VIEW_W", "<px>", game, "forces the view width (the wide canon: tests/wide_canon.sh)" },
    { "V2_VIK_DBG", "1, 2 or 3", all,
      "VIKDBG: 1 = the game mode at a level's start, every spawn with its outcome, and the viking slots every 16 "
      "frames; 2 = the slots line alone, every frame; 3 = that line with every slot of the object table" },
    { "V2_VOL_TRACE", "1", all,
      "V2-VOL: every volume the options push to the sound worlds, and the music's volume at a track's start" },
    { "V2_VSYNC_HZ", "<hz>", all, "pins the refresh rate the vsync divider and SMOOTH AUTO decide by" },
    { "V2_WINDOW_SIZE", "<W>x<H>", all, "the window's size (320x200 at least)" },
    { "V2_WP_DS", "<hex offset>", all,
      "arms the hardware watchpoint on a byte of the original's DS at the first frame (Linux)" },
    { "V2_WP_LIN", "<offset>", test,
      "arms the hardware watchpoint on a byte of the original's memory from the process's start (Linux)" },
    { "V2_WP_MEMBER_RT0354", "<text>", all,
      "arms the hardware watchpoint on the state carrier's byte rt_0354[2] before main() (Linux)" },
    { "V2_WP_SHADOW", "<hex offset>", all,
      "arms the hardware watchpoint on a shadow DS byte at the first frame (Linux)" },
    { "V2_WP_SHADOW_EARLY", "<hex offset>", all,
      "arms the hardware watchpoint on a shadow DS byte before main(), for the writers of the start (Linux)" },
    { "V2_WP_VERBOSE", "", all, "HW-WP-S: every sample of the hardware watchpoint (Linux)" },
    { "XDG_CONFIG_HOME", "<dir>", all,
      "an absolute path: its directory lostvikings is the settings directory, where the options file and the key map "
      "are looked for behind the working directory and the binary's, and where the options are written when their "
      "file cannot be (src/sdl/app/config_dir.h; Linux and the other Unixes)" },
};

// A description on lines of at most `width` characters, each after `indent` spaces.
void print_wrapped(const char* text, int indent, int width) {
    while (*text) {
        int len = (int)strlen(text);
        if (len > width) {
            len = width;
            while (len > 0 && text[len] != ' ') len--;
            if (len == 0) { len = width; while (text[len] && text[len] != ' ') len++; }   // a word longer than a line stays whole
        }
        printf("%*s%.*s\n", indent, "", len, text);
        text += len;
        while (*text == ' ') text++;
    }
}
}  // namespace

bool dbg::list_if_asked(int argc, char** argv) {
    bool asked = false;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--debug-vars") == 0) asked = true;
    if (!asked) return false;
    printf("The environment variables of this build (%s). A name without a value: any value turns it on.\n"
           "<dumps> is the directory V2_DUMP_DIR names, without it the system's temporary directory.\n\n", k_this_name);
    for (const Var& v : k_vars) {
        if (!(v.builds & k_this_build)) continue;
        printf("%s%s%s\n", v.name, v.form[0] ? "=" : "", v.form);
        print_wrapped(v.what, 4, 96);
    }
    return true;
}
