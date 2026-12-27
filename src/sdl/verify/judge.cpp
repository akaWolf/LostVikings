// judge.cpp — how much the verification layer compared in a run: a counter per sensor, one line at the run's end; and
// the judge's own test: a difference planted, a sensor muted.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "verify/judge.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/memory.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"   // V2Video

static const char* const v2_judge_names[V2_JS_COUNT] = {
    "places", "world", "calls", "trace_main", "trace_coll", "anim_count", "replay_anim", "sfx_start", "audio_slots", "sprite_stream",
    "picture", "far_seams", "objects",
};
// (atomic: the original's hooks and the mirror's points run on two threads)
static std::atomic<uint64_t> v2_judge_counts[V2_JS_COUNT];

void v2_judge_add(V2JudgeSensor sensor, uint64_t n) {
    v2_judge_counts[sensor].fetch_add(n, std::memory_order_relaxed);
}

void v2_judge_report() {
    fprintf(stderr, "JUDGE-COUNTS:");
    for (int i = 0; i < V2_JS_COUNT; i++)
        fprintf(stderr, " %s=%llu", v2_judge_names[i], (unsigned long long)v2_judge_counts[i].load(std::memory_order_relaxed));
    fprintf(stderr, "\n");
}

namespace {
struct Fault { int at = 0; uint32_t addr = 0; char what[16] = ""; int passes = 0; };   // at: 0 — no fault asked for
Fault& fault() {
    static Fault f = [] {
        Fault r;
        const char* e = dbg::var("V2_JUDGE_FAULT");
        char* end = nullptr;
        const long n = (e && *e) ? strtol(e, &end, 10) : 0;
        if (n > 0 && end && *end == ':') {
            r.at = (int)n;
            r.addr = (uint32_t)strtoul(end + 1, &end, 16);
            if (*end == '@') snprintf(r.what, sizeof r.what, "%s", end + 1);
        }
        return r;
    }();
    return f;
}
// true — this is the pass the fault is planted at
bool due(const char* what) {
    Fault& f = fault();
    return f.at > 0 && strcmp(what, f.what) == 0 && ++f.passes == f.at;
}
void flip(const char* what, uint8_t* bytes, uint32_t size) {
    const Fault& f = fault();
    if (!bytes || f.addr >= size) return;
    const uint8_t was = bytes[f.addr], now = (uint8_t)(was ^ 1);
    if (bytes == v2_vm_shadow_ds) v2_gs_evac_mirror_b(bytes, (uint16_t)f.addr, now);   // a field the state carrier holds as a member: the member with its image byte
    bytes[f.addr] = now;
    fprintf(stderr, "JUDGE-FAULT: %s #%d — the mirror's %04X %02X -> %02X\n", *what ? what : "the DS", f.passes, f.addr, was, now);
}
}  // namespace

void v2_judge_fault_at_top() {
    int block = -1;
    if (due("")) flip("", v2_vm_shadow_ds, 0x10000);
    else if (due("dac")) flip("dac", g_engine.video.dac, sizeof g_engine.video.dac);
    else if (due("vga")) flip("vga", g_engine.video.vga, sizeof g_engine.video.vga);
    else if (sscanf(fault().what, "block%d", &block) == 1 && block >= 0 && block < V2_DOS_BLOCKS && due(fault().what)) {
        uint16_t seg = 0; uint32_t bytes = 0;
        uint8_t* const p = const_cast<uint8_t*>(v2_dos_block(g_game, block, &seg, &bytes));
        flip(fault().what, p, bytes);
    }
}
void v2_judge_fault(const char* what, uint8_t* bytes) {
    if (due(what)) flip(what, bytes, 0x10000);
}

bool v2_judge_muted(const char* source) {
    static const char* const list = dbg::var("V2_JUDGE_MUTE");
    if (!list) return false;
    const size_t n = strlen(source);
    for (const char* p = list; (p = strstr(p, source)) != nullptr; p += n)
        if ((p == list || p[-1] == ',') && (p[n] == ',' || p[n] == 0)) return true;
    return false;
}
