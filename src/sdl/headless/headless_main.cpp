// HEADLESS main initialization — CLI parsing, env setup, hook installation.
//
// Called from test mode main() (asm.cpp) when -DHEADLESS is set.
// Strategy: keep SDL linked but use dummy video/audio drivers so no real
// display/audio device needed. CI machines without X server / sound card
// can run this binary.
//
// The headless test build's command line is the table below (k_keys; app/cli.h): --replay-input=<file> is
// required, an argument outside the table ends the run with the usage.

#include "../v2_midi.h"   // UX stage 11: V2_MIDI_DUMP is written before the _exit paths
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#ifndef _WIN32
#include <unistd.h>   // _exit
#ifdef FT_COV_BUILD
extern "C" void __gcov_dump(void);   // libgcov: flush counters before _exit
#endif
#endif
#include "engine/engine.h"
#include "headless_dump.h"
#include "../v2_input_recorder.h"
#include "../v2_net.h"   // UX stage 8 step 3: close the lockstep sockets before the _exit below
#include "../v2_keymap.h"
#include "headless_main.h"
#include "../app/cli.h"
#include "../app/config_dir.h"
#include "../app/log.h"
#include "../v2_main.h"   // g_debug_mode
#include "../v2_fn_test.h"
#include "../v2_gamestate.h"
#include "../debug/probes.h"
#include "../engine/loop.h"
#include "../engine/watch.h"
#ifndef V2_ONLY
#include "../verify/sfx_audit.h"   // v2_exit_reports_off: the test build's exit reports
#endif

// (direction V) golden end-state snapshot: the named-field text dump of the
// final shadow DS. Called from EVERY clean exit path — the max-frames exit
// below and the v2 quit-path _exit(0) sites in engine/startup.cpp (F10/ALT+X quit
// scenarios end there, not here). Idempotent: first call wins, so a quit
// dump is not overwritten by a later max-frames dump. The per-scenario
// exit point is deterministic, so this IS the checkpoint the
// tests/golden_states/ catalog compares against — the phase-D oracle that
// survives the verify-scaffolding teardown.
// headless_golden_dump moved to v2_gamestate.cpp (declared in v2_gamestate.h) — common to all builds
// (V2_ONLY gencode/soak binaries need the same clean-exit snapshots).

// Globals controlling headless behavior (referenced from verify hooks etc.)
const char* g_headless_replay_input = nullptr;
const char* g_headless_dump_dir = nullptr;
const char* g_headless_keymap = nullptr;
int g_headless_max_frames = 10000;
int g_headless_seed = 0;
std::atomic<int> g_headless_replay_exhausted_frame{-1};  // frame when queue ran out

namespace {
// The keys of the headless test build (the headless game reads its own: v2_main.cpp).
const CliKey k_keys[] = {
    cli_text("--replay-input", "<file>", &g_headless_replay_input, "REQUIRED: the .inp log that drives the input"),
    cli_text("--dump-dir", "<dir>", &g_headless_dump_dir, "where a divergence dump goes (headless_<pid> among the dumps by default)"),
    cli_number("--max-frames", "<n>", &g_headless_max_frames, "exit cleanly after n game frames (10000 by default)"),
    cli_number("--seed", "<n>", &g_headless_seed, "the PRNG seed (0 by default)"),
    cli_text("--keymap", "<file>", &g_headless_keymap, "the keymap to load (vikings_keymap.cfg by default)"),
    cli_flag("--debug", &g_debug_mode, "the original's debug keys (F4; F5 / F6: the previous / next level)"),
    cli_seen("--debug-vars", "print the environment variables this build reads, and exit"),
    cli_seen("--log-channels", "print the channels of the log (V2_LOG), and exit"),
};
const int k_n_keys = (int)(sizeof k_keys / sizeof k_keys[0]);
}

void headless_init(int argc, char* argv[]) {
    // A start that ends here has run nothing: the usage — with the complaint, if there is one — is all it prints,
    // the exit reports of a test-mode run are not written (verify/sfx_audit.h).
    const CliResult parsed = cli_parse(argc, argv, k_keys, k_n_keys);
    if (parsed != CLI_OK) {
#ifndef V2_ONLY
        v2_exit_reports_off();
#endif
        exit(parsed == CLI_HELP ? 0 : 2);
    }

    if (!g_headless_replay_input) {
        fprintf(stderr, "HEADLESS: --replay-input=<file> is REQUIRED\n");
        cli_usage(stderr, k_keys, k_n_keys, "vikings_headless");
#ifndef V2_ONLY
        v2_exit_reports_off();
#endif
        exit(2);
    }

    // Force SDL to use dummy drivers — no display/audio needed for headless.
    // Done BEFORE any SDL_Init call (env vars consulted at init time).
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("SDL_AUDIODRIVER", "dummy", 1);

    // Init dump system + signal handler
    headless_dump_init(g_headless_dump_dir);
    headless_install_sigsegv_handler();

    // Keymap before recorder (recorder consults v2_keymap for action lookup): the named file, or the player's
    // vikings_keymap.cfg by the settings' lookup (app/config_dir.h).
    v2_keymap_load_from_settings(g_headless_keymap);

    // Init input recorder — strict mode (CI: no human input ever)
    v2_input_recorder_init(nullptr, g_headless_replay_input, /*strict=*/1);

    v2_log(Log::Main, "HEADLESS: initialized. replay=%s max_frames=%d seed=%d\n",
            g_headless_replay_input, g_headless_max_frames, g_headless_seed);
}

// Called from game loop to enforce max-frames timeout.
// Returns true if exit condition met.
int headless_check_exit(void) {
    if (g_engine.game_frame >= g_headless_max_frames) {
        v2_log(Log::Main, "HEADLESS: max-frames=%d reached, exiting cleanly\n",
                g_headless_max_frames);
        // Final reports: SFX audit + opcode coverage + PSNAP summary (the listeners of
        // v2_watch_final_reports: the audit and the summary are test mode's) +
        // render-diff summary (non-critical render divergences accumulated).
        v2_watch_final_reports();
        headless_dump_render_diff_summary();
        v2_flipring_dump();  // probe
        headless_golden_dump();
#ifndef V2_ONLY
        v2_fntest_report();   // fn-test infra is not part of the V2_ONLY build
#endif
        v2_net_shutdown();    // UX stage 8 step 3: the peers see the close, the summary line lands (no-op without a game)
        v2_midi_shutdown();   // UX stage 11: V2_MIDI_DUMP
        fflush(stdout); fflush(stderr);
        // COV_SEG000 builds: flush gcov counters before the atexit-skipping
        // _exit — replays feed the merged coverage profile (step 1).
        // (a block-scope weak declaration silently dropped the attribute and
        // the call never flushed — hence the honest ifdef)
#ifdef FT_COV_BUILD
        __gcov_dump();
#endif
        _exit(0);
    }
    return 0;
}
