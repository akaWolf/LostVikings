// probes_vik.cpp — V2_VIK_DBG: the forensics of the viking slots (the scene trio that disappeared after the vortex,
// the walk-in choreography of UX stage 1), taken out of the functions they stood in: the slots' line of the frame's
// head, the spawn calls with their outcome, the game mode init. Env-gated, silent otherwise.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "app/log.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/words.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"

// sub_11446: the game mode byte is read.
void v2_probe_vik_mode_init(GameState& g, uint16_t mode) {
    { // V2_VIK_DBG forensics (scene trio)
        static const bool vd = dbg::is_one("V2_VIK_DBG");
        if (vd) {
            // the engine's game_frame: engine/engine.h
            v2_log(Log::Probe, "VIKDBG f%d MODE-INIT level=%d mode=%02X spawn=(%d,%d) code=%04X anim=%04X pool0=%04X\n",
                    g.eng.game_frame, g.level(), mode,
                    (int16_t)g.spawn_x(), (int16_t)g.spawn_y(),
                    g.spawn_code(), g.spawn_anim(), g.spawn_pool0());
        }
    }
}

namespace {
// sub_13809 (the spawn of an object): V2_VIK_DBG=1: scene-spawn forensics (viking trio disappearing after the
// vortex, user report) — log every spawn call with its args and outcome. One flag for the five outcomes.
bool vik_spawn_dbg(void) {
    static const bool vik_dbg = dbg::is_one("V2_VIK_DBG");
    return vik_dbg != 0;
}
}  // namespace
// the gate of sub_13d30 denied the spawn, or the object table is full
void v2_probe_vik_spawn_denied(GameState& g, uint16_t type, uint16_t spawn_idx, uint16_t flags, const char* outcome) {
    if (vik_spawn_dbg()) v2_log(Log::Probe, "VIKDBG f%d SPAWN code=%04X di=%04X anim=%04X x=%d y=%d -> %s\n",
                             g.eng.game_frame, type, spawn_idx, flags,
                             (int16_t)g.text_col(), (int16_t)g.text_row(), outcome);
}
// a slot is found
void v2_probe_vik_spawn_slot(GameState& g, uint16_t type, uint16_t spawn_idx, uint16_t flags, uint16_t slot) {
    if (vik_spawn_dbg()) v2_log(Log::Probe, "VIKDBG f%d SPAWN code=%04X di=%04X anim=%04X x=%d y=%d -> slot=%04X\n",
                         g.eng.game_frame, type, spawn_idx, flags,
                         (int16_t)g.text_col(), (int16_t)g.text_row(), (uint16_t)slot);
}
// the template init or the sub-sprite allocation failed: the slot is freed
void v2_probe_vik_spawn_failed(uint16_t type, const char* outcome) {
    if (vik_spawn_dbg()) v2_log(Log::Probe, "VIKDBG f%d SPAWN code=%04X -> %s\n",
                             g_engine.game_frame, type, outcome);
}

// The frame's head (v2_game_loop_pre_vm), after the demo input tick.
void v2_probe_vik_slots(GameState& g) {
    // V2_VIK_DBG=1: viking-slot forensics for the scene trio bug — every 16
    // frames dump slots 0/2/4/6/8: flags/code_seg/pc/sprite_flags + mode.
    // V2_VIK_DBG=2: the same line EVERY frame (UX stage 1: the walk-in
    // choreography is tuned on the per-tick trajectories of the trio).
    {
        static const int vd = dbg::num_if_set("V2_VIK_DBG", 0);
        // the engine's game_frame: engine/engine.h
        if (vd && (vd >= 2 || (g.eng.game_frame % 16) == 0)) {
            v2_log(Log::Probe, "VIKDBG f%d SLOTS lvl=%d 25BA=%02X 3C2=%04X vp=(%d,%d) |",
                    g.eng.game_frame, g.level(), g.byte(0x25BA),
                    g.active_viking(),
                    (int16_t)g.word(DS_VIEWPORT_X),
                    (int16_t)g.word(DS_VIEWPORT_X + 2));
            for (uint16_t sl = 0; sl <= (vd >= 3 ? 0xFE : 10); sl += 2) {   // V2_VIK_DBG=3: every slot
                ObjMem o{g, sl};
                if (vd >= 3 && o.code_seg() == 0 && o.flags() == 0) continue;
                v2_log(Log::Probe, " [%d]cs=%04X fl=%04X pc=%04X anim=%04X as=%04X apc=%04X x=%d y=%d",
                        sl, o.code_seg(), o.flags(),
                        o.pc(), o.type(), o.spawn_idx(),
                        o.anim_pc(),
                        (int16_t)o.x_prev(), (int16_t)o.y_prev());
                uint16_t ss = o.sub_slot();
                if (ss && ss != 0xFFFF) {
                    ObjMem sub{g, ss};
                    v2_log(Log::Probe, "{sub=%04X sf=%04X off=%04X strips=%d sx=%d sy=%d}",
                            ss, sub.spr_flags(), sub.spr_off(),
                            sub.spr_strips(),
                            (int16_t)sub.spr_x(), (int16_t)sub.spr_y());
                }
            }
            v2_log(Log::Probe, "\n");
        }
    }
}
