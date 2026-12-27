// meet.cpp — the meetings of test mode's two programs (verify/meet.h).
//
// They never run at a time. The original runs to its next place and stands; the engine, which stands at the place
// before, runs up to its own next one — it has to be the same —, the worlds are compared, and the original goes on
// while the engine stands. So the engine is always the one that follows, and whatever it takes from the original's side
// — the keys the original's read of the input took, the segments DOS gave it — is there when it comes to need it; and
// what the port's clock does to both worlds is done while the original stands (v2_watch_clock, v2_watch_clock_done).
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <SDL2/SDL.h>
#include "verify/meet.h"
#include "app/leave.h"
#include "app/log.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "headless/headless_dump.h"
#include "render.h"   // need_quit
#include "verify/judge.h"
#include "verify/watch.h"

#ifndef V2_ONLY

namespace {
struct Place { const char* name; uint16_t offset; };
const Place PLACES[] = {
    { "STARTUP", 0x0015 },
    { "FRAME", 0x001E }, { "INPUT", 0x237E }, { "HEAD", 0x0039 }, { "VM_PASS", 0x424B }, { "VELOCITY", 0x003F }, { "GROUND", 0x0042 },
    { "COLLISIONS", 0x0045 }, { "RESOLVED", 0x0048 }, { "CAMERA", 0x004B }, { "RENDER1", 0x0074 }, { "POST_FLIP1", 0x0086 },
    { "RENDER2", 0x00A9 }, { "POST_FLIP2", 0x00BB }, { "RENDER3", 0x00DB }, { "AUDIO", 0x00E4 },
    { "COMMAND", 0x0873 }, { "WAIT_TURN", 0x016C }, { "INVENTORY", 0x1C1F }, { "INVENTORY_TURN", 0x1C22 }, { "QUESTION", 0x04A1 },
    { "QUESTION_TURN", 0x04E6 }, { "QUESTION_GONE", 0x0554 },
    { "LOAD_DARK", 0x1100 }, { "LOAD_CHUNKS", 0x1159 }, { "LOAD_MAP", 0x1180 }, { "LOAD_OBJECTS", 0x1189 }, { "LOAD_POSED", 0x15EA },
    { "LOAD_FLIP1", 0x15ED }, { "LOAD_FLIP2", 0x160B }, { "LOAD_FLIP3", 0x1632 }, { "LOAD_FLIP4", 0x165C }, { "LOAD_FLIP5", 0x1677 },
    { "LOAD_LIT", 0x118F },
    { "QUIT", 0x0E35 }, { "DOS", 0x0E80 }, { "FATAL", 0x0DBA }, { "FATAL_DOS", 0x0E30 },
};
static_assert(sizeof PLACES / sizeof PLACES[0] == V2_PLACES, "a name for every place");

std::mutex g_mutex;
std::condition_variable g_orig_may_go, g_engine_may_go;
int g_orig_stands = -1;                       // the place the original stands at; -1: it runs
std::atomic<int> g_orig_last{-1};             // the place it has come to last
std::atomic<bool> g_open{false};              // there is an engine to meet
std::atomic<bool> g_engine_waits{false};      // the engine stands and the original runs
thread_local bool t_engine = false;           // the engine's thread: a place passed by any other — a unit calls the same procedures — is nobody's
// the last places they have met at, for the report of a parting
constexpr int KEPT = 24;
int g_met[KEPT];
int g_met_n = 0;

// The engine's thread is not seen again: the process is about to end from another one — the original's, which finds
// need_quit at its next turn, or the presenter's.
[[noreturn]] void engine_leaves() {
    v2_meet_close();
    for (;;) SDL_Delay(1000);
}
void engine_waits_for_original(std::unique_lock<std::mutex>& lk) {
    g_engine_waits.store(true, std::memory_order_relaxed);
    g_engine_may_go.wait(lk, [] { return g_orig_stands >= 0 || !g_open.load(std::memory_order_relaxed); });
    g_engine_waits.store(false, std::memory_order_relaxed);
}
// The two programs have come to different places: one of them has gone a way the other has not. There is nothing to
// compare and no way on.
[[noreturn]] void parted(int orig, int mine) {
    char text[160];
    snprintf(text, sizeof text, "the original stands at %s (%04X), the engine has come to %s (%04X)", v2_place_name(orig), v2_place_offset(orig),
             v2_place_name(mine), v2_place_offset(mine));
    fprintf(stderr, "V2-PARTED[f%d]: %s. The last places they met at:", g_engine.game_frame, text);
    for (int k = g_met_n > KEPT ? g_met_n - KEPT : 0; k < g_met_n; k++) fprintf(stderr, " %s", v2_place_name(g_met[k % KEPT]));
    fprintf(stderr, "\n");
#ifdef HEADLESS
    headless_dump_divergence("place", g_engine.game_frame, text);
#endif
    v2_leave_running(1);
}
}  // namespace

const char* v2_place_name(int place) { return place >= 0 && place < V2_PLACES ? PLACES[place].name : "-"; }
uint16_t v2_place_offset(int place) { return place >= 0 && place < V2_PLACES ? PLACES[place].offset : 0; }
int v2_place_next(void) { return g_orig_last.load(std::memory_order_relaxed); }

void v2_meet_open(void) { g_open.store(true, std::memory_order_release); }
void v2_meet_close(void) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_open.store(false, std::memory_order_release);
    g_orig_stands = -1;
    g_orig_may_go.notify_all();
    g_engine_may_go.notify_all();
}

void v2_orig_at(V2Place at) {
    if (!g_open.load(std::memory_order_acquire)) return;
    std::unique_lock<std::mutex> lk(g_mutex);
    g_orig_stands = at;
    g_orig_last.store(at, std::memory_order_relaxed);
    g_engine_may_go.notify_one();
    g_orig_may_go.wait(lk, [] { return g_orig_stands < 0; });
}

void v2_meet_join(void) {
    t_engine = true;
    std::unique_lock<std::mutex> lk(g_mutex);
    engine_waits_for_original(lk);
}

bool v2_watch_waits(void) { return g_engine_waits.load(std::memory_order_relaxed); }

void v2_watch_clock(V2Place at) {
    if (!t_engine) return;
    if (need_quit || !g_open.load(std::memory_order_acquire)) engine_leaves();
    int orig;
    { std::lock_guard<std::mutex> lk(g_mutex); orig = g_orig_stands; }
    if (orig != at) {
        if (need_quit || orig < 0) engine_leaves();         // the window was closed while the engine was on its way
        parted(orig, at);
    }
    // V2_PLACE_LOG=1: the order of the places with the frame counter
    static const bool say = dbg::is_set("V2_PLACE_LOG");
    if (say) v2_log(Log::Loop, "PLACE[f%d]: %s\n", g_engine.game_frame, v2_place_name(at));
    v2_judge_add(V2_JS_PLACES);
    v2_verify_place(at);
    g_met[g_met_n % KEPT] = at;
    if (++g_met_n == 2 * KEPT) g_met_n = KEPT;              // the ring keeps its phase
}
void v2_watch_clock_done(void) {
    if (!t_engine) return;
    std::unique_lock<std::mutex> lk(g_mutex);
    g_orig_stands = -1;
    g_orig_may_go.notify_one();
    engine_waits_for_original(lk);
    if (!g_open.load(std::memory_order_relaxed)) { lk.unlock(); engine_leaves(); }
}
void v2_watch_at(V2Place at) {
    v2_watch_clock(at);
    v2_watch_clock_done();
}

#endif   // !V2_ONLY
