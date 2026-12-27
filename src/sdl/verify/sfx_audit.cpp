// sfx_audit.cpp — every effect the original starts against every one the engine starts, and the exit reports of a
// test-mode run (verify/sfx_audit.h).
//
// An effect leaves its handle and its number in the sound words of the DS and its calls in the driver (both compared
// elsewhere); here it has a name: which effect was started for which object, and by whom it was not.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "verify/sfx_audit.h"
#include "debug/coverage.h"
#include "engine/engine.h"
#include "headless/headless_dump.h"
#include "verify/judge.h"
#include "verify/meet.h"

namespace {
struct Start { uint16_t seq, obj; };
std::vector<Start> g_started[2];     // since the last place: the original's, the engine's
long g_total[2];                     // over the run
bool g_heard[2][0x100];              // which effects, over the run

void list(const char* who, const std::vector<Start>& v) {
    fprintf(stderr, "  %s:", who);
    for (const Start& s : v) fprintf(stderr, " %02X(obj %02X)", s.seq, s.obj);
    fprintf(stderr, "%s\n", v.empty() ? " none" : "");
}
}  // namespace

void v2_audit_log_sfx(uint8_t source, uint16_t seq, uint16_t obj) {
    const int k = source ? 1 : 0;
    g_started[k].push_back({(uint16_t)(seq & 0xFF), obj});
    g_total[k]++;
    g_heard[k][seq & 0xFF] = true;
}

void v2_audit_compare() {
    const std::vector<Start>& orig = g_started[0];
    const std::vector<Start>& mine = g_started[1];
    if (orig.empty() && mine.empty()) return;
    v2_judge_add(V2_JS_SFX_START, orig.size());
    bool same = orig.size() == mine.size();
    for (size_t i = 0; same && i < orig.size(); i++) same = orig[i].seq == mine[i].seq && orig[i].obj == mine[i].obj;
    if (!same) {
        fprintf(stderr, "V2-SFX[f%d %s]: the two have not started the same effects\n", g_engine.game_frame, v2_place_name(v2_place_next()));
        list("original", orig);
        list("engine  ", mine);
#ifdef HEADLESS
        char text[96];
        snprintf(text, sizeof text, "%s: the original has started %zu effects, the engine %zu", v2_place_name(v2_place_next()), orig.size(), mine.size());
        headless_dump_divergence("sfx", g_engine.game_frame, text);
#endif
    }
    g_started[0].clear();
    g_started[1].clear();
}

static bool g_reports = true;
void v2_exit_reports_off() { g_reports = false; }
void v2_exit_reports() {
    if (!g_reports) return;
    g_reports = false;                   // once: a divergence's dump has printed them before the process leaves
    fprintf(stderr, "V2-SFX: effects started: original %ld, engine %ld;", g_total[0], g_total[1]);
    for (int k = 0; k < 0x100; k++) if (g_heard[0][k] || g_heard[1][k]) fprintf(stderr, " %02X%s", k, g_heard[0][k] == g_heard[1][k] ? "" : g_heard[0][k] ? "(original only)" : "(engine only)");
    fprintf(stderr, "\n");
    v2_dump_opcode_coverage();
    v2_judge_report();                   // how much every sensor compared (tests/judge_alive.sh)
}
