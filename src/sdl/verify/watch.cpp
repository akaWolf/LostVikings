// watch.cpp — the listeners of the engine's watch points (engine/watch.h) in test mode: what is compared at a place
// where the two programs meet, and what the engine's side notes on its way there — the instructions of the script
// machines, the effects started, the strip bytes of a sprite. The game is built without this file's code.
#include <cstdint>
#include <cstdio>
#include "verify/watch.h"
#include "engine/engine.h"
#include "engine/memory.h"
#include "engine/vm_gen.h"   // v2_v2_anim_cmd_count
#include "headless/headless_dump.h"
#include "v2_ail.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"
#include "verify/ds_verify.h"
#include "verify/judge.h"
#include "verify/meet.h"
#include "verify/picture.h"
#include "verify/sfx_audit.h"
#include "verify/vm_trace.h"
#include "verify/world.h"

#ifndef V2_ONLY

// The animation commands each side has run since the last place.
static void v2_verify_anim_count(V2Place at) {
    // The engine's counter runs free (engine/vm_anim.cpp), as the original's does.
    static uint32_t orig_seen = 0, mine_seen = 0;
    const uint32_t orig = v2_orig_anim_cmd_count - orig_seen, mine = v2_v2_anim_cmd_count - mine_seen;
    orig_seen = v2_orig_anim_cmd_count;
    mine_seen = v2_v2_anim_cmd_count;
    v2_judge_add(V2_JS_ANIM_COUNT, orig);
    if (orig == mine) return;
    fprintf(stderr, "V2-ANIM-COUNT[f%d %s]: the original has run %u animation commands, the engine %u\n", g_engine.game_frame, v2_place_name(at), orig, mine);
#ifdef HEADLESS
    char text[80];
    snprintf(text, sizeof text, "%s: original %u, engine %u", v2_place_name(at), orig, mine);
    headless_dump_divergence("anim-count", g_engine.game_frame, text);
#endif
}

void v2_verify_place(V2Place at) {
    if (at == V2_AT_COLLISIONS) v2_judge_fault("15546", v2_vm_shadow_ds);   // V2_JUDGE_FAULT: the judge's own test (tests/judge_alive.sh)
    // What the two have noted comes first: it names the instruction where the worlds below can only say that they differ.
    v2_vm_trace_compare();
    v2_vm_coll_trace_compare();
    v2_verify_anim_count(at);
    v2_audit_compare();
    v2_verify_world(at);
    if (at == V2_AT_FRAME) v2_verify_far_seams();
}

void v2_verify_frame_begin(V2FrameBeginPoint at) {
    switch (at) {
    case V2_FRAME_BEGIN_ENTRY:
        v2_judge_fault_at_top();                    // V2_JUDGE_FAULT: the judge's own test (tests/judge_alive.sh)
        break;
    case V2_FRAME_BEGIN_COUNTED:
    case V2_FRAME_BEGIN_BEFORE_PUMP:
        break;
    case V2_FRAME_BEGIN_AFTER_PUMP:
        v2_ail_parity_verify(g_engine.game_frame);  // the calls into the driver and its register writes; the frame's counters start over
        break;
    case V2_FRAME_BEGIN_KEYS_TAKEN:
        v2_verify_audio_slots_symmetry(v2_vm_real_ds_ptr, v2_vm_shadow_ds, g_engine.game_frame);
        break;
    }
}

// A flip: the picture the game composes against the page that is shown.
void v2_watch_flip(GameState& g, const uint8_t* page, const uint8_t* composed) {
    if (!v2_fntest_running) v2_verify_picture(g, page, composed);
}

// The strip bytes a sprite's type handler is about to paint from: against the original's memory at the same
// address.
void v2_watch_sprite_strips(int16_t slot, uint16_t seg, uint16_t start, uint32_t n, const uint8_t* strips) {
    v2_judge_fault("strips", const_cast<uint8_t*>(strips));   // V2_JUDGE_FAULT (tests/judge_alive.sh)
    v2_verify_sprite_stream(slot, seg, start, n, strips);
}

// The world-script VM: an object's pass begins, before its animation update — a mark in the trace (opcode FEh).
void v2_watch_vm_object_begin(GameState& g, uint16_t obj) {
    v2_vm_trace_record_v2(obj, 0xFE, 0, 0, 0, 0, g.ds);
}

// An instruction of the world-script VM has run (the interpreter's loop and the executors' G_POST).
void v2_watch_vm_step_end(GameState& g, uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after,
                          uint16_t acc_before, uint16_t acc_after) {
    v2_vm_trace_record_v2(obj, opcode, pc_before, pc_after, acc_before, acc_after, g.ds);
}

// An instruction of the collision VM has run.
void v2_watch_coll_step_end(GameState& g, uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after) {
    v2_coll_trace_record_v2(obj, opcode, pc_before, pc_after, g.ds);
}

// An effect starts in the mirror: the sound audit's record of it. (The original's side notes its own from inside
// sub_177bb, and so do we from inside its replica: every caller is heard, the scripts' opcode, the pause, the level's
// way out.)
void v2_watch_sfx_start(uint16_t seq, uint16_t obj) { v2_audit_log_sfx(1, seq, obj); }

#endif   // !V2_ONLY
