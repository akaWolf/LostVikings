// vm_trace.cpp — the traces of test mode: every instruction of the script machines on both sides, compared where the
// two programs meet, and the replay of the original's animation commands.
//
// The worlds are compared whole at every place (verify/world.h); what the traces add is the instruction: between two
// places a pass runs some hundreds of them, and a script may store a wrong value and take it back.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include "verify/vm_trace.h"
#include "app/leave.h"
#include "engine/ds_hash.h"
#include "engine/engine.h"
#include "engine/fntest.h"   // a script's segment given by its bytes (v2_fntest_seg_at)
#include "engine/memory.h"
#include "engine/sound.h"
#include "engine/vm_core.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/words.h"
#include "headless/headless_dump.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_hash_hot.h"     // (IV) -O2 island for the hash kernels
#include "v2_render_funcs.h"
#include "verify/judge.h"
#include "verify/meet.h"

uint32_t v2_orig_anim_cmd_count = 0;   // bumped by the original's animation loop (seg000 3091h)

namespace {
// An object's fields — they lie at scattered offsets —, for the quick localization of a difference.
uint32_t obj_hash(const uint8_t* ds, uint16_t obj_idx) {
    uint32_t h = 0;
    static const uint16_t offs[] = {
        OBJ_CODE_SEG, OBJ_PC, OBJ_ALT_PC, OBJ_MOVED_BY, OBJ_WIDTH, OBJ_HEIGHT, OBJ_BBOX_Y0, OBJ_BBOX_Y1,
        OBJ_BBOX_X0, OBJ_BBOX_X1, OBJ_FLAGS, OBJ_HEALTH, OBJ_DAMAGE, OBJ_KIND, OBJ_CLASS_BITS, OBJ_ANIM_DX,
        OBJ_ANIM_DY, OBJ_SPAWN_ARG, OBJ_SPAWN_IDX, OBJ_TYPE, OBJ_TIMER, OBJ_WORLD_X, OBJ_WORLD_Y, OBJ_VEL_X_MAX,
        OBJ_VEL_Y_MAX, OBJ_TILE_CLASS, OBJ_PARENT, OBJ_CHILD, OBJ_SPRITE_BASE, OBJ_STATE_187D, OBJ_EVENT, OBJ_EVENT_ARG,
        OBJ_STATE_18F5, 0x191D, OBJ_VEL_X, OBJ_VEL_Y, OBJ_FRAC_X, OBJ_FRAC_Y, OBJ_ANIM_PC, OBJ_SUB_SLOT,
        OBJ_SUB_END, OBJ_SUB_COUNT, OBJ_X_PREV, OBJ_Y_PREV, OBJ_COLL_BITS, OBJ_HALF_W, OBJ_HALF_H,
    };
    for (size_t k = 0; k < sizeof(offs) / sizeof(offs[0]); k++) {
        h = h * 131 + ld16u(ds + obj_idx + offs[k]);
    }
    return h;
}
// The render map, which the scripts store into: the original's bytes on its side, the engine's buffer on ours. As long
// as the allocation; 0 — there is none.
uint32_t fs_hash(uint8_t* ds, bool mine) {
    const uint16_t fs_seg = v2gs(ds).seg_fs();
    const uint32_t bytes = fs_seg && v2_m2c_base ? (uint32_t)v2_get_alloc_size_para(fs_seg) * 16 : 0;
    if (!bytes) return 0;
    return v2h_mem_hash(mine ? g_engine.mem.fs : v2_m2c_base + (uint32_t)fs_seg * 16, bytes > 0xC080 ? 0xC080 : bytes);   // (IV) -O2 kernel
}

// An instruction as it left the machine.
struct Step {
    uint16_t obj;
    uint8_t  opcode;
    uint16_t pc_before, pc_after, acc_before, acc_after;
    uint16_t es_seg, flags, x, y, cur_obj, text_col;      // for the report
    uint32_t ds_hash, obj_hash, fs_hash;                  // behind it: the data segment, the object's fields, the render map
};
constexpr int STEPS = 50000;                              // more than any pass runs; a full trace says so
constexpr int KEPT = 200;                                 // ... and so many images of the data segment, behind a trace's first instructions
struct Trace {
    const char* who;
    Step step[STEPS];
    uint8_t ds[KEPT][0x10000];
    int n;
};
Trace g_orig{"original", {}, {}, 0}, g_mine{"engine  ", {}, {}, 0};

void record(Trace& t, uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint16_t acc_before, uint16_t acc_after, uint8_t* ds) {
    if (t.n >= STEPS) {
        static bool said = false;
        if (!said) { said = true; fprintf(stderr, "V2-TRACE: more than %d instructions between two places, the rest is not compared one by one\n", STEPS); }
        return;
    }
    if (t.n < KEPT) memcpy(t.ds[t.n], ds, 0x10000);
    Step& e = t.step[t.n++];
    e.obj = obj; e.opcode = opcode;
    e.pc_before = pc_before; e.pc_after = pc_after;
    e.acc_before = acc_before; e.acc_after = acc_after;
    e.es_seg = ld16u(ds + obj + OBJ_CODE_SEG);
    e.flags = ld16u(ds + obj + OBJ_FLAGS);
    e.x = ld16u(ds + obj + OBJ_WORLD_X);
    e.y = ld16u(ds + obj + OBJ_WORLD_Y);
    e.cur_obj = v2gs(ds).cur_obj();
    e.text_col = v2gs(ds).text_col();
    e.ds_hash = v2_ds_hash(ds);
    e.obj_hash = obj_hash(ds, obj);
    e.fs_hash = fs_hash(ds, &t == &g_mine);
}
void print(const Trace& t, int i, const char* mark) {
    const Step& e = t.step[i];
    fprintf(stderr, "  [%d] %s %s obj=%d op=%02X pc=%04X→%04X acc=%04X→%04X es=%04X fl=%04X x=%04X y=%04X 42=%04X 6C=%04X dsH=%08X objH=%08X fsH=%08X\n",
            i, mark, t.who, e.obj, e.opcode, e.pc_before, e.pc_after, e.acc_before, e.acc_after, e.es_seg, e.flags, e.x, e.y, e.cur_obj, e.text_col,
            e.ds_hash, e.obj_hash, e.fs_hash);
}
// What is not the same in two steps at one index; nullptr — nothing.
const char* step_differs(const Step& o, const Step& m) {
    if (o.obj != m.obj) return "OBJ";
    if (o.opcode != m.opcode) return "OP";
    if (o.pc_before != m.pc_before || o.pc_after != m.pc_after) return "PC";
    if (o.acc_after != m.acc_after) return "ACC";
    if (o.ds_hash != m.ds_hash) return "DS-HASH";
    if (o.obj_hash != m.obj_hash) return "OBJ-HASH";
    if (o.fs_hash != m.fs_hash) return "FS-HASH";
    return nullptr;
}
}  // namespace

void v2_vm_trace_record_orig(uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint16_t acc_before, uint16_t acc_after, uint8_t* ds) {
    record(g_orig, obj, opcode, pc_before, pc_after, acc_before, acc_after, ds);
}
void v2_vm_trace_record_v2(uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint16_t acc_before, uint16_t acc_after, uint8_t* ds) {
    record(g_mine, obj, opcode, pc_before, pc_after, acc_before, acc_after, ds);
}

void v2_vm_trace_compare() {
    const int shared = g_mine.n < g_orig.n ? g_mine.n : g_orig.n;
    v2_judge_add(V2_JS_TRACE_MAIN, (uint64_t)shared);
    int at = 0;
    const char* why = nullptr;
    while (at < shared && !(why = step_differs(g_orig.step[at], g_mine.step[at]))) at++;
    if (!why && g_orig.n != g_mine.n) why = "LENGTH";
    if (why) {
        fprintf(stderr, "V2-TRACE[f%d %s]: FIRST MISMATCH (%s) at instruction %d of %d (original) and %d (engine)\n", g_engine.game_frame,
                v2_place_name(v2_place_next()), why, at, g_orig.n, g_mine.n);
        for (int i = at > 5 ? at - 5 : 0; i < at; i++) { print(g_orig, i, "OK "); print(g_mine, i, "OK "); }
        for (int i = at; i < at + 8; i++) {
            if (i < g_orig.n) print(g_orig, i, i == at ? "BAD" : "   ");
            if (i < g_mine.n) print(g_mine, i, i == at ? "BAD" : "   ");
        }
        if (at < shared && at < KEPT) {
            int n = 0;
            for (uint32_t a = 0; a < 0x10000; a += 2) {
                if (v2_ds_hash_skip(a)) continue;
                const uint16_t o = ld16u(g_orig.ds[at] + a), m = ld16u(g_mine.ds[at] + a);
                if (o != m && n++ < 40) fprintf(stderr, "  behind it ds:%04X original %04X, engine %04X\n", a, o, m);
            }
            fprintf(stderr, "  behind it %d words of the data segment differ\n", n);
        }
#ifdef HEADLESS
        char text[160];
        const Step& s = at < g_orig.n ? g_orig.step[at] : g_mine.step[at];
        snprintf(text, sizeof text, "%s: %s at instruction %d of %d/%d, obj=%d op=%02X pc=%04X", v2_place_name(v2_place_next()), why, at, g_orig.n, g_mine.n,
                 s.obj, s.opcode, s.pc_before);
        headless_dump_divergence("trace", g_engine.game_frame, text);
#endif
        if (!v2_judge_muted("trace")) v2_leave_running(1);
    }
    g_mine.n = g_orig.n = 0;
}

// ============================================================================
// The collision VM: every instruction with a hash of the words it works on — the scratch words and the objects' columns.
// ============================================================================
namespace {
struct CollStep { uint16_t obj; uint8_t opcode; uint16_t pc_before, pc_after; uint32_t hash; };
constexpr int COLL_STEPS = 40000;
struct CollTrace { CollStep step[COLL_STEPS]; int n; };
CollTrace g_coll_orig, g_coll_mine;

uint32_t coll_hash(const uint8_t* ds) {
    uint32_t h = 2166136261u;
    for (uint16_t a = 0x30; a < 0x90; a++)   h = (h ^ ds[a]) * 16777619u;
    for (uint32_t a = 0x1300; a < 0x1C80; a++) h = (h ^ ds[a]) * 16777619u;
    return h;
}
void coll_record(CollTrace& t, uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, const uint8_t* ds) {
    if (t.n >= COLL_STEPS) {
        static bool said = false;
        if (!said) { said = true; fprintf(stderr, "V2-COLL-TRACE: more than %d instructions between two places, the rest is not compared one by one\n", COLL_STEPS); }
        return;
    }
    t.step[t.n++] = {obj, opcode, pc_before, pc_after, coll_hash(ds)};
}
bool same(const CollStep& a, const CollStep& b) {
    return a.obj == b.obj && a.opcode == b.opcode && a.pc_before == b.pc_before && a.pc_after == b.pc_after && a.hash == b.hash;
}
}  // namespace

void v2_coll_trace_record_orig(uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint8_t* ds) {
    coll_record(g_coll_orig, obj, opcode, pc_before, pc_after, ds);
}
void v2_coll_trace_record_v2(uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint8_t* ds) {
    coll_record(g_coll_mine, obj, opcode, pc_before, pc_after, ds);
}

void v2_vm_coll_trace_compare() {
    const int shared = g_coll_mine.n < g_coll_orig.n ? g_coll_mine.n : g_coll_orig.n;
    v2_judge_add(V2_JS_TRACE_COLL, (uint64_t)shared);
    int at = 0;
    while (at < shared && same(g_coll_orig.step[at], g_coll_mine.step[at])) at++;
    if (at < shared || g_coll_orig.n != g_coll_mine.n) {
        fprintf(stderr, "V2-COLL-TRACE[f%d %s]: FIRST MISMATCH at instruction %d of %d (original) and %d (engine)\n", g_engine.game_frame,
                v2_place_name(v2_place_next()), at, g_coll_orig.n, g_coll_mine.n);
        for (int i = at > 4 ? at - 4 : 0; i < at + 4; i++) {
            const CollTrace* side[2] = { &g_coll_orig, &g_coll_mine };
            for (int k = 0; k < 2; k++)
                if (i < side[k]->n) {
                    const CollStep& e = side[k]->step[i];
                    fprintf(stderr, "  [%d] %s obj=%04X op=%02X pc=%04X->%04X hash=%08X%s\n", i, k ? "engine  " : "original", e.obj, e.opcode, e.pc_before,
                            e.pc_after, e.hash, i == at ? "  <--" : "");
                }
        }
#ifdef HEADLESS
        char text[160];
        const CollStep& s = at < g_coll_orig.n ? g_coll_orig.step[at] : g_coll_mine.step[at];
        snprintf(text, sizeof text, "%s: instruction %d of %d/%d, obj=%04X op=%02X pc=%04X", v2_place_name(v2_place_next()), at, g_coll_orig.n, g_coll_mine.n,
                 s.obj, s.opcode, s.pc_before);
        headless_dump_divergence("coll-trace", g_engine.game_frame, text);
#endif
        if (!v2_judge_muted("coll-trace")) v2_leave_running(1);
    }
    g_coll_mine.n = g_coll_orig.n = 0;
}

// ============================================================================
// The animation commands of the original, replayed: each on a copy of the state it ran on.
// ============================================================================
void v2_vm_replay_anim_cmd(uint8_t* ds_before, uint8_t* ds_after, uint8_t* es_ptr,
                           uint16_t obj_idx, uint8_t cmd, uint16_t bx_before, uint16_t bx_after) {
    if (!v2_vm_table_initialized || cmd > 0x1A) return;
    if (!v2_vm_real_ds_ptr) return;

    // The hook's copy of the state before the command is the segment alone; the bytes behind it are taken as the
    // original has them now (ds_after is its DS in its flat memory) — what a word read at FFFFh reaches there.
    static uint8_t image[V2_DS_IMAGE_SIZE];
    memcpy(image, ds_before, 0x10000);
    memcpy(image + 0x10000, ds_after + 0x10000, V2_DS_BEHIND);

    GameState replay{image};
    V2VM vm{replay};
    vm.es = v2_fntest_seg_at(replay, es_ptr);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = obj_idx;
    vm.slot = obj_idx / 2;
    vm.running = true;
    vm.carry = false;
    vm.pc = 0; // not used by anim cmds
    // The replay's accumulator is the replay image's word (its VM runs on that state): it starts from the snapshot's
    vm.acc = v2gs(ds_before).accumulator();

    // One command through the switch v2_vm_run_anim_frame runs them by; bx stands behind the command's byte. What it
    // would do outside the state — an effect, the music — is not done a second time (v2_in_replay_anim).
    const uint16_t handler = ld16u(v2_vm_real_ds_ptr + 0x86E6 + cmd * 2);
    uint16_t bx = bx_before;
    const bool saved_replay = v2_in_replay_anim;
    v2_in_replay_anim = true;
    v2_vm_exec_anim_cmd(vm, handler, bx, cmd);
    v2_in_replay_anim = saved_replay;
    v2_judge_fault("anim", image);           // V2_JUDGE_FAULT (tests/judge_alive.sh)
    v2_judge_add(V2_JS_REPLAY_ANIM);

    char first[120] = "";
    int n = 0;
    auto differs = [&](const char* text) {
        if (n == 0) {
            fprintf(stderr, "V2-ANIM[f%d]: obj=%d cmd=%d (%04X) from %04X, slots %04X..%04X mask %04X:\n", g_engine.game_frame, obj_idx, cmd, handler, bx_before,
                    v2gs(image).anim_slot(), v2gs(image).anim_slot_end(), v2gs(image).anim_sub_mask());
            snprintf(first, sizeof first, "obj=%d cmd=%d from %04X: %s", obj_idx, cmd, bx_before, text);
        }
        if (n++ < 20) fprintf(stderr, "  %s\n", text);
    };
    // The replay starts no effect (command 2, 77B2h): what the original's start has left in the words of the sound driver —
    // the slots, its handles, its five records, up to 0A378h — it has not.
    const bool sounds = handler == 0x77B2;
    char text[80];
    if (bx != bx_after) { snprintf(text, sizeof text, "bx original %04X, engine %04X", bx_after, bx); differs(text); }
    if (memcmp(ds_after, image, 0x10000) != 0)
        for (uint32_t a = 0; a < 0x10000; a += 2) {
            const uint16_t o = ld16u(ds_after + a), m = ld16u(image + a);
            if (o == m || (sounds && a >= 0x98E4 && a < 0xA378)) continue;
            snprintf(text, sizeof text, "ds:%04X original %04X, engine %04X", a, o, m);
            differs(text);
        }
#ifdef HEADLESS
    if (n) headless_dump_divergence("anim-cmd", g_engine.game_frame, first);
#endif
}
