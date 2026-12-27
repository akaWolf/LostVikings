// watch.cpp — who listens to the engine's watch points (engine/watch.h) in every build, the game too: the mirror's
// own invariants and post-conditions, and the debug probes (debug/probes*.cpp). Test mode's compares with the
// original listen in verify/watch.cpp; where both listen at one point, this file calls test mode's part first.
#include <cstdint>
#include <cstdio>
#include "engine/watch.h"
#include "debug/coverage.h"
#include "debug/probes.h"
#include "presenter.h"   // input_keys_v2
#include "render.h"      // input_keys
#include "verify/watch.h"   // test mode's parts of the points listened at here (and their stand-ins in the game)
#ifndef V2_ONLY
#include "verify/sfx_audit.h"   // the final reports of test mode
#endif

namespace {
// The mirror's own invariants: object bounds, the page roles, object references.
void v2_watch_invariants(GameState& g) {
    v2_vm_verify_object_consistency(g);
    v2_vm_verify_page_state(g);
    v2_vm_verify_object_refs(g);
}
}  // namespace

// The frame's begin (v2_phase_frame_begin).
void v2_watch_frame_begin(V2FrameBeginPoint at) {
#ifndef V2_ONLY
    v2_verify_frame_begin(at);
#endif
    switch (at) {
    case V2_FRAME_BEGIN_ENTRY:
        v2_probe_hw_wp_channel();
        break;
    case V2_FRAME_BEGIN_COUNTED:
        v2_probe_phase_log();
        v2_probe_pw_frame();
        v2_probe_ladder_snap();
        v2_probe_ladder_frame();
        break;
    case V2_FRAME_BEGIN_BEFORE_PUMP:
        v2_probe_gs_roundtrip();
        break;
    case V2_FRAME_BEGIN_AFTER_PUMP:
        v2_probe_gs_invariants();
        break;
    case V2_FRAME_BEGIN_KEYS_TAKEN:
        break;
    }
}

// The VM stores a word into the shadow DS — reported while armed, and armed while a listener wants the stores.
bool v2_watch_ds_write_armed = v2_probe_nextlvl_armed();
void v2_watch_ds_write(uint16_t obj, uint16_t pc, uint16_t addr, uint16_t val, const GameState& g) {
    v2_probe_nextlvl_write(obj, pc, addr, val, g);
}

// The end of a frame (v2_phase_frame_end, its work done).
void v2_watch_frame_end(GameState& g) { v2_watch_invariants(g); }

// The level is loaded (the end of v2_load_level_11080, the mirror of sub_11080).
void v2_watch_level_loaded(GameState& g) {
    // B3: post-condition verify on input-layer state after v2_load_level_11080.
    // Two classes of fields:
    //   (a) Explicitly cleared by orig sub_11080 (verified seg000:3740-3741+10E5):
    //       0x86DE word_30bbe, 0x03B6 word_28896, 0x03B8 word_28898 → MUST = 0
    //   (b) NOT cleared by orig — orig leaves stale, overwritten by next sub_12352:
    //       0x03BA word_2889a → orig value is whatever sub_12352 last computed
    //   (c) m2c-port-specific SDL adapter held trackers:
    //       input_keys, input_keys_v2 → must be 0 (v2_load_level_11080 explicit sync)
    {
        struct { uint16_t off; const char* name; } cleared[] = {
            {0x86DE, "shadow_30bbe"},
            {0x03B6, "current_input"},
            {0x03B8, "edge_input"},
        };
        for (auto& c : cleared) {
            uint16_t v = g.word(c.off);
            if (v != 0) {
                static bool _logged[3] = {0};
                int idx = (&c - cleared);
                if (!_logged[idx]) {
                    _logged[idx] = true;
                    fprintf(stderr, "V2-INPUT-POST-11080: shadow[0x%04X] (%s) = 0x%04X (expected 0, orig clears here)\n",
                        c.off, c.name, v);
                }
            }
        }
        uint16_t ik = input_keys.load(std::memory_order_relaxed);
        uint16_t ikv = input_keys_v2.load(std::memory_order_relaxed);
        if (ik != 0 || ikv != 0) {
            static bool _logged_ik = false;
            if (!_logged_ik) {
                _logged_ik = true;
                fprintf(stderr, "V2-INPUT-POST-11080: input_keys=0x%04X input_keys_v2=0x%04X (expected 0,0 — v2 SDL adapter sync)\n",
                    ik, ikv);
            }
        }
    }
}

// The run's final reports — before an _exit that passes the atexit handlers by. Test mode: the effects started, the
// opcode coverage, the judge's counts; the game: the opcode coverage (it has no original to compare with).
void v2_watch_final_reports(void) {
#ifndef V2_ONLY
    v2_exit_reports();
#else
    v2_dump_opcode_coverage();
#endif
}
