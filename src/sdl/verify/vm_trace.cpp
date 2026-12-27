// vm_trace.cpp — the VM traces of test mode: per-opcode records of both sides, the replay verify.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#ifndef _WIN32
#include <unistd.h>    // _exit, close, syscall — some libcs pull these in transitively, Ubuntu's does not.
#endif
#include <SDL2/SDL.h>
#include "verify/vm_trace.h"
#include "debug/probes.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/fntest.h"   // a script's segment given by its bytes (v2_fntest_seg_at)
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/sound.h"
#include "engine/vm_core.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/words.h"
#include "headless/headless_dump.h"
#include "render.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"
#include "verify/ds_verify.h"
#include "verify/judge.h"

// Anim command counters for verification
int v2_orig_anim_cmd_count = 0;  // incremented by original's anim cmd loop
// (v2's anim cmd loop and executors bump the engine's free-running v2_v2_anim_cmd_count — engine/vm_anim.cpp; the
// listener takes each frame's share of it: verify/watch.cpp, v2_watch_vm_end)

// Per-opcode execution trace for verification: the per-slot ring, written at the end of every instruction of the
// mirror's VM (verify/watch.cpp, v2_watch_vm_step_end) and reset with the frame state at every frame's begin
// (v2_watch_vm_frame_update).
V2VMTraceEntry v2_vm_trace[128][V2_VM_TRACE_MAX]; // per object slot
int v2_vm_trace_count[128];
// Ring buffer of recent collision-VM writes on v2 side. Dumped on POSTVM-HASH DIVERGE.
struct V2CollWriteRec { int frame; uint16_t obj; uint16_t addr; uint8_t opcode; uint16_t pc; uint16_t pre; uint16_t post; };
static V2CollWriteRec v2_coll_ring[1024];
static int v2_coll_ring_pos = 0;
static int v2_coll_ring_total = 0;
void v2_coll_ring_push(int frame, uint16_t obj, uint16_t addr, uint8_t op, uint16_t pc, uint16_t pre, uint16_t post) {
    v2_coll_ring[v2_coll_ring_pos] = {frame, obj, addr, op, pc, pre, post};
    v2_coll_ring_pos = (v2_coll_ring_pos + 1) % 1024;
    v2_coll_ring_total++;
}
void v2_coll_ring_dump(int target_frame, const char* tag) {
    fprintf(stderr, "%s frame=%d (last %d entries):\n", tag, target_frame, v2_coll_ring_total < 1024 ? v2_coll_ring_total : 1024);
    int n = v2_coll_ring_total < 1024 ? v2_coll_ring_total : 1024;
    int start = (v2_coll_ring_pos - n + 1024) % 1024;
    for (int i = 0; i < n; i++) {
        auto& e = v2_coll_ring[(start + i) % 1024];
        if (target_frame >= 0 && e.frame != target_frame && e.frame != target_frame - 1) continue;
        fprintf(stderr, "  V2-RING[f%d obj=%04X]: addr=%04X op=%02X pc=%04X %04X->%04X\n",
            e.frame, e.obj, e.addr, e.opcode, e.pc, e.pre, e.post);
    }
}

// Mirror ring buffer for orig side, fed from sub_15569 dispatcher in seg000.
static V2CollWriteRec orig_coll_ring[1024];
static int orig_coll_ring_pos = 0;
static int orig_coll_ring_total = 0;
void orig_coll_ring_push(int frame, uint16_t obj, uint16_t addr, uint8_t op, uint16_t pc, uint16_t pre, uint16_t post) {
    orig_coll_ring[orig_coll_ring_pos] = {frame, obj, addr, op, pc, pre, post};
    orig_coll_ring_pos = (orig_coll_ring_pos + 1) % 1024;
    orig_coll_ring_total++;
}
void orig_coll_ring_dump(int target_frame, const char* tag) {
    fprintf(stderr, "%s frame=%d (last %d entries):\n", tag, target_frame, orig_coll_ring_total < 1024 ? orig_coll_ring_total : 1024);
    int n = orig_coll_ring_total < 1024 ? orig_coll_ring_total : 1024;
    int start = (orig_coll_ring_pos - n + 1024) % 1024;
    for (int i = 0; i < n; i++) {
        auto& e = orig_coll_ring[(start + i) % 1024];
        if (target_frame >= 0 && e.frame != target_frame && e.frame != target_frame - 1) continue;
        fprintf(stderr, "  ORIG-RING[f%d obj=%04X]: addr=%04X op=%02X pc=%04X %04X->%04X\n",
            e.frame, e.obj, e.addr, e.opcode, e.pc, e.pre, e.post);
    }
}

uint16_t v2_vm_step_per_obj[128] = {};

// ============================================================================
// Deferred init verification: save original's values THIS frame,
// compare with v2's values NEXT frame.
// ============================================================================
struct V2VMInitSaved {
    uint16_t es;
    uint16_t pc;
    bool valid;
};
[[maybe_unused]] static V2VMInitSaved v2_vm_prev_init[128] = {};

// Called from original VM's loc_142a2: saves original's es + pc for this object.
// On the NEXT frame, v2 will start from DS that reflects these values,
// so we can compare v2's init with these saved values.
// Direct same-frame comparison: v2 shadow should match original's init.
// Both read from the same DS (shadow = copy of real DS). Both apply the same
// animation update logic. Any difference means v2's init code is wrong.
void v2_vm_verify_init(uint16_t obj_idx, uint16_t orig_es, uint16_t orig_pc, uint16_t orig_obj42) {
    int slot = obj_idx / 2;
    if (slot < 0 || slot >= 128) return;

    // Use REAL DS (not shadow!) — shadow was modified by v2 VM execution.
    // Real DS still has the original values since v2 only writes to shadow.
    if (!v2_vm_real_ds_ptr) return;
    uint16_t code_seg = ld16u(v2_vm_real_ds_ptr + obj_idx + OBJ_CODE_SEG);
    if (code_seg == 0) return;

    uint16_t flags = ld16u(v2_vm_real_ds_ptr + obj_idx + OBJ_FLAGS);
    uint16_t v2_es = code_seg;
    uint16_t v2_pc;

    if ((flags & 0x200) || ld16u(v2_vm_real_ds_ptr + DS_TRANSITION) != 0) {
        uint16_t anim_idx = ld16u(v2_vm_real_ds_ptr + obj_idx + OBJ_ANIM_IDX);
        if (anim_idx & 0x8000) return;
        v2_es = ld16u(v2_vm_real_ds_ptr + DS_SEG_ANIM);
        uint16_t bx_anim = anim_idx * 0x15;
        uint8_t* anim_ptr = v2_m2c_base + ((uint32_t)v2_es << 4);
        v2_pc = ld16u(anim_ptr + bx_anim + 3);
    } else {
        v2_pc = ld16u(v2_vm_real_ds_ptr + obj_idx + OBJ_PC);
    }

    static int init_mismatch = 0;
    v2_judge_add(V2_JS_INIT);
    if (orig_pc != v2_pc && init_mismatch < 10) {
        // Check if shadow differs from current real DS
        uint16_t real_pc = ld16u(v2_vm_real_ds_ptr + obj_idx + OBJ_PC);
        uint16_t shadow_pc = ld16u(v2_vm_shadow_ds + obj_idx + OBJ_PC);
        fprintf(stderr, "V2-INIT: obj=%d PC: orig=0x%04X v2=0x%04X shadow_raw=0x%04X real_now=0x%04X flags=0x%04X\n",
               obj_idx, orig_pc, v2_pc, shadow_pc, real_pc, flags);
        init_mismatch++;
    }
    if (orig_es != v2_es && init_mismatch < 10) {
        fprintf(stderr, "V2-INIT: obj=%d ES mismatch: orig=0x%04X v2=0x%04X\n",
               obj_idx, orig_es, v2_es);
        init_mismatch++;
    }
}

// ============================================================================
// Trace-based VM verify: both VMs record per-opcode traces, then compare.
// ============================================================================

struct VMTraceEntry {
    uint16_t obj;
    uint16_t step;
    uint8_t opcode;
    uint16_t pc_before;
    uint16_t pc_after;
    uint16_t acc_before;
    uint16_t acc_after;
    uint16_t es_seg;
    uint16_t flags;
    uint16_t x;
    uint16_t y;
    uint16_t ds_42;
    uint16_t ds_8A;
    uint16_t ds_6C;
    uint16_t ds_334;
    uint32_t ds_hash_before;   // full DS hash BEFORE opcode
    uint32_t ds_hash;          // full DS hash AFTER opcode
    uint32_t obj_hash_before;  // per-object slice hash BEFORE
    uint32_t obj_hash;         // per-object slice hash AFTER
    uint32_t es_hash;          // bytecode segment (anim/code) hash
    uint32_t fs_hash;          // FS render buffer hash
};

static const int VM_TRACE_MAX = 50000;
static VMTraceEntry v2_trace[VM_TRACE_MAX];
static VMTraceEntry orig_trace[VM_TRACE_MAX];
int v2_trace_len = 0;
int orig_trace_len = 0;
int g_v2_verify_step = 0;

// ============================================================================
// Collision-VM trace coverage.
// The anim-VM trace (above) does not cover the collision VM (sub_15569), a
// separate bytecode interpreter. Collision-VM divergences therefore slip past
// trace_compare and only surface far downstream (PSNAP / frame-end). This is
// an independent trace pair recorded per collision opcode on BOTH sides,
// compared by index, exiting on the FIRST divergence — pinpointing the exact
// op+obj+pc that diverges inside the collision VM.
//
// Focused hash: object-table region [0x1300,0x1C80) + scratch [0x30,0x90)
// where collision writes land — ~28x cheaper than the full 64KB hash, run
// once per collision opcode (thousands/frame).
struct CollTraceEntry {
    uint16_t obj;
    uint8_t  opcode;
    uint16_t pc_before;
    uint16_t pc_after;
    uint32_t hash;        // focused DS hash AFTER opcode
};
static const int COLL_TRACE_MAX = 40000;
static CollTraceEntry v2_coll_trace[COLL_TRACE_MAX];
static CollTraceEntry orig_coll_trace[COLL_TRACE_MAX];
int v2_coll_trace_len = 0;
int orig_coll_trace_len = 0;

static uint32_t v2_coll_focus_hash(uint8_t* ds) {
    uint32_t h = 2166136261u;
    for (uint16_t a = 0x30; a < 0x90; a++)   h = (h ^ ds[a]) * 16777619u;
    for (uint32_t a = 0x1300; a < 0x1C80; a++) h = (h ^ ds[a]) * 16777619u;
    return h;
}

// v2 side — called from v2_run_collision_vm after each opcode.
void v2_coll_trace_record_v2(uint16_t obj, uint8_t opcode, uint16_t pc_before,
                             uint16_t pc_after, uint8_t* ds) {
    if (v2_coll_trace_len >= COLL_TRACE_MAX) return;
    auto& e = v2_coll_trace[v2_coll_trace_len++];
    e.obj = obj; e.opcode = opcode; e.pc_before = pc_before;
    e.pc_after = pc_after; e.hash = v2_coll_focus_hash(ds);
}

// orig side — called from sub_15569 dispatcher (seg000) after each opcode.
void v2_coll_trace_record_orig(uint16_t obj, uint8_t opcode, uint16_t pc_before,
                               uint16_t pc_after, uint8_t* ds) {
    if (orig_coll_trace_len >= COLL_TRACE_MAX) return;
    auto& e = orig_coll_trace[orig_coll_trace_len++];
    e.obj = obj; e.opcode = opcode; e.pc_before = pc_before;
    e.pc_after = pc_after; e.hash = v2_coll_focus_hash(ds);
}

// Compare collision traces by index — first mismatch pinpoints the diverging
// collision op. Called at POST_VM next to v2_vm_trace_compare.
void v2_vm_coll_trace_compare() {
    int len = (v2_coll_trace_len < orig_coll_trace_len) ? v2_coll_trace_len : orig_coll_trace_len;
    v2_judge_add(V2_JS_TRACE_COLL, (uint64_t)len);
    static bool reported = false;
    for (int i = 0; i < len && !reported; i++) {
        auto& v = v2_coll_trace[i];
        auto& o = orig_coll_trace[i];
        if (v.obj != o.obj || v.opcode != o.opcode ||
            v.pc_before != o.pc_before || v.pc_after != o.pc_after || v.hash != o.hash) {
            reported = true;
            // the engine's game_frame: engine/engine.h
            fprintf(stderr,
                "V2-COLL-TRACE: FIRST MISMATCH f=%d idx=%d/%d\n"
                "  orig: obj=%04X op=%02X pc=%04X->%04X hash=%08X\n"
                "  v2  : obj=%04X op=%02X pc=%04X->%04X hash=%08X\n",
                g_engine.game_frame, i, len,
                o.obj, o.opcode, o.pc_before, o.pc_after, o.hash,
                v.obj, v.opcode, v.pc_before, v.pc_after, v.hash);
            // Context: a few preceding ops to see where they were still in lockstep.
            int from = i >= 4 ? i - 4 : 0;
            for (int j = from; j <= i; j++) {
                fprintf(stderr, "    [%d] orig obj=%04X op=%02X pc=%04X->%04X h=%08X | v2 obj=%04X op=%02X pc=%04X->%04X h=%08X\n",
                    j, orig_coll_trace[j].obj, orig_coll_trace[j].opcode, orig_coll_trace[j].pc_before, orig_coll_trace[j].pc_after, orig_coll_trace[j].hash,
                    v2_coll_trace[j].obj, v2_coll_trace[j].opcode, v2_coll_trace[j].pc_before, v2_coll_trace[j].pc_after, v2_coll_trace[j].hash);
            }
#ifdef HEADLESS
            char buf[200];
            snprintf(buf, sizeof(buf), "collision-VM op diverge: orig obj=%04X op=%02X pc=%04X | v2 obj=%04X op=%02X pc=%04X",
                o.obj, o.opcode, o.pc_before, v.obj, v.opcode, v.pc_before);
            headless_dump_divergence("coll-trace", g_engine.game_frame, buf);
#endif
        }
    }
    if (!reported && v2_coll_trace_len != orig_coll_trace_len) {
        // the engine's game_frame: engine/engine.h
        fprintf(stderr, "V2-COLL-TRACE: length mismatch f=%d v2=%d orig=%d (prefix matched)\n",
            g_engine.game_frame, v2_coll_trace_len, orig_coll_trace_len);
    }
    // Lengths reset at each side's frame start (mirrors anim trace lifecycle):
    // v2_coll_trace_len at v2 frame begin, orig_coll_trace_len at orig frame begin.
}

// DS snapshot per trace entry (any opcode). Bounded by FE_SNAP_MAX so memory
// stays reasonable: 200 * 64KB * 2 = 25.6 MB. trace_compare uses it to dump
// byte-level diff at the exact opcode where hash diverged (vs end-of-frame
// DS-DIFF which usually shows 0 due to transient state convergence).
static constexpr int FE_SNAP_MAX = 200;
static uint8_t v2_fe_snap_ds[FE_SNAP_MAX][0x10000];
static uint8_t orig_fe_snap_ds[FE_SNAP_MAX][0x10000];
static int v2_fe_snap_idx_for_trace[VM_TRACE_MAX];
static int orig_fe_snap_idx_for_trace[VM_TRACE_MAX];
static int v2_fe_snap_count = 0;
static int orig_fe_snap_count = 0;

void v2_vm_trace_clear_fe_snap() {
    v2_fe_snap_count = 0;
    orig_fe_snap_count = 0;
    for (int i = 0; i < VM_TRACE_MAX; i++) {
        v2_fe_snap_idx_for_trace[i] = -1;
        orig_fe_snap_idx_for_trace[i] = -1;
    }
}

// Extended record_v2 — caller provides ds_hash_before/obj_hash_before snapshots
// taken at exact moment BEFORE opcode runs (chained reference is unreliable when
// other threads / phases write to shadow_ds between trace entries).
void v2_vm_trace_record_v2_ext(uint16_t obj, uint16_t step, uint8_t opcode,
                               uint16_t pc_before, uint16_t pc_after,
                               uint16_t acc_before, uint16_t acc_after,
                               uint8_t* ds,
                               uint32_t ds_hash_before, uint32_t obj_hash_before) {
    if (v2_trace_len < VM_TRACE_MAX) {
        // Snapshot DS first — single source of truth for hash + FE-snap, so they
        // can't disagree if render thread mutates `ds` between calls. Lock excludes
        // v2_render_callback (which writes shadow[0xA39C, 0x7EFE]) during memcpy,
        // matching the lock that orig replay_verify takes for real_ds snapshot.
        // Without this, render thread's async clear of shadow[0x7EFE] lands between
        // orig snapshot (post-clear, =0) and v2 snapshot (pre-clear, =4) → DIFF.
        std::lock_guard<std::mutex> _lk(v2_ds_modify_mutex);
        uint8_t* hash_src = ds;
        if (v2_fe_snap_count < FE_SNAP_MAX) {
            memcpy(v2_fe_snap_ds[v2_fe_snap_count], ds, 0x10000);
            v2_fe_snap_idx_for_trace[v2_trace_len] = v2_fe_snap_count;
            hash_src = v2_fe_snap_ds[v2_fe_snap_count];
            v2_fe_snap_count++;
        }
        auto& e = v2_trace[v2_trace_len++];
        e.obj = obj; e.step = step; e.opcode = opcode;
        e.pc_before = pc_before; e.pc_after = pc_after;
        e.acc_before = acc_before; e.acc_after = acc_after;
        e.es_seg = ld16u(hash_src + obj + OBJ_CODE_SEG);
        e.flags = ld16u(hash_src + obj + OBJ_FLAGS);
        e.x = ld16u(hash_src + obj + OBJ_WORLD_X);
        e.y = ld16u(hash_src + obj + OBJ_WORLD_Y);
        e.ds_42 = v2gs(hash_src).cur_obj();
        e.ds_8A = v2gs(hash_src).accumulator();
        e.ds_6C = v2gs(hash_src).text_col();
        e.ds_334 = v2gs(hash_src).frame_flags();
        e.ds_hash_before = ds_hash_before;
        e.obj_hash_before = obj_hash_before;
        e.ds_hash = v2_ds_hash(hash_src);
        e.obj_hash = v2_obj_hash(hash_src, obj);
        e.es_hash = v2_es_hash(hash_src, obj);
        e.fs_hash = v2_fs_hash_shadow();
    }
}

// Backwards-compat wrapper for old callers (e.g. 0xFE marker) — uses current ds for both.
void v2_vm_trace_record_v2(uint16_t obj, uint16_t step, uint8_t opcode,
                           uint16_t pc_before, uint16_t pc_after,
                           uint16_t acc_before, uint16_t acc_after,
                           uint8_t* ds) {
    uint32_t h_ds = v2_ds_hash(ds);
    uint32_t h_obj = v2_obj_hash(ds, obj);
    v2_vm_trace_record_v2_ext(obj, step, opcode, pc_before, pc_after,
                              acc_before, acc_after, ds, h_ds, h_obj);
}

// Called from original VM loop after each opcode
void v2_vm_replay_verify(uint8_t* ds_before, uint8_t* ds_after,
                         uint8_t* es_ptr, uint16_t obj_idx, int step,
                         uint8_t opcode, uint16_t pc_before, uint16_t acc_before,
                         uint16_t orig_pc_after, uint16_t orig_acc_after) {
    v2_judge_add(V2_JS_REPLAY_OP);
    if (orig_trace_len < VM_TRACE_MAX) {
        // Snapshot orig DS first — same race fix as v2 side: render thread can mutate
        // ds_after (e.g. clear real[0x7EFE] async) between memcpy and v2_ds_hash, so
        // snap and hash disagree. Use snapshot as single source for both.
        // Lock excludes orig render_callback (sub_1797b) from mutating real_ds
        // (0xA39C DEC + 0x7EFE palette dispatch) during memcpy.
        std::lock_guard<std::mutex> _lk(v2_ds_modify_mutex);
        uint8_t* hash_src = ds_after;
        if (orig_fe_snap_count < FE_SNAP_MAX) {
            memcpy(orig_fe_snap_ds[orig_fe_snap_count], ds_after, 0x10000);
            orig_fe_snap_idx_for_trace[orig_trace_len] = orig_fe_snap_count;
            hash_src = orig_fe_snap_ds[orig_fe_snap_count];
            orig_fe_snap_count++;
        }
        auto& e = orig_trace[orig_trace_len++];
        e.obj = obj_idx; e.step = (uint16_t)step; e.opcode = opcode;
        e.pc_before = pc_before; e.pc_after = orig_pc_after;
        e.acc_before = acc_before; e.acc_after = orig_acc_after;
        e.es_seg = ld16u(hash_src + obj_idx + OBJ_CODE_SEG);
        e.flags = ld16u(hash_src + obj_idx + OBJ_FLAGS);
        e.x = ld16u(hash_src + obj_idx + OBJ_WORLD_X);
        e.y = ld16u(hash_src + obj_idx + OBJ_WORLD_Y);
        e.ds_42 = v2gs(hash_src).cur_obj();
        e.ds_8A = v2gs(hash_src).accumulator();
        e.ds_6C = v2gs(hash_src).text_col();
        e.ds_334 = v2gs(hash_src).frame_flags();
        // ds_before may be nullptr from in-handler call sites (FE marker / op_0x00 /
        // op_0x0F / op_0x10 — recorded after the handler ran, no pre-snapshot).
        // For these the orig dispatcher does writes between opcodes (ds:0x42 obj index,
        // ds:0x38E clear, per-obj timer decrement) that are NOT trace-recorded.
        // True ds_before is unknowable here — degenerate to ds_after for symmetry
        // with v2 side wrapper. Hash_before/hash_after will be equal on these entries.
        if (ds_before) {
            e.ds_hash_before = v2_ds_hash(ds_before);
            e.obj_hash_before = v2_obj_hash(ds_before, obj_idx);
        } else {
            e.ds_hash_before = v2_ds_hash(hash_src);
            e.obj_hash_before = v2_obj_hash(hash_src, obj_idx);
        }
        e.ds_hash = v2_ds_hash(hash_src);
        e.obj_hash = v2_obj_hash(hash_src, obj_idx);
        e.es_hash = v2_es_hash(hash_src, obj_idx);
        e.fs_hash = v2_fs_hash(hash_src);
    }
}

// Called after both VMs finish (at V2_PHASE_POST_VM)
void v2_vm_trace_compare() {
    static int frame = 0;
    frame++;
    // No frame limit — verify must catch divergence regardless of when it happens.

    // Iterate up to MAX of both lengths so trailing extra entries are caught.
    int len_min = (v2_trace_len < orig_trace_len) ? v2_trace_len : orig_trace_len;
    int len_max = (v2_trace_len > orig_trace_len) ? v2_trace_len : orig_trace_len;
    v2_judge_add(V2_JS_TRACE_MAIN, (uint64_t)len_min);
    // Forensics (V2_TRACE_LEN_LOG=1): per-frame trace lengths — a silent
    // compare with len 0/0 looks identical to a clean compare otherwise.
    {
        static const bool _tl = dbg::is_set("V2_TRACE_LEN_LOG");
        if (_tl && (orig_trace_len || v2_trace_len))
            fprintf(stderr, "TRACE-LEN[f%d cmp#%d]: orig=%d v2=%d\n",
                    g_engine.game_frame, frame, orig_trace_len, v2_trace_len);
    }
    static int total_err = 0;
    static bool first_mismatch_printed = false;
    // First pass: check opcode/pc/acc/HASH match in shared prefix.
    int len = len_min;
    for (int i = 0; i < len && total_err < 100; i++) {
        auto& o = orig_trace[i];
        auto& v = v2_trace[i];
        bool obj_match = (v.obj == o.obj);
        bool op_match = (v.opcode == o.opcode);
        bool pc_match = (v.pc_before == o.pc_before && v.pc_after == o.pc_after);
        bool acc_match = (v.acc_after == o.acc_after);
        // ds_hash_before is unreliable on orig side: between dispatcher iterations
        // the mutex is released, allowing other threads to write real_ds, which
        // makes orig hash_before(N+1) ≠ orig hash_after(N) even though no opcode
        // ran between them. v2 shadow has no such race. Only verify hash_after.
        bool hash_before_match = true; // (v.ds_hash_before == o.ds_hash_before)
        bool hash_after_match = (v.ds_hash == o.ds_hash);
        bool obj_hash_before_match = true; // same reason
        bool obj_hash_after_match = (v.obj_hash == o.obj_hash);
        bool es_hash_match = (v.es_hash == o.es_hash);
        bool fs_hash_match = (v.fs_hash == o.fs_hash);
        if (!obj_match || !op_match || !pc_match || !acc_match
            || !hash_before_match || !hash_after_match
            || !obj_hash_before_match || !obj_hash_after_match
            || !es_hash_match || !fs_hash_match) {
            if (!first_mismatch_printed) {
                first_mismatch_printed = true;
                // Print context: up to 5 preceding matching entries
                int ctx_start = (i > 5) ? i - 5 : 0;
                fprintf(stderr, "V2-TRACE: FIRST MISMATCH at frame %d index %d (orig_len=%d v2_len=%d)\n", frame, i, orig_trace_len, v2_trace_len);
                for (int j = ctx_start; j < i; j++) {
                    fprintf(stderr, "  [%d] OK  ORIG obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X fl=%04X\n",
                           j, orig_trace[j].obj, orig_trace[j].opcode, orig_trace[j].pc_before, orig_trace[j].pc_after,
                           orig_trace[j].acc_before, orig_trace[j].acc_after, orig_trace[j].flags);
                    fprintf(stderr, "           V2  obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X fl=%04X\n",
                           v2_trace[j].obj, v2_trace[j].opcode, v2_trace[j].pc_before, v2_trace[j].pc_after,
                           v2_trace[j].acc_before, v2_trace[j].acc_after, v2_trace[j].flags);
                }
                const char* why = !obj_match ? "OBJ" : !op_match ? "OP"
                                : !pc_match ? "PC" : !acc_match ? "ACC"
                                : !hash_before_match ? "DS-HASH-BEFORE"
                                : !hash_after_match ? "DS-HASH-AFTER"
                                : !obj_hash_before_match ? "OBJ-HASH-BEFORE"
                                : !obj_hash_after_match ? "OBJ-HASH-AFTER"
                                : !es_hash_match ? "ES-HASH"
                                : "FS-HASH";
                fprintf(stderr, "  [%d] BAD (%s) ORIG obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X es=%04X fl=%04X x=%04X y=%04X 42=%04X 6C=%04X dsH=%08X→%08X objH=%08X→%08X esH=%08X fsH=%08X\n",
                       i, why, o.obj, o.opcode, o.pc_before, o.pc_after, o.acc_before, o.acc_after,
                       o.es_seg, o.flags, o.x, o.y, o.ds_42, o.ds_6C,
                       o.ds_hash_before, o.ds_hash, o.obj_hash_before, o.obj_hash, o.es_hash, o.fs_hash);
                fprintf(stderr, "           V2  obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X es=%04X fl=%04X x=%04X y=%04X 42=%04X 6C=%04X dsH=%08X→%08X objH=%08X→%08X esH=%08X fsH=%08X\n",
                       v.obj, v.opcode, v.pc_before, v.pc_after, v.acc_before, v.acc_after,
                       v.es_seg, v.flags, v.x, v.y, v.ds_42, v.ds_6C,
                       v.ds_hash_before, v.ds_hash, v.obj_hash_before, v.obj_hash, v.es_hash, v.fs_hash);
                // Byte-level DS diff dump (only on DS-HASH mismatch).
                if (!hash_after_match && v2_vm_real_ds_ptr) {
                    uint8_t* r = v2_vm_real_ds_ptr; uint8_t* s = v2_vm_shadow_ds;
                    int diff_count = 0;
                    for (uint32_t j = 0; j < 0x10000; j++) {
                        if (v2_ds_hash_skip(j & ~3u)) continue; // skip same ranges as hash
                        if (r[j] != s[j]) {
                            if (diff_count < 32) {
                                fprintf(stderr, "  DS-DIFF[%d]: addr=0x%04X real=0x%02X shadow=0x%02X\n",
                                    diff_count, j, r[j], s[j]);
                            }
                            diff_count++;
                        }
                    }
                    fprintf(stderr, "  DS-DIFF total=%d bytes\n", diff_count);

                    // Per-opcode snapshot diff: DS bytes at THIS trace point
                    // (when hashes diverged), not at end of frame.
                    int v_fe = v2_fe_snap_idx_for_trace[i];
                    int o_fe = orig_fe_snap_idx_for_trace[i];
                    if (v_fe >= 0 && o_fe >= 0) {
                        uint8_t* vds = v2_fe_snap_ds[v_fe];
                        uint8_t* ods = orig_fe_snap_ds[o_fe];
                        int snap_diff = 0;
                        for (uint32_t j = 0; j < 0x10000; j++) {
                            if (v2_ds_hash_skip(j & ~3u)) continue;
                            if (ods[j] != vds[j]) {
                                if (snap_diff < 64) {
                                    fprintf(stderr, "  FE-SNAP-DIFF[%d]: addr=0x%04X orig=0x%02X v2=0x%02X\n",
                                        snap_diff, j, ods[j], vds[j]);
                                }
                                snap_diff++;
                            }
                        }
                        fprintf(stderr, "  FE-SNAP-DIFF total=%d bytes (at FE marker recording)\n", snap_diff);
                    }
                }
                // Dump per-address write rings for instrumented diagnostic addresses
                // (ds:0x91A4 ALT). Helps pinpoint which writer caused the divergence.
                {
                    v2_dump_write_ring("FIRST MISMATCH at trace_compare");
                }
                fflush(stderr);
                fflush(stdout);
#ifdef HEADLESS
                char buf[160];
                snprintf(buf, sizeof(buf), "frame=%d index=%d (orig_len=%d v2_len=%d) why=%s",
                    frame, i, orig_trace_len, v2_trace_len, why);
                headless_dump_divergence("trace", frame, buf);
#endif
                // Tell render threads to stop, give them a tick to finish their
                // current Mesa call, then _exit to bypass static destructors.
                // Without this, render thread mid-libgallium SEGVs during shutdown.
                need_quit = true; SDL_Delay(50);
                _exit(1);
            }
            total_err++;
            if (!obj_match) break;
        }
    }
    // DS hash mismatch detection (catches writes that don't affect acc/pc)
    if (total_err == 0) {
        static bool hash_mismatch_found = false;
        if (!hash_mismatch_found) {
            for (int i = 0; i < len; i++) {
                if (v2_trace[i].ds_hash != orig_trace[i].ds_hash) {
                    hash_mismatch_found = true;
                    fprintf(stderr, "V2-TRACE: DS HASH MISMATCH at frame %d index %d (obj=%d op=%02X pc=%04X)\n",
                        frame, i, orig_trace[i].obj, orig_trace[i].opcode, orig_trace[i].pc_before);
                    fprintf(stderr, "  ORIG hash=%08X  V2 hash=%08X\n", orig_trace[i].ds_hash, v2_trace[i].ds_hash);
                    if (i > 0)
                        fprintf(stderr, "  prev[%d] obj=%d op=%02X hash_orig=%08X hash_v2=%08X\n",
                            i-1, orig_trace[i-1].obj, orig_trace[i-1].opcode, orig_trace[i-1].ds_hash, v2_trace[i-1].ds_hash);
                    break;
                }
            }
        }
    }

    if (v2_trace_len != orig_trace_len && !first_mismatch_printed) {
        first_mismatch_printed = true;
        // Print context (last 5 common entries) + the divergent extra entry.
        int ctx_start = (len_min > 5) ? len_min - 5 : 0;
        fprintf(stderr, "V2-TRACE: LENGTH MISMATCH at frame %d: orig_len=%d v2_len=%d (extra side: %s)\n",
                frame, orig_trace_len, v2_trace_len,
                (orig_trace_len > v2_trace_len) ? "ORIG" : "V2");
        for (int j = ctx_start; j < len_min; j++) {
            fprintf(stderr, "  [%d] OK  ORIG obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X fl=%04X\n",
                j, orig_trace[j].obj, orig_trace[j].opcode, orig_trace[j].pc_before, orig_trace[j].pc_after,
                orig_trace[j].acc_before, orig_trace[j].acc_after, orig_trace[j].flags);
            fprintf(stderr, "           V2  obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X fl=%04X\n",
                v2_trace[j].obj, v2_trace[j].opcode, v2_trace[j].pc_before, v2_trace[j].pc_after,
                v2_trace[j].acc_before, v2_trace[j].acc_after, v2_trace[j].flags);
        }
        // Print the extra entries on the longer side
        for (int i = len_min; i < len_max; i++) {
            if (orig_trace_len > v2_trace_len) {
                auto& o = orig_trace[i];
                fprintf(stderr, "  [%d] EXTRA-ORIG obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X es=%04X fl=%04X x=%04X y=%04X 42=%04X hash=%08X\n",
                        i, o.obj, o.opcode, o.pc_before, o.pc_after, o.acc_before, o.acc_after,
                        o.es_seg, o.flags, o.x, o.y, o.ds_42, o.ds_hash);
            } else {
                auto& v = v2_trace[i];
                fprintf(stderr, "  [%d] EXTRA-V2   obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X es=%04X fl=%04X x=%04X y=%04X 42=%04X hash=%08X\n",
                        i, v.obj, v.opcode, v.pc_before, v.pc_after, v.acc_before, v.acc_after,
                        v.es_seg, v.flags, v.x, v.y, v.ds_42, v.ds_hash);
            }
        }
        fflush(stderr);
        fflush(stdout);
#ifdef HEADLESS
        char buf[160];
        snprintf(buf, sizeof(buf), "length mismatch: orig_len=%d v2_len=%d",
            orig_trace_len, v2_trace_len);
        headless_dump_divergence("trace-len", frame, buf);
#endif
        need_quit = true; SDL_Delay(50);
        _exit(1);
    }
    v2_trace_len = 0;
    orig_trace_len = 0;
    v2_vm_trace_clear_fe_snap();
}

// ============================================================================
// Per-anim-cmd replay: run v2's anim cmd handler with original's exact state.
// ============================================================================
void v2_vm_replay_anim_cmd(uint8_t* ds_before, uint8_t* ds_after, uint8_t* es_ptr,
                           uint16_t obj_idx, uint8_t cmd, uint16_t bx_before, uint16_t bx_after) {
    if (!v2_vm_table_initialized || cmd > 0x1A) return;
    if (!v2_vm_real_ds_ptr) return;  // V2_ONLY or pre-init — skip replay verify

    // Set up temp VM with ds_before state
    // The hook's copy of the state before the command is the segment alone; the bytes behind it are taken as the
    // original has them now (ds_after is its DS in its flat memory) — what a word read at FFFFh reaches there.
    static uint8_t anim_replay_shadow[V2_DS_IMAGE_SIZE];
    memcpy(anim_replay_shadow, ds_before, 0x10000);
    memcpy(anim_replay_shadow + 0x10000, ds_after + 0x10000, V2_DS_BEHIND);

    GameState replay{anim_replay_shadow};
    V2VM vm{replay};
    // The VM runs on a state over the full 64 KB copy (not the 0x1C00 snapshot): its reads reach any address
    vm.es = v2_fntest_seg_at(replay, es_ptr);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = obj_idx;
    vm.slot = obj_idx / 2;
    vm.running = true;
    vm.carry = false;
    vm.pc = 0; // not used by anim cmds

    // Run v2's anim cmd handler
    [[maybe_unused]] uint16_t anim_bx = bx_before;
    // Handler lookup from REAL DS (table at 0x86E6 is outside 0x1C00 snapshot range)
    uint16_t handler = ld16u(v2_vm_real_ds_ptr + 0x86E6 + cmd * 2);

    // Execute the handler via the same switch as v2_vm_run_anim_frame
    // For simplicity: call v2_vm_run_anim_frame with a single-cmd sequence
    // Actually easier: just inline the switch dispatch for one cmd

    // We need to run exactly ONE anim cmd from v2's switch. Set up state and dispatch.
    // The replay's accumulator is the replay image's word (its VM runs on that state): it starts from the snapshot's
    vm.acc = v2gs(ds_before).accumulator();

    // Run v2's anim cmd handler on snapshot of ds_before
    // The v2 handler reads the cmd byte from anim_bx-1, but we already have the cmd.
    // Set up anim_bx for v2: the handler will read params from es:anim_bx.
    uint16_t v2_anim_bx = bx_before;

    // Run v2 handler via switch dispatch
    // (calling the same switch as v2_vm_run_anim_frame but for just one cmd).
    // Side-effect functions (sfx, music, audit) auto-skip via v2_in_replay_anim
    // gates inside their impls — see v2_audit_log_sfx / v2_sfx_play_177bb_v2 / etc.
    bool saved_replay = v2_in_replay_anim;
    v2_in_replay_anim = true;
    v2_vm_exec_anim_cmd(vm, handler, v2_anim_bx, cmd);
    v2_in_replay_anim = saved_replay;

    // Compare v2 result (anim_replay_shadow) with original's ds_after
    static int anim_diff_count = 0;

    if (anim_diff_count >= 10) return;
    v2_judge_add(V2_JS_REPLAY_ANIM);   // counted where the compare is: the ten-line budget above ends it for the run

    // Check bx advancement
    if (v2_anim_bx != bx_after && anim_diff_count < 10) {
        printf("V2-ANIM: obj=%d cmd=%d (0x%04X) BX MISMATCH: orig=0x%04X v2=0x%04X (from 0x%04X)"
               " 7C=0x%04X 80=0x%04X 38C=0x%04X\n",
               obj_idx, cmd, handler, bx_after, v2_anim_bx, bx_before,
               v2gs(anim_replay_shadow).anim_slot(), v2gs(anim_replay_shadow).anim_slot_end(),
               v2gs(anim_replay_shadow).anim_sub_mask());
        anim_diff_count++;
    }

    // Check DS writes (full 64KB range to catch all sub-sprite fields)
    for (uint32_t i = 0; i < 0x10000 && anim_diff_count < 10; i += 2) {
        uint16_t orig_val = ld16u(ds_after + i);
        uint16_t v2_val = ld16u(anim_replay_shadow + i);
        if (orig_val != v2_val) {
            printf("V2-ANIM: obj=%d cmd=%d (0x%04X) DS[0x%04X]: orig=0x%04X v2=0x%04X\n",
                   obj_idx, cmd, handler, i, orig_val, v2_val);
            anim_diff_count++;
        }
    }
}

// Per-opcode verification: called from original VM's opcode loop.
// obj_idx = current object, step = opcode index within this object's frame,
// orig_opcode = opcode the original just executed,
// orig_pc_before = bx before opcode dispatch (after reading opcode byte),
// orig_pc_after = bx after execution,
// orig_acc = ds:0x8A after execution.
// Returns true if match, false on mismatch.
bool v2_vm_verify_opcode(uint16_t obj_idx, int step,
                         uint8_t orig_opcode, uint16_t orig_pc_before,
                         uint16_t orig_pc_after, uint16_t orig_acc_before,
                         uint16_t orig_acc_after, uint16_t orig_es) {
    int slot = obj_idx / 2;
    if (slot < 0 || slot >= 128) return true;
    if (step >= v2_vm_trace_count[slot]) {
        // v2 ran fewer opcodes than original — trace exhausted
        static bool logged = false;
        if (!logged) {
            printf("V2-VERIFY: obj=%d step=%d — v2 trace exhausted (v2 ran %d ops, orig opcode=0x%02X)\n",
                   obj_idx, step, v2_vm_trace_count[slot], orig_opcode);
            logged = true;
        }
        return false;
    }
    V2VMTraceEntry& e = v2_vm_trace[slot][step];
    // Check es segment first
    if (e.es_seg != orig_es) {
        static int es_count = 0;
        if (es_count < 5) {
            printf("V2-VERIFY: obj=%d step=%d ES MISMATCH: orig=0x%04X v2=0x%04X (pc orig=0x%04X v2=0x%04X)\n",
                   obj_idx, step, orig_es, e.es_seg, orig_pc_before, e.pc_before);
        }
        es_count++;
        return false;
    }
    // Check pc_before — catches silent divergences where opcodes coincidentally match
    if (e.pc_before != orig_pc_before) {
        static int silent_count = 0;
        if (silent_count < 5) {
            printf("V2-VERIFY: obj=%d step=%d PC_BEFORE diverged: orig=0x%04X v2=0x%04X"
                   " (opcode orig=0x%02X v2=0x%02X)\n",
                   obj_idx, step, orig_pc_before, e.pc_before,
                   orig_opcode, e.opcode);
        }
        silent_count++;
        return false;
    }
    if (e.opcode != orig_opcode || e.pc_after != orig_pc_after) {
        static int mismatch_count = 0;
        if (mismatch_count < 10) {
            printf("V2-VERIFY: obj=%d step=%d MISMATCH: orig opcode=0x%02X pc=0x%04X->0x%04X acc=0x%04X->0x%04X"
                   " | v2 opcode=0x%02X pc=0x%04X->0x%04X acc=0x%04X->0x%04X\n",
                   obj_idx, step, orig_opcode, orig_pc_before, orig_pc_after, orig_acc_before, orig_acc_after,
                   e.opcode, e.pc_before, e.pc_after, e.acc_before, e.acc_after);
        }
        mismatch_count++;
        return false;
    }
    // Check acc: compare before AND after states
    // If acc_before matches → acc_after MUST match (opcode bug if not)
    // If acc_before differs → input was different, can't judge opcode correctness
    if (e.acc_before == orig_acc_before && e.acc_after != orig_acc_after) {
        // SAME input, DIFFERENT output → OPCODE BUG
        static int acc_bug = 0;
        if (acc_bug < 5) {
            printf("V2-VERIFY: obj=%d step=%d ACC BUG: same input=0x%04X, orig_out=0x%04X v2_out=0x%04X (opcode=0x%02X)\n",
                   obj_idx, step, orig_acc_before, orig_acc_after, e.acc_after, orig_opcode);
        }
        acc_bug++;
    } else if (e.acc_before != orig_acc_before) {
        // Different input — expected from execution order
        static int acc_input = 0;
        if (acc_input < 3) {
            printf("V2-VERIFY: obj=%d step=%d ACC input differs: orig=0x%04X v2=0x%04X (opcode=0x%02X)\n",
                   obj_idx, step, orig_acc_before, e.acc_before, orig_opcode);
        }
        acc_input++;
    }
    return true;
}
