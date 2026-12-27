// callcount.cpp — the M1 call-parity channel's counters (v2_callcount.h): how many times each counted procedure of
// the original and each of its mirrors was entered. Test mode compares the two vectors wherever the two programs meet
// (verify/world.cpp); every build can stream the hits (V2_CC_TRACE) — a game run's stream of the mirrors' hits is
// compared with a test-mode run's (tests/m2_golden_compare.py).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "v2_callcount.h"
#include "debug/dumps.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"   // the engine's game_frame

uint32_t v2_cc_orig[CC_COUNT] = {0};
uint32_t v2_cc_v2[CC_COUNT]   = {0};
const char* v2_cc_name(int id) {
    static const char* const NAMES[CC_COUNT] = {
        "10130", "16775", "1183d", "118ad", "120d1", "11f47", "11f93", "121b9",
        "121f6", "1de05", "1dd9c", "1c8f1", "1cd7d", "165aa", "16661", "108c8",
        "1450b", "14590", "1265b", "11569", "13809", "12ce4", "1406d",
    };
    return id >= 0 && id < CC_COUNT ? NAMES[id] : "?";
}
namespace {
// V2_CC_TRACE=<id>: per-hit stream for one counter (legacy format "O %u fN").
// V2_CC_TRACE=all: per-hit stream for EVERY counter ("O<id> %u fN") — the M2
// golden-trace channel: a test-mode run and a V2_ONLY run of the same
// replay must produce identical V-streams (tests/m2_golden_compare.py).
int v2_cc_trace_id() {
    static int id = -2;
    if (id == -2) {
        const char* e = dbg::var("V2_CC_TRACE");
        id = e ? (strcmp(e, "all") == 0 ? CC_COUNT : atoi(e)) : -1;
    }
    return id;
}
FILE* v2_cc_trace_f() {
    static FILE* f = nullptr; static bool opened = false;
    if (!opened) {
        opened = true;
        if (v2_cc_trace_id() >= 0) { char path[512]; f = fopen(dbg::dump_path(path, sizeof path, "v2_cc_trace.log"), "w"); }
    }
    return f;
}
}  // namespace
void v2_cc_orig_hit(int id) {
    if (id < 0 || id >= CC_COUNT) return;
    v2_cc_orig[id]++;
    int want = v2_cc_trace_id();
    if (want == id && v2_cc_trace_f())
        fprintf(v2_cc_trace_f(), "O %u f%d\n", v2_cc_orig[id], g_engine.game_frame);
    else if (want == CC_COUNT && v2_cc_trace_f())
        fprintf(v2_cc_trace_f(), "O%d %u f%d\n", id, v2_cc_orig[id], g_engine.game_frame);
}
void v2_cc_v2_hit(int id) {
    if (id < 0 || id >= CC_COUNT) return;
    v2_cc_v2[id]++;
    int want = v2_cc_trace_id();
    if (want == id && v2_cc_trace_f())
        fprintf(v2_cc_trace_f(), "V %u f%d\n", v2_cc_v2[id], g_engine.game_frame);
    else if (want == CC_COUNT && v2_cc_trace_f())
        fprintf(v2_cc_trace_f(), "V%d %u f%d\n", id, v2_cc_v2[id], g_engine.game_frame);
}
