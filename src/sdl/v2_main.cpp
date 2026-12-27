// V2_ONLY entry point — replaces orig m2c main entry.
// No m2c-decompiled code is linked. v2 phase functions handle game on shadow DS.

// (VI.4) Windows: SDL2 renames main to SDL_main and expects its own WinMain
// bootstrap; the test-mode entry (asm.cpp) never includes SDL.h before
// main so it dodges this — V2_ONLY must opt out explicitly.
#define SDL_MAIN_HANDLED
#include "v2_midi.h"   // UX stage 11: V2_MIDI_DUMP is written before the _exit paths
#include "v2_sc55.h"   // UX stage 11: the SC-55 module boots before the game thread starts
#include "v2_mt32.h"   // UX stage 11: the MT-32 world (chunks, Munt) comes up before the game thread starts
#include "v2_ui.h"     // v2_options
#include <SDL2/SDL.h>
#include "v2_timing.h"
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "v2_input_recorder.h"
#include "v2_keymap.h"
#include "v2_coop.h"          // UX stage 8: --coop=N
#include "v2_net.h"           // UX stage 8 step 3: --host / --join / --delay
#include "v2_gamestate.h"   // stage 4 II.c: evac refresh after teleport load
#include "presenter.h"   // V2_EXE_STATIC_SIZE
#include <csignal>
#include "v2_main.h"
#include "headless/headless_main.h"
#include "audio_device.h"
#include "render.h"
#include "v2_assets.h"
#include "app/cli.h"
#include "app/config_dir.h"
#include "app/log.h"
#include "app/lvx.h"
#include "app/state_image.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/resources.h"   // v2_open_shipped
#include "engine/startup.h"
#include "v2_render_funcs.h"
#include "debug/vars.h"
#ifdef _WIN32
// The console's output code page (main): SetConsoleOutputCP, and GetConsoleMode/GetStdHandle for the test
// whether the log reaches a console at all. WIN32_LEAN_AND_MEAN leaves out the halves of <windows.h> nothing
// here uses (winsock.h, ole2.h, shellapi.h, mmsystem.h, ...) and with them a third of the macro record the
// -ggdb3 build writes into the object (.debug_macro of v2_main.o: 1169 KB against 1557 KB with the full
// header, 506 KB without it). NOMINMAX is not needed: libstdc++'s os_defines.h for the mingw target defines
// it already, so <windows.h> never defines min/max in a C++ unit here (a second definition only draws a warning).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>  // SetConsoleOutputCP
#else
#include <unistd.h>   // _exit (glibc pulls it in through other headers, other libcs do not)
#endif

namespace {
void sigint_handler(int) {
    need_quit = true;
}
}  // namespace

// Stubs for missing m2c globals (referenced by the engine / render.cpp etc).
namespace m2c {
    struct _STATE {};
    static _STATE _the_state;
    _STATE* k_state = &_the_state;
}

namespace {
// Static EXE data: exe_static.bin is dumped from test-mode m2c::m[0..0x29F00]
// after the C++ Initializer in vikings.exe.cpp populates it. Without this data,
// seg001 text/menu region (+0x9480) is zero, sub_12529 reads width=0, sub_12388
// LOOPs cx=0xFFFE = 65k iterations → hang.
// V2_EXE_STATIC_SIZE comes from v2_render_funcs.h (shared with v2_resolve_segment's
// V2_ONLY fallback classifier).
uint8_t v2_m2c_buf[0x100000] = {0};

// The console content pack (the SNES / Genesis material of the UX plan —
// tools/assets/build_content.py, `make content`): a content/ directory with
// .compiled/ and exe_static.bin, beside the executable or in the working
// directory, is the asset store when neither V2_ASSETS_DIR nor V2_EXE_STATIC
// is set; either variable keeps precedence and disables the lookup for both
// (the store and the image must come from one tree). V2_CONTENT=0 turns the
// lookup off — the A/B benches of tests/ run the canon content from the repo
// root, where content/ may sit.
std::string g_content_dir;

bool v2_content_dir_ok(const std::string& dir) {
    FILE* a = fopen((dir + "/.compiled/0000.bin").c_str(), "rb");
    FILE* b = fopen((dir + "/exe_static.bin").c_str(), "rb");
    if (a) fclose(a);
    if (b) fclose(b);
    return a && b;
}

void v2_find_content() {
    if (dbg::has_value("V2_ASSETS_DIR") || dbg::has_value("V2_EXE_STATIC")) return;
    if (dbg::is_zero("V2_CONTENT")) return;
    std::vector<std::string> cands;
    cands.push_back("content");
    char* base = SDL_GetBasePath();
    if (base) { cands.push_back(std::string(base) + "content"); SDL_free(base); }
    for (const std::string& d : cands) {
        if (v2_content_dir_ok(d)) { g_content_dir = d; break; }
    }
    if (g_content_dir.empty()) return;
    v2_assets_set_dir((g_content_dir + "/.compiled").c_str());
    v2_log_out(Log::Main, "console content pack %s (V2_CONTENT=0 plays the archive as is)\n",
           g_content_dir.c_str());
}

void v2_load_static_data() {
    // V2_EXE_STATIC: alternate image path (the dialog texts
    // live in seg001 of this image; the editor plays patched copies);
    // else the content pack's image, else exe_static.bin of the working directory or, when it is not there,
    // of the executable's (engine/resources.h v2_open_shipped).
    const char* p = dbg::var("V2_EXE_STATIC");
    std::string path = (p && *p) ? std::string(p)
                     : !g_content_dir.empty() ? g_content_dir + "/exe_static.bin"
                     : std::string("exe_static.bin");
    FILE* f = ((p && *p) || !g_content_dir.empty()) ? fopen(path.c_str(), "rb") : v2_open_shipped("exe_static.bin", &path);
    if (!f) {
        // Without the image the text segment is zero and the text renderer does not end (see above): the game
        // used to say so and go on.
        char text[1024];
        snprintf(text, sizeof text,
            "exe_static.bin not found (looked for %s%s).\n"
            "The file ships with the game — the repository root, a release bundle, the content pack — and is "
            "read from the directory the game is started from or from beside the vikings binary "
            "(V2_EXE_STATIC=<file> names another). A test-mode build writes it anew: `TEST=1 make`, then one "
            "run of ./vikings in this directory.",
            path.c_str(), ((p && *p) || !g_content_dir.empty()) ? "" : ", there and beside the binary");
        v2_port_fatal(text);
    }
    size_t n = fread(v2_m2c_buf, 1, V2_EXE_STATIC_SIZE, f);
    // LVX1 trailer (extra level slots + their passwords) — it sits
    // PAST the 0x29F00 image, so it must be read separately (the fread
    // above stops exactly at the image size). Absent -> tn == 0 -> no-op.
    uint8_t lvx_tail[4096];
    size_t tn = fread(lvx_tail, 1, sizeof(lvx_tail), f);
    fclose(f);
    if (tn) v2_lvx_load(lvx_tail, (uint32_t)tn);
    else    v2_lvx_load(v2_m2c_buf, (uint32_t)n);
    v2_log_out(Log::Main, "V2_ONLY: loaded %zu bytes from %s (seg001 sample @0x9480: "
           "%02X %02X %02X %02X)\n",
           n, path.c_str(), v2_m2c_buf[0x9480], v2_m2c_buf[0x9481], v2_m2c_buf[0x9482], v2_m2c_buf[0x9483]);
}
}  // namespace

// --debug CLI flag: enable orig debug-build cheats (F4 INT 3, F5/F6 level cheats).
// Mirrors orig DOS conditional gated by word_286E2 (ds:0x202) being non-zero.
bool g_debug_mode = false;

// №59: --max-frames limit for plain V2_ONLY builds (0 = unlimited). The
// HEADLESS hook keeps its own enforcement; this one stops the main loop.
int g_v2only_max_frames = 0;   // read by the frame-boundary stop (engine/loop.cpp) and the presenter's fallback (presenter.cpp)


#if defined(V2_ONLY) && !defined(HEADLESS)
// The windowed game build's clean exit from the GAME thread: the golden dump, the MIDI
// dump, the flushes, _exit. Reached at the --max-frames frame boundary (v2_phase_post_flip3
// and v2_blocking_loop_tick — the same points as the headless builds' headless_check_exit,
// so a replay's tail is the same every run) and from the v2_nopl_pump choke on need_quit.
void v2_only_clean_exit(const char* why) {
    v2_log(Log::Main, "V2_ONLY: %s reached in the game thread (frame %d), exiting cleanly\n", why, g_engine.game_frame);
    headless_golden_dump();
    v2_midi_shutdown();   // UX stage 11: V2_MIDI_DUMP (_exit skips atexit)
    fflush(stdout); fflush(stderr);
    _exit(0);
}
#endif

int main(int argc, char* argv[]) {
#ifdef _WIN32
    // The Windows game build is a console program (-mconsole: the Makefile's choice over SDL2main's WinMain),
    // so the log goes to a console window — the one the game is started from, or its own for a double-clicked
    // exe. A console decodes what is written to it by its output code page, by default the system's OEM page
    // (437 on an English Windows, 850, 866), while the engine's string literals are UTF-8: the em dash E2 80 94
    // showed as `ΓÇö` (437), the arrows and the ± of the log likewise; 65001 makes the console decode UTF-8.
    // The page is the console's property, not the process's — a console the game was started from keeps it
    // after the game exits, as after `chcp 65001`; the console of a double-clicked exe closes with the game —
    // so it is changed only when the log actually reaches a console: GetConsoleMode succeeds on a console
    // handle alone and fails on a file, a pipe or no handle at all (`vikings.exe > log.txt` with the errors
    // still on the window sets it as before; both streams redirected leave the window as it was — the bytes
    // in the file are UTF-8 either way).
    {
        DWORD con_mode;
        if (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &con_mode) || GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &con_mode))
            SetConsoleOutputCP(CP_UTF8); // output code page to UTF-8
    }
#endif
    // --debug-vars: the environment variables this build reads (debug/vars.cpp) — and nothing else is done
    if (dbg::list_if_asked(argc, argv)) return 0;
    if (v2_log_list_if_asked(argc, argv)) return 0;   // --log-channels: the log's channels (app/log.cpp)
    // The command line (app/cli.h): the keys this build takes, read before anything starts; an argument outside
    // the table ends the run with the usage.
    const char* record_input = nullptr;
    const char* replay_input = nullptr;
    const char* keymap_path  = nullptr;
    bool strict_replay = false;
    int net_host_port = 0;            // UX stage 8 step 3: --host=PORT (with --coop=N)
    const char* net_join = nullptr;   //                    --join=HOST[:PORT]
    int net_delay = -1;               //                    --delay=N reads (default 2; alone = the solo lockstep)
    int net_lobby = -1;               //                    --lobby=K: the host starts once K clients are in (default all; the rest join the running game)
    {
        const CliKey keys[] = {
            cli_flag("--debug", &g_debug_mode, "the original's debug keys (F4; F5 / F6: the previous / next level) and the F1 menu's debug tools"),
            cli_text("--record-input", "<file>", &record_input, "record the input to a frame-based .inp log"),
            cli_text("--replay-input", "<file>", &replay_input, "replay an .inp log in place of the live input"),
            cli_flag("--replay-strict", &strict_replay, "no live input even after the replay's end"),
            cli_text("--keymap", "<file>", &keymap_path, "the keymap to load (vikings_keymap.cfg by default)"),
            // UX stage 8: 2 or 3 players in one game (v2_coop.h); 1 = the original
            cli_call("--coop", "<players>", [](const char* v) {
                v2_coop_set_players(atoi(v));
                v2_log(Log::Main, "[v2_main] --coop: %d players\n", atoi(v));
            }, "2 or 3 players in one game"),
            cli_number("--host", "<port>", &net_host_port, "host a network game on that port (with --coop)"),
            cli_text("--join", "<host>[:<port>]", &net_join, "join a network game"),
            cli_number("--delay", "<reads>", &net_delay, "the lockstep's input delay, 1..8 reads (2 by default; alone: the solo lockstep)"),
            cli_number("--lobby", "<clients>", &net_lobby, "the host starts once that many clients are in (all by default)"),
            // UX stage 8 step 2: the player this client presents (1..3; the
            // camera and the badge); step 3's lobby sets it from the host
            cli_call("--player", "<n>", [](const char* v) {
                int pl = atoi(v);
                g_v2_local_player = (pl < 1) ? 0 : (pl > V2_COOP_MAX) ? V2_COOP_MAX - 1 : pl - 1;
                v2_log(Log::Main, "[v2_main] --player: this client is player %d\n", g_v2_local_player + 1);
            }, "the player this client presents, 1..3"),
            // №59: parsed in ALL V2_ONLY builds (used to be HEADLESS-only —
            // a plain V2_ONLY replay silently ignored the limit and ran on).
            cli_call("--max-frames", "<n>", [](const char* v) {
                g_v2only_max_frames = atoi(v);
#ifdef HEADLESS
                g_headless_max_frames = g_v2only_max_frames;
#endif
            }, "exit cleanly after n game frames (0: no limit)"),
#ifdef HEADLESS
            cli_text("--dump-dir", "<dir>", &g_headless_dump_dir, "where a headless run's dumps go"),
#endif
            cli_seen("--debug-vars", "print the environment variables this build reads, and exit"),
            cli_seen("--log-channels", "print the channels of the log (V2_LOG), and exit"),
        };
        const CliResult parsed = cli_parse(argc, argv, keys, (int)(sizeof keys / sizeof keys[0]));
        if (parsed != CLI_OK) return parsed == CLI_HELP ? 0 : 2;
    }
    if (g_debug_mode) v2_log(Log::Main, "[v2_main] --debug enabled: F4/F5/F6 cheats active\n");
    // stdout line-buffered in every build: a run log that captures stdout and stderr
    // together otherwise gets a stdout buffer chunk written in the middle of a line
    // ("sub_171dc: si=... dx=d4" + a stderr line + the rest), and a debug line falls
    // out of every grep; a line is now written whole at its newline.
    setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    v2_main_thread_id = SDL_ThreadID();
    v2_log_out(Log::Main, "V2_ONLY: starting standalone v2 build (no m2c)\n");
    v2_find_content();   // before any chunk read: the store is settled at its first use

    SDL_SetMainReady();   // pairs with SDL_MAIN_HANDLED above

    // Load keymap before recorder init (recorder consults v2_keymap): the file --keymap names, or the player's
    // vikings_keymap.cfg by the settings' lookup (app/config_dir.h).
    v2_keymap_load_from_settings(keymap_path);

    // SIGINT (Ctrl-C) → graceful shutdown.
    signal(SIGINT, sigint_handler);
    signal(SIGTERM, sigint_handler);

    // Init SDL window + sound (only v2 window — orig render not needed since m2c disabled)
    render_init_v2(nullptr);
    sound_init();
    // UX stage 11: the SC-55 option boots its module now, ahead of the game's
    // first music (the firmware needs 0.2 s on the SC-55mk2, 2 s on the SC-55
    // v1.21); until it is up the OPL render stays audible (the boot gate in
    // v2_sc55). A failure is reported by v2_ui_service's own attempt (toast, back to PC).
    v2_options_ensure_loaded();
    if (v2_options.sound_mode.load() == SoundMode::Sc55) v2_sc55_start();
    // the MT-32 world likewise: the chunks and Munt (the ROMs) before the driver
    // boots, so the module carries the music from its first note (v2_mt32_prepare)
    if (v2_options.sound_mode.load() == SoundMode::Mt32) v2_mt32_prepare();

    // Input record/replay (V2_ONLY only). File format is SDL-independent.
    v2_input_recorder_init(record_input, replay_input, strict_replay ? 1 : 0);

    // UX stage 8 step 3: the lockstep lobby — the host waits for its players,
    // a client takes its player number and the host's world options; either
    // way the recorder then captures this client's keys for a later read.
    // The presenter lives on this (main) thread (2026-09-15): the lobby's wait spins one
    // presenter iteration at a time, so the window is alive while the host waits.
    v2_net_idle_hook = v2_presenter_iteration;
    {
        const int delay = (net_delay < 0) ? 2 : (net_delay < 1 ? 1 : (net_delay > 8 ? 8 : net_delay));
        if (net_host_port > 0) {
            if (!v2_net_host(net_host_port, v2_coop_players(), delay, net_lobby)) return 1;
        } else if (net_join) {
            if (!v2_net_join(net_join)) return 1;
        } else if (net_delay >= 0) {
            v2_net_solo(delay);
        }
        // a client that joined a game already running gets the host's image first (synced = 0)
        if (v2_net_active()) v2_input_recorder_net(g_v2_local_player, (net_join && v2_net_joined_late()) ? 0 : 1);
    }
    v2_net_idle_hook = nullptr;

    // Load baked static EXE data, then point v2 base at it.
    v2_load_static_data();
    v2_set_m2c_base(v2_m2c_buf);
    v2_vm_init_shadow_early(0);
    v2_twin_arm();                // V2_TWIN: a second engine follows the game's (engine/loop.cpp)
    v2_game_entry(g_game, 0);
    v2_twin_entry(0);
    // --debug shadow_ds[0x202] write happens inside v2_startup() (called from
    // v2_game_entry above). g_debug_mode parsed from argv at top of main.

    // (direction V step 2) teleport: load a full state snapshot before the
    // first frame (the game thread starts below, after the fill, so the fill is
    // single-threaded). With V2_SAVE_STATE also set, save back
    // immediately — the file pair is a byte-roundtrip channel for tests.
    { const char* lp = dbg::var("V2_LOAD_STATE");
      if (lp) {
          if (v2_state_load(lp)) { fprintf(stderr, "V2: teleport load FAILED\n"); return 1; }
          // (Stage 4 II.c: the load rewrote the image wholesale and the evacuated members were refreshed here
          // before the first frame ran. The load stores through the game's state now: v2_state_deserialize.)
          const char* sp = dbg::var("V2_SAVE_STATE");
          if (sp) v2_state_save(sp);
      } }

    // The simulation runs in its own thread (2026-09-15): the frame loop itself lives there
    // (v2_game_thread_func in engine/loop.cpp — the twelve phases of a game frame in the orig's order,
    // the FPS instrumentation, the pacing); this thread is the SDL events and the presenter.
    v2_game_thread_start();

    // The main thread is the presenter (2026-09-15): the SDL events, the vsync latch, the frame
    // composed from the newest snapshots, the present — until the quit. The frame loop that
    // used to be here (the phases signalled one by one through the barrier, with the FPS
    // instrumentation and the --max-frames fallback) runs in the game thread now
    // (v2_game_thread_func, engine/loop.cpp); the fallback sits in v2_presenter_iteration.
    // Orig timing note kept from that loop (measured on Linux ARM64 by adding a tick counter
    // to render.cpp): the render thread ticked at ≈ 57 Hz (SDL_Delay(15) → ~17.5 ms on the
    // Linux scheduler), one word_3287c DEC per tick → ~17.5 ms per sub_10130 wait, three
    // flips + three waits per game frame ≈ 53 ms ≈ 18.9 FPS.
    v2_presenter_loop();
    v2_fatal_box_at_exit();     // a fatal exit raised by the game thread: the box, then the process leaves (never returns then)

    v2_log_out(Log::Main, "V2_ONLY: quitting\n");
    v2_game_thread_stop();
    v2_net_shutdown();          // UX stage 8 step 3: tell the peers, close the sockets
    v2_midi_shutdown();   // UX stage 11: V2_MIDI_DUMP
    // Golden end-state channel at the max-frames/window-close exit — same
    // idempotent dump the quit sites call (V2_GOLDEN_DUMP / V2_SAVE_STATE).
    headless_golden_dump();
    return 0;
}
