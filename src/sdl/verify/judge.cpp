// judge.cpp — how much the verification layer compared in a run: a counter per sensor, one line at the run's end.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "verify/judge.h"
#include "debug/vars.h"
#include "v2_gamestate.h"

static const char* const v2_judge_names[V2_JS_COUNT] = {
    "psnap_record", "psnap_compare", "call_parity", "postvm_hash", "phase_trap", "after_init", "gameloop", "subsprites",
    "fs", "collision", "tilemap", "segments", "objects", "frame_end", "audio_slots", "init", "trace_main", "trace_coll",
    "replay_op", "replay_anim", "render_a2", "palette", "audit_event", "audit_frame", "level_load", "pre_vm_ds",
    "anim_count", "after_vm_ds", "post_flip1", "transition", "sprite_stream", "far_seams", "quit",
};
// (atomic: the original's hooks and the mirror's phases run on two threads)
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

void v2_judge_fault(const char* point, uint8_t* shadow) {
    static int at = -2;          // -2: the variable is not read yet; -1: no fault asked for
    static unsigned addr = 0;
    static char where[16] = "frame";
    static int passes = 0;
    if (at == -2) {
        at = -1;
        const char* e = dbg::var("V2_JUDGE_FAULT");
        char* end = nullptr;
        long n = (e && *e) ? strtol(e, &end, 10) : 0;
        if (n > 0 && end && *end == ':') {
            at = (int)n;
            addr = (unsigned)strtoul(end + 1, &end, 16) & 0xFFFF;
            if (*end == '@') snprintf(where, sizeof(where), "%s", end + 1);
        }
    }
    if (at < 0 || strcmp(point, where) != 0 || ++passes != at) return;
    const uint8_t was = shadow[addr], now = (uint8_t)(was ^ 1);
    v2_gs_evac_mirror_b(shadow, (uint16_t)addr, now);   // a field the state carrier holds as a member: the member with its image byte
    shadow[addr] = now;
    fprintf(stderr, "JUDGE-FAULT: %s #%d — the mirror's ds:%04X %02X -> %02X\n", point, passes, addr, was, now);
}
