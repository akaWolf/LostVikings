// sfx_audit.cpp — the SFX audit of test mode: every effect start of the original against the mirror's.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <mutex>
#include <atomic>
#include <SDL2/SDL.h>
#include "verify/sfx_audit.h"
#include "debug/coverage.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "headless/headless_dump.h"
#include "verify/judge.h"
#include "verify/psnap.h"

// ============================================================================
// SFX AUDIT INFRASTRUCTURE
// ============================================================================
// Detects divergences between orig (sub_177bb in seg000) and v2 (v2_vm_op_02_sfx)
// in SFX playback. In test mode both process same VM bytecode and SHOULD
// fire the same op_sound calls. Discrepancies indicate v2 is missing code paths.
//
// Three layers (all active simultaneously):
//   L1: per-frame count comparison (cheap, catches frame-level mismatches)
//   L2: per-event matching by (seq, obj) within timing window (±3 frames)
//   L3: at-exit unique-seq set comparison + unmatched event detail dump
//
// Audio output is hardcoded:
//   default build  — orig sub_177bb plays via play_xmidi_external;
//                    v2_sfx_play_177bb_v2 is muted (#ifdef V2_ONLY no-op).
//   V2_ONLY build  — v2_sfx_play_177bb_v2 plays; orig executor not present.
// Slot table divergence in shadow vs real DS is already excluded from verify
// (0x990C..0x991E), so muted v2 doesn't break anything else.
//
// Hooks:
//   - vikings.exe_seg000.cpp orig sub_177bb SDL inline (seq=ax, obj=ds:0x42)
//   - v2_vm_op_02_sfx (engine/vm_ops_sound.cpp) when SFX request fires
//
// Periodic check at v2_phase_post_vm end + final dump on atexit.
// ============================================================================

struct SfxAuditEvent {
    int frame;          // the engine's game_frame snapshot
    uint16_t seq;       // sequence # 0..0xFF
    uint16_t obj;       // ds:0x42 (current VM object) or 0xFFFF if hardcoded
    uint8_t source;     // 0 = orig, 1 = v2
    uint32_t ts_ms;     // SDL_GetTicks at log time
    bool matched;       // L2 marker
};

static constexpr size_t V2_AUDIT_RING_SIZE = 2048;
static SfxAuditEvent g_audit_ring[V2_AUDIT_RING_SIZE];
static std::atomic<size_t> g_audit_ring_idx{0};  // next slot to write (always increments)
static std::mutex g_audit_mutex;
static std::atomic<int> g_audit_orig_frame_count{0};
static std::atomic<int> g_audit_v2_frame_count{0};
static std::atomic<int> g_audit_diverges{0};       // total divergences detected

// Push event into ring + bump per-frame counter. Thread-safe (lock).
// "Production" impl — no replay knowledge. v2 callers MUST go through
// fx::log_sfx wrapper. orig SFX callers (vikings.exe_seg000.cpp:16079) call
// directly with source=0 — they're never in replay context anyway.
void v2_audit_log_sfx(uint8_t source, uint16_t seq, uint16_t obj) {
    // the engine's game_frame: engine/engine.h
    SfxAuditEvent e;
    e.frame = g_engine.game_frame;
    e.seq = seq & 0xFF;
    e.obj = obj;
    e.source = source;
    e.ts_ms = SDL_GetTicks();
    e.matched = false;

    {
        std::lock_guard<std::mutex> g(g_audit_mutex);
        size_t slot = g_audit_ring_idx.fetch_add(1, std::memory_order_relaxed) % V2_AUDIT_RING_SIZE;
        g_audit_ring[slot] = e;
    }
    if (source == 0) g_audit_orig_frame_count.fetch_add(1, std::memory_order_relaxed);
    else             g_audit_v2_frame_count.fetch_add(1, std::memory_order_relaxed);
    v2_judge_add(V2_JS_AUDIT_EVENT);
}

// L1: per-frame count check. Called at v2_phase_post_vm end (frame boundary).
// On divergence, dumps all SFX events from this frame so user sees which
// (seq, obj) the orig fired that v2 didn't (and vice versa).
void v2_audit_check_frame_end() {
    int orig = g_audit_orig_frame_count.exchange(0, std::memory_order_relaxed);
    int v2   = g_audit_v2_frame_count.exchange(0, std::memory_order_relaxed);
#ifdef V2_ONLY
    // Standalone build: there is no orig side to audit against — every v2
    // SFX would read as a false frame-count divergence.
    (void)orig; (void)v2;
    return;
#endif
    v2_judge_add(V2_JS_AUDIT_FRAME);
    if (orig != v2) {
        // the engine's game_frame: engine/engine.h
        int cur_frame = g_engine.game_frame;
        fprintf(stderr, "AUDIT-FRAME-DIVERGE[f%d]: orig=%d v2=%d (delta=%d)\n",
                cur_frame, orig, v2, orig - v2);
#ifdef HEADLESS
        char buf[128];
        snprintf(buf, sizeof(buf), "orig=%d v2=%d (delta=%d)", orig, v2, orig - v2);
        headless_dump_divergence("audit", cur_frame, buf);
#endif
        // Dump all events from THIS frame (orig and v2 separately).
        std::lock_guard<std::mutex> g(g_audit_mutex);
        size_t end = g_audit_ring_idx.load(std::memory_order_relaxed);
        size_t start = end > V2_AUDIT_RING_SIZE ? end - V2_AUDIT_RING_SIZE : 0;
        for (size_t i = start; i < end; i++) {
            SfxAuditEvent& e = g_audit_ring[i % V2_AUDIT_RING_SIZE];
            if (e.frame != cur_frame) continue;
            const char* src = e.source == 0 ? "ORIG" : "V2  ";
            fprintf(stderr, "  [%s] f%d seq=0x%02X obj=0x%02X ts=%ums\n",
                    src, e.frame, e.seq, e.obj, e.ts_ms);
        }
        g_audit_diverges.fetch_add(1, std::memory_order_relaxed);
    }
}

// L2: pairwise match. For each unmatched orig event, find v2 event with same
// (seq, obj) within ±3 frames and mark both matched. Called periodically
// (e.g., every 60 frames) and at final dump.
void v2_audit_match_events() {
    std::lock_guard<std::mutex> g(g_audit_mutex);
    size_t end = g_audit_ring_idx.load(std::memory_order_relaxed);
    size_t start = end > V2_AUDIT_RING_SIZE ? end - V2_AUDIT_RING_SIZE : 0;

    for (size_t i = start; i < end; i++) {
        SfxAuditEvent& a = g_audit_ring[i % V2_AUDIT_RING_SIZE];
        if (a.matched) continue;
        if (a.source != 0) continue;  // pair from orig side

        for (size_t j = start; j < end; j++) {
            if (i == j) continue;
            SfxAuditEvent& b = g_audit_ring[j % V2_AUDIT_RING_SIZE];
            if (b.matched) continue;
            if (b.source != 1) continue;
            if (b.seq != a.seq) continue;
            if (b.obj != a.obj) continue;
            int df = (b.frame > a.frame) ? b.frame - a.frame : a.frame - b.frame;
            if (df > 3) continue;
            a.matched = b.matched = true;
            break;
        }
    }
}

// L3: final dump on atexit. Unique seq sets, missing/extra summary, unmatched event detail.
void v2_audit_dump_final() {
    v2_audit_match_events();  // ensure final pairing pass
    std::lock_guard<std::mutex> g(g_audit_mutex);

    std::set<uint16_t> orig_seqs, v2_seqs;
    int orig_total = 0, v2_total = 0;
    int unmatched_orig = 0, unmatched_v2 = 0;

    size_t end = g_audit_ring_idx.load(std::memory_order_relaxed);
    size_t start = end > V2_AUDIT_RING_SIZE ? end - V2_AUDIT_RING_SIZE : 0;

    for (size_t i = start; i < end; i++) {
        SfxAuditEvent& e = g_audit_ring[i % V2_AUDIT_RING_SIZE];
        if (e.source == 0) {
            orig_seqs.insert(e.seq); orig_total++;
            if (!e.matched) unmatched_orig++;
        } else {
            v2_seqs.insert(e.seq); v2_total++;
            if (!e.matched) unmatched_v2++;
        }
    }

    fprintf(stderr, "\n========== SFX AUDIT FINAL REPORT ==========\n");
    fprintf(stderr, "Total events:    orig=%d  v2=%d  delta=%d\n", orig_total, v2_total, orig_total - v2_total);
    fprintf(stderr, "Unmatched events: orig=%d  v2=%d\n", unmatched_orig, unmatched_v2);
    fprintf(stderr, "L1 frame-diverges total: %d\n", g_audit_diverges.load());

    fprintf(stderr, "\nOrig unique seqs (%zu): ", orig_seqs.size());
    for (auto s : orig_seqs) fprintf(stderr, "0x%02X ", s);
    fprintf(stderr, "\n");
    fprintf(stderr, "V2 unique seqs   (%zu): ", v2_seqs.size());
    for (auto s : v2_seqs) fprintf(stderr, "0x%02X ", s);
    fprintf(stderr, "\n");

    bool any_missing = false;
    fprintf(stderr, "MISSING in v2 (orig has, v2 doesn't): ");
    for (auto s : orig_seqs) {
        if (v2_seqs.find(s) == v2_seqs.end()) {
            fprintf(stderr, "0x%02X ", s);
            any_missing = true;
        }
    }
    if (!any_missing) fprintf(stderr, "(none)");
    fprintf(stderr, "\n");

    bool any_extra = false;
    fprintf(stderr, "EXTRA in v2 (v2 has, orig doesn't):   ");
    for (auto s : v2_seqs) {
        if (orig_seqs.find(s) == orig_seqs.end()) {
            fprintf(stderr, "0x%02X ", s);
            any_extra = true;
        }
    }
    if (!any_extra) fprintf(stderr, "(none)");
    fprintf(stderr, "\n");

    if (unmatched_orig > 0) {
        fprintf(stderr, "\nUnmatched ORIG events (orig fired, no matching v2 within ±3 frames):\n");
        int shown = 0;
        for (size_t i = start; i < end && shown < 30; i++) {
            SfxAuditEvent& e = g_audit_ring[i % V2_AUDIT_RING_SIZE];
            if (e.matched || e.source != 0) continue;
            fprintf(stderr, "  f%d seq=0x%02X obj=0x%02X ts=%ums\n",
                    e.frame, e.seq, e.obj, e.ts_ms);
            shown++;
        }
        if (unmatched_orig > 30) fprintf(stderr, "  ... (%d more, truncated)\n", unmatched_orig - 30);
    }
    if (unmatched_v2 > 0) {
        fprintf(stderr, "\nUnmatched V2 events (v2 fired, no matching orig within ±3 frames):\n");
        int shown = 0;
        for (size_t i = start; i < end && shown < 30; i++) {
            SfxAuditEvent& e = g_audit_ring[i % V2_AUDIT_RING_SIZE];
            if (e.matched || e.source != 1) continue;
            fprintf(stderr, "  f%d seq=0x%02X obj=0x%02X ts=%ums\n",
                    e.frame, e.seq, e.obj, e.ts_ms);
            shown++;
        }
        if (unmatched_v2 > 30) fprintf(stderr, "  ... (%d more, truncated)\n", unmatched_v2 - 30);
    }
    fprintf(stderr, "============================================\n");
}

// Periodic match — called from frame-end check, every 60 frames.
static int v2_audit_periodic_counter = 0;
void v2_audit_periodic() {
    if (++v2_audit_periodic_counter >= 60) {
        v2_audit_periodic_counter = 0;
        v2_audit_match_events();
    }
}

// The exit reports of a test-mode run — the PSNAP summary with the judge's counts, the opcode coverage and this
// audit's dump, in the order they have come since each was registered for itself (the one registered last runs
// first) — are written when the process ends. A start that only prints what it was asked for — --help, a
// listing, a command line it refuses — has run nothing to report on and turns them off (v2_exit_reports_off).
static bool g_exit_reports = true;
void v2_exit_reports_off() { g_exit_reports = false; }
static void v2_exit_reports() {
    if (!g_exit_reports) return;
    v2_dump_psnap_summary();
    v2_dump_opcode_coverage();
    v2_audit_dump_final();
}

// One-time atexit registration.
struct V2AuditAtexitInit {
    V2AuditAtexitInit() { atexit(v2_exit_reports); }
};
static V2AuditAtexitInit g_v2_audit_init;
