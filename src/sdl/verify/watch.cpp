// watch.cpp — the listener of the engine's watch points (engine/watch.h) in test mode: at each point the mirror is
// compared with what the original's side recorded there — and what those compares need at the point is done (the
// wait for the render thread's tick, the snapshots' input bit, the judge's fault injection). The game is built
// without this file's code.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include "engine/watch.h"
#include "engine/engine.h"
#include "engine/level.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/vm_gen.h"   // v2_ds_hash (the generated declarations)
#include "engine/words.h"
#include "headless/headless_dump.h"
#include "v2_ail.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_render_funcs.h"   // v2_m2c_base
#include "verify/ds_verify.h"
#include "verify/judge.h"
#include "verify/psnap.h"
#include "verify/render_compare.h"
#include "verify/sfx_audit.h"
#include "verify/vm_trace.h"
#include "verify/watch.h"

#ifndef V2_ONLY

// v2_game_loop_post_vm is ALSO the SF1 body of the transition render
// (v2_level_init_render_115d2, mirroring orig sub_115d2). On that path the
// MAIN_AFTER_* phase snaps must NOT be compared: orig takes those snaps only
// on the MAIN-loop pass (seg000 eips 0x3C..0x48), so a transition-path
// compare pairs v2's post-transition state against the frame-head snaps of
// a DIFFERENT execution point — a structural mispair, not a real divergence
// (repro: synthetic mid-frame RETURN, op_0F sets [334]|=1, v2 runs the
// transition chain inside the first PRE_SUB_1086F signal while orig runs
// its own transition only after dispatching that cmd; both worlds converge
// the same frame). The transition path keeps its OWN paired T_SF* snap
// series inside v2_level_init_render_115d2 — coverage is unchanged there.
void v2_watch_main_step(GameState& g, V2MainStep step) {
    static const struct { const char* hash_label; int snap; const char* where; } STEP[] = {
        { "after-sub_1386b", V2_PSNAP_MAIN_AFTER_1386B, "v2_game_loop_post_vm after-sub_1386b" },
        { "after-sub_1625d", V2_PSNAP_MAIN_AFTER_1625D, "v2_game_loop_post_vm after-sub_1625d" },
        { "after-sub_15546", V2_PSNAP_MAIN_AFTER_15546, "v2_game_loop_post_vm after-sub_15546" },
        { "after-sub_13916", V2_PSNAP_MAIN_AFTER_13916, "v2_game_loop_post_vm after-sub_13916" },
        { "after-sub_1064b", V2_PSNAP_MAIN_AFTER_1064B, "v2_game_loop_post_vm after-sub_1064b" },
    };
    if (step == V2_MAIN_AFTER_15546)
        v2_judge_fault("15546", g.ds);         // V2_JUDGE_FAULT: the judge's own test (tests/judge_alive.sh)
    if (g.eng.in_115d2_transition_render) return;
    v2_postvm_check_hash(g.ds, STEP[step].hash_label, (int)step);
    if (step == V2_MAIN_AFTER_15546) v2_vm_verify_collision(g.ds);
    v2_compare_phase_snap(STEP[step].snap, STEP[step].where);
}

// TRANSITION VERIFY: compare sub-sprite Y before VM, after VM, after sub_11080
// Wider verify: check ALL sub-sprite Y range (0x74D..0x84D) + page copies
void v2_watch_transition(GameState& g, V2TransitionPoint at) {
    static const char* const LABEL[] = { "before-VM", "after-VM", "after-11080" };
    const char* label = LABEL[at];
    if (v2_vm_real_ds_ptr) {
        v2_judge_add(V2_JS_TRANSITION);
        uint8_t* r = v2_vm_real_ds_ptr;
        int dc = 0;
        for (uint16_t off = OBJ_SPRITE_Y; off < OBJ_SPRITE_OFF && dc < 10; off += 2) {
            uint16_t rv = ld16u(r + off), sv = g.word(off);
            if (rv != sv) {
                if (dc == 0) fprintf(stderr, "V2-TRANSITION[%s] level=%04X diffs:\n", label, g.level());
                fprintf(stderr, "  0x%04X: orig=%04X v2=%04X\n", off, rv, sv);
                dc++;
            }
        }
        if (dc == 0) fprintf(stderr, "V2-TRANSITION[%s]: sub-sprite Y MATCH\n", label);
        else {
            fprintf(stderr, "V2-TRANSITION[%s]: %d diffs total\n", label, dc);
            // Also dump full DS diff around sub-sprite area for analysis
            fprintf(stderr, "  Full DS diff (first 20 mismatches):\n");
            int fc = 0;
            for (uint32_t i = 0; i < 0x10000 && fc < 20; i += 2) {
                uint16_t rv2 = ld16u(r + i), sv2 = g.word(i);
                if (rv2 != sv2) {
                    fprintf(stderr, "    DS[%04X]: orig=%04X v2=%04X\n", (uint16_t)i, rv2, sv2);
                    fc++;
                }
            }
            fflush(stderr);
            // Continue instead of exit — transition diffs expected
        }
        fflush(stderr);
    }
    if (at == V2_TRANSITION_AFTER_11080 && v2_vm_real_ds_ptr) {
        fprintf(stderr, "V2-TRANSITION: table_end after-11080: shadow=%04X orig=%04X\n",
            g.obj_count(), ld16u(v2_vm_real_ds_ptr + DS_OBJ_COUNT));
    }
}

// The frame's begin (v2_phase_frame_begin): test mode's part of the point — the listener of every build
// (debug/watch.cpp, v2_watch_frame_begin) calls it before its own.
void v2_verify_frame_begin(V2FrameBeginPoint at) {
    switch (at) {
    case V2_FRAME_BEGIN_ENTRY:
        v2_judge_fault("frame", v2_vm_shadow_ds);   // V2_JUDGE_FAULT: the judge's own test (tests/judge_alive.sh)
        break;
    case V2_FRAME_BEGIN_COUNTED:
        break;
    case V2_FRAME_BEGIN_BEFORE_PUMP:
        v2_audit_reset_fire_counters();
        break;
    case V2_FRAME_BEGIN_AFTER_PUMP:
        // AIL call-parity + OPL-stream parity barrier check (both worlds
        // quiescent here; resets the per-frame counters).
        v2_ail_parity_verify(g_engine.game_frame);
        break;
    case V2_FRAME_BEGIN_KEYS_TAKEN:
        v2_verify_audio_slots_symmetry(v2_vm_real_ds_ptr, v2_vm_shadow_ds, g_engine.game_frame);
        break;
    }
}

// The mirror at a phase's entry against the original's snapshot of the phase before it.
void v2_watch_phase_entry(V2PhaseAt at) {
    switch (at) {
    case V2_AT_PRE_VM:
        // PSNAP compare: at v2_phase_pre_vm entry, v2 shadow should match orig's
        // FRAME_BEGIN snapshot (= state right before any pre-VM work).
        v2_compare_phase_snap(V2_PSNAP_FRAME_BEGIN, "v2_phase_pre_vm");
        break;
    case V2_AT_VM:
        // PSNAP compare: v2 shadow at VM phase entry should match orig PRE_VM_END snap
        // (= both have just finished pre-VM work). Catches divergence in pre-VM.
        v2_compare_phase_snap(V2_PSNAP_PRE_VM_END, "v2_phase_vm");
        break;
    case V2_AT_POST_VM:
        // PSNAP compare: v2 shadow should match orig VM_END (both just finished main VM).
        v2_compare_phase_snap(V2_PSNAP_VM_END, "v2_phase_post_vm");
        break;
    case V2_AT_RENDER1:
        // PSNAP compare: v2 shadow should match orig POST_VM_END.
        v2_compare_phase_snap(V2_PSNAP_POST_VM_END, "v2_phase_render1");
        break;
    case V2_AT_POST_FLIP1:
        // PSNAP compare: catches divergence in render1 (sub_1DE05/sub_1DD9C/sub_1c8f1/sub_1e0c7/sub_16775).
        v2_compare_phase_snap(V2_PSNAP_RENDER1_END, "v2_phase_post_flip1");
        break;
    case V2_AT_RENDER2:
        // PSNAP compare: catches divergence in post_flip1 (12e16/15530/10704/12fcb/12d2c).
        v2_compare_phase_snap(V2_PSNAP_POST_FLIP1_END, "v2_phase_render2");
        break;
    case V2_AT_POST_FLIP2:
        // PSNAP compare: catches divergence in render2.
        v2_compare_phase_snap(V2_PSNAP_RENDER2_END, "v2_phase_post_flip2");
        break;
    case V2_AT_RENDER3:
        // PSNAP compare: catches divergence in post_flip2 (10753/13c0c/12fd0/11792/101be).
        v2_compare_phase_snap(V2_PSNAP_POST_FLIP2_END, "v2_phase_render3");
        // The probe compares against the orig-DAC shadow (drawPalette,
        // fed by the m2c OUT 3C8/3C9 mirror sites). In V2_ONLY those sites are
        // not compiled, the orig DAC stays zeros, and every set color reported
        // as "diverged" — structural noise, not a verify signal. Verify builds
        // keep the probe unchanged.
        v2_palette_probe(v2_vm_shadow_ds);
        break;
    case V2_AT_FRAME_END:
        // Per-frame divergence + stuck-state verify (gameplay-level only)
        v2_frame_end_verify();
        break;
    }
}

// The end of v2_phase_pre_vm.
void v2_watch_pre_vm_end(void) {
    // Post-pre_vm DS compare: both orig and v2 have done their pre-VM functions.
    // Real DS = after orig sub_12352..sub_1673c. Shadow DS = after v2 pre_vm.
    static int pre_vm_frame = 0;
    pre_vm_frame++;
    if (v2_vm_real_ds_ptr) {
        v2_judge_add(V2_JS_PRE_VM_DS);
        uint8_t* real = v2_vm_real_ds_ptr;
        uint8_t* shad = v2_vm_shadow_ds;
        int ds_diffs = 0;
        for (uint32_t i = 0; i < 0x10000; i += 2) {
            uint16_t rv = ld16u(real + i);
            uint16_t sv = ld16u(shad + i);
            if (rv != sv) {
                if (v2_ds_hash_skip(i)) continue;
                if (ds_diffs == 0) {
                    fprintf(stderr, "V2-PRE-VM-CMP[f%d]: level=0x%04X DIFFS:\n", pre_vm_frame,
                            v2gs(real).level());
                }
                if (ds_diffs < 20)
                    fprintf(stderr, "  0x%04X: real=%04X shadow=%04X\n", (uint16_t)i, rv, sv);
                ds_diffs++;
            }
        }
        // Only print summary if there are actual diffs (avoid 600+ "diffs=0" lines/run)
        if (ds_diffs > 0) {
            fprintf(stderr, "V2-PRE-VM-CMP[f%d]: total diffs=%d\n", pre_vm_frame, ds_diffs);
            fflush(stderr);
        }
        // ITEM-TRAP: log ds:0x3E4..0x402 (HUD item slots) + 0x3FC mirror when changed
        // — comparing real (orig) vs shadow (v2) slot-by-slot.
        {
            int item_diffs = 0;
            for (int i = 0; i < 0x18; i += 2) {
                uint16_t r3e4 = v2gs(real).hud_items(i / 2);
                uint16_t s3e4 = v2gs(shad).hud_items(i / 2);
                uint16_t r3fc = v2gs(real).hud_items_prev(i / 2);
                uint16_t s3fc = v2gs(shad).hud_items_prev(i / 2);
                if (r3e4 != s3e4 || r3fc != s3fc) {
                    if (item_diffs == 0)
                        fprintf(stderr, "ITEM-TRAP[f%d]: HUD slot diffs:\n", pre_vm_frame);
                    fprintf(stderr, "  slot=%d ds:0x3E4+%d real=%04X v2=%04X | ds:0x3FC+%d real=%04X v2=%04X\n",
                        i/2, i, r3e4, s3e4, i, r3fc, s3fc);
                    item_diffs++;
                }
            }
        }

        // Also compare animation segment (ES data)
        uint16_t anim_seg = v2gs(real).seg_anim();
        if (anim_seg != 0 && v2_m2c_base) {
            uint8_t* real_anim = v2_m2c_base + ((uint32_t)anim_seg << 4);
            int anim_diffs = 0;
            for (uint32_t j = 0; j < 0xC000 && anim_diffs < 5; j += 2) { // only bytecode range, 0xC000+ is VGA rendering data
                uint16_t ra = ld16u(real_anim + j);
                uint16_t sa = ld16u(g_engine.mem.animdata + j);
                if (ra != sa) {
                    if (anim_diffs == 0)
                        fprintf(stderr, "V2-ANIM-CMP[f%d]: seg=%04X DIFFS:\n", pre_vm_frame, anim_seg);
                    fprintf(stderr, "  anim[0x%04X]: real=%04X shadow=%04X\n", (uint16_t)j, ra, sa);
                    anim_diffs++;
                }
            }
            if (anim_diffs > 0)
                fprintf(stderr, "V2-ANIM-CMP: total anim diffs=%d+\n", anim_diffs);
        }
    }
}

// The VM phase (v2_phase_vm): before the pass over the objects, and after it.
void v2_watch_vm_begin(void) {
    memset(v2_vm_step_per_obj, 0, sizeof(v2_vm_step_per_obj));
    static int _vm_frame = 0; _vm_frame++;
    // Animdata compare at es:94D7 to find when it diverges
    if (v2_m2c_base && v2_vm_real_ds_ptr) {
        uint16_t anim_seg = ld16u(v2_vm_real_ds_ptr + DS_SEG_ANIM);
        if (anim_seg) {
            uint8_t* orig_anim = v2_m2c_base + (uint32_t)anim_seg * 16;
            uint8_t orig_byte = orig_anim[0x94D7];
            uint8_t v2_byte = g_engine.mem.animdata[0x94D7];
            static bool _anim_diverged = false;
            if (orig_byte != v2_byte && !_anim_diverged) {
                _anim_diverged = true;
                fprintf(stderr, "V2-ANIM-DIVERGE[f%d]: es:94D7 orig=%02X v2=%02X\n",
                    _vm_frame, orig_byte, v2_byte);
                // Dump surrounding bytes
                fprintf(stderr, "  orig[94D0..94DF]:");
                for (int i = 0; i < 16; i++) fprintf(stderr, " %02X", orig_anim[0x94D0+i]);
                fprintf(stderr, "\n  v2  [94D0..94DF]:");
                for (int i = 0; i < 16; i++) fprintf(stderr, " %02X", g_engine.mem.animdata[0x94D0+i]);
                fprintf(stderr, "\n");
            }
        }
    }
    v2_trace_len = 0;
    v2_coll_trace_len = 0;
}
void v2_watch_vm_end(void) {
    // Anim cmd count verify
    { static int _acf = 0; _acf++;
      // The mirror's counter runs free (engine/vm_anim.cpp): the frame's share is what it gained since this
      // compare looked last — the count the mirror's anim commands made between two VM phases.
      static uint32_t seen = 0;
      const int v2_count = (int)(uint32_t)(v2_v2_anim_cmd_count - seen);
      seen = v2_v2_anim_cmd_count;
      if (v2_vm_real_ds_ptr) {   // test mode: the game build has no original, its count stays 0
          v2_judge_add(V2_JS_ANIM_COUNT);
          if (v2_orig_anim_cmd_count != v2_count) {
              fprintf(stderr, "V2-ANIM-COUNT[f%d]: MISMATCH orig=%d v2=%d\n",
                  _acf, v2_orig_anim_cmd_count, v2_count);
          }
      }
      v2_orig_anim_cmd_count = 0;
    }
    // Full DS compare right after both VMs complete, before post-VM
    { static int _pvf = 0; _pvf++;
      if (v2_vm_real_ds_ptr) {
          v2_judge_add(V2_JS_AFTER_VM_DS);
          uint8_t* r = v2_vm_real_ds_ptr;
          GameState& g = g_game;
          int dc = 0;
          for (uint32_t i = 0; i < 0x10000 && dc < 10; i += 2) {
              if (v2_ds_hash_skip(i)) continue;
              uint16_t rv = ld16u(r + i), sv = g.word(i);
              if (rv != sv) {
                  fprintf(stderr, "V2-AFTER-VM[f%d]: DIFF 0x%04X r=%04X s=%04X\n", _pvf, (uint16_t)i, rv, sv);
                  dc++;
              }
          }
          if (dc > 0) fprintf(stderr, "V2-AFTER-VM[f%d]: level=0x%04X %d diffs\n",
              _pvf, g.level(), dc);
      }
    }
}

// The post-VM phase (v2_phase_post_vm): at its entry, before the post-VM chain (v2_game_loop_post_vm) and after it.
void v2_watch_post_vm(V2PostVmPoint at, uint16_t ds_val) {
    switch (at) {
    case V2_POST_VM_ENTRY:
        // SFX audit L1: per-frame count check (orig vs v2 SFX call counts).
        // Called at frame boundary (post-VM) — by now both threads have processed VM ops.
        v2_audit_check_frame_end();
        v2_audit_periodic();  // L2 match every 60 frames
        break;
    case V2_POST_VM_BEFORE_CHAIN:
        // Wait for one render-thread tick — render thread runs orig render_callback
        // (clears real[0x7EFE]) + v2_render_callback (clears shadow[0x7EFE]) back-to-back.
        // Without this wait, v2 game thread (which doesn't block in signal_phase like
        // orig main does) may run trace_compare before render thread cycles, catching
        // shadow[0x7EFE]=4 while real was already cleared during orig's prior signal
        // blocking. Wait ensures both real and shadow are in same post-cycle state.
        // V2_ONLY: render.cpp doesn't run → tick never increments → wait always times
        // out at full 50ms → 50ms wasted per frame. No verify in V2_ONLY anyway.
        {
            uint64_t start_tick = v2_render_tick.load(std::memory_order_acquire);
            std::unique_lock<std::mutex> lk(v2_render_tick_mutex);
            v2_render_tick_cv.wait_for(lk, std::chrono::milliseconds(50), [&]{
                return v2_render_tick.load(std::memory_order_acquire) > start_tick;
            });
        }
        break;
    case V2_POST_VM_AFTER_CHAIN:
        // Collision-VM trace compare — placed AFTER v2_game_loop_post_vm,
        // because v2's collision VM (v2_run_collision_vm) runs inside it. orig's
        // collision ran earlier (before the post-VM barrier), so both traces are
        // populated here. First mismatch pinpoints the diverging collision op.
        v2_vm_coll_trace_compare();
        v2_vm_verify_subsprites(ds_val);
        v2_vm_verify_fs(ds_val);
        // Trace comparison: both orig and v2 VM have finished, compare opcode traces.
        // Disabled in V2_ONLY: orig doesn't run, orig_trace stays empty, would always mismatch.
        v2_vm_trace_compare();
        break;
    }
}

// The end of v2_phase_post_flip1 (after sub_10130's vsync wait).
void v2_watch_post_flip1_end(void) {
    GameState& g = g_game;
    // Post-flip1 DS compare: detect render-phase diffs
    if (v2_vm_real_ds_ptr) {
        static int _pf1f = 0; _pf1f++;
        v2_judge_add(V2_JS_POST_FLIP1);
        {
            uint32_t h_orig = v2_ds_hash(v2_vm_real_ds_ptr);
            uint32_t h_v2 = v2_ds_hash(g.ds);
            if (h_orig != h_v2) {
                fprintf(stderr, "V2-POST-FLIP1[f%d]: DS HASH MISMATCH orig=%08X v2=%08X\n", _pf1f, h_orig, h_v2);
                // Find first differing addresses (NO skip filter — show ALL diffs)
                int dc = 0;
                for (uint32_t i = 0; i < 0x10000 && dc < 10; i += 2) {
                    uint16_t rv = ld16u(v2_vm_real_ds_ptr + i);
                    uint16_t sv = g.word(i);
                    if (rv != sv) {
                        fprintf(stderr, "  0x%04X: orig=%04X v2=%04X%s\n", (uint16_t)i, rv, sv,
                            v2_ds_hash_skip(i) ? " [SEG]" : "");
                        dc++;
                    }
                }
            }
        }
    }
}

// The end of v2_phase_render3 (after the third page flip).
void v2_watch_render3_end(void) {
    // A2: per-frame render-buffer compare orig drawBuffer vs the engine's frame.render_buf.
    // Both formats are 1-byte-per-pixel linear (m2c port flattened VGA Mode X).
    // Catches render bugs (e.g., dialog cut-off, ladder palette anim)
    // that don't show as DS divergence — pixel-level only.
    v2_verify_render_buf(g_engine.game_frame);
}

// The end of v2_phase_post_flip3: the mirror against the original's POST_FLIP3_END snapshot.
void v2_watch_post_flip3_end(void) {
    v2_compare_phase_snap(V2_PSNAP_POST_FLIP3_END, "v2_phase_post_flip3 (end)");
}

// The way out to DOS: the state a quit leaves is compared like any frame's — nothing would look at it behind the exit.
void v2_watch_quit(void) {
    if (!v2_vm_real_ds_ptr) return;
    v2_judge_add(V2_JS_QUIT);
    int n = 0;
    char first[96] = "";
    for (uint32_t i = 0; i < 0x10000; i += 2) {
        const uint16_t rv = ld16u(v2_vm_real_ds_ptr + i), sv = ld16u(v2_vm_shadow_ds + i);
        if (rv == sv || v2_ds_hash_skip(i)) continue;
        if (n == 0) snprintf(first, sizeof first, "addr=0x%04X real=%04X v2=%04X", i, rv, sv);
        if (n++ < 20) fprintf(stderr, "V2-QUIT-DS: 0x%04X real=%04X shadow=%04X\n", i, rv, sv);
    }
    fprintf(stderr, "V2-QUIT-DS: the game leaves for DOS at frame %d, %d words differ\n", g_engine.game_frame, n);
#ifdef HEADLESS
    if (n) headless_dump_divergence("quit", g_engine.game_frame, first);
#endif
}

// A frame phase is done (v2_run_phase; the blocking phases report nothing).
void v2_watch_phase_done(const char* phase_name, bool frame_end) {
    v2_phase_verify(phase_name);
    if (frame_end) v2_phase_verify_frame++;
}

// The first frame of a freshly loaded level (v2_level_init_render_115d2, the mirror of sub_115d2): the mirror
// against the original's transition-frame snapshots.
void v2_watch_level_init_render(V2LevelInitPoint at) {
    switch (at) {
    case V2_LEVEL_INIT_AFTER_VM:
        // PSNAP compare: at this point v2 has finished SF1 main VM. Should match
        // orig snap[T_SF1_VM_END] taken at orig sub_115d2 eip 0x15D5 (after sub_14207).
        v2_compare_phase_snap(V2_PSNAP_T_SF1_VM_END, "v2_level_init_render_115d2 SF1 post-VM");
        break;
    case V2_LEVEL_INIT_AFTER_POST_VM:
        // PSNAP compare: v2 has finished SF1 post-VM (sub_1386b..sub_1064b + sub_12fc6).
        // Should match orig snap[T_SF1_POSTVM_END] at eip 0x15E7.
        v2_compare_phase_snap(V2_PSNAP_T_SF1_POSTVM_END, "v2_level_init_render_115d2 SF1 post-postvm");
        break;
    case V2_LEVEL_INIT_AFTER_PF1:
        // PSNAP compare: after PF1.
        v2_compare_phase_snap(V2_PSNAP_T_SF1_PF1_END, "v2_level_init_render_115d2 SF1 post-PF1");
        break;
    case V2_LEVEL_INIT_AFTER_PF2:
        // PSNAP compare: after PF2 (eip 0x1608).
        v2_compare_phase_snap(V2_PSNAP_T_SF1_PF2_END, "v2_level_init_render_115d2 SF1 post-PF2");
        break;
    case V2_LEVEL_INIT_AFTER_PF3:
        // PSNAP compare: after PF3 (eip 0x162F = end of SF2).
        v2_compare_phase_snap(V2_PSNAP_T_SF2_PF_END, "v2_level_init_render_115d2 SF2 post-PF");
        break;
    case V2_LEVEL_INIT_AFTER_PF4:
        // PSNAP compare: after PF4 (eip 0x1659 = end of SF3).
        v2_compare_phase_snap(V2_PSNAP_T_SF3_PF_END, "v2_level_init_render_115d2 SF3 post-PF");
        break;
    case V2_LEVEL_INIT_AFTER_PF5:
        // PSNAP compare: SF4 final flush (eip 0x1677).
        v2_compare_phase_snap(V2_PSNAP_T_SF4_END, "v2_level_init_render_115d2 SF4 final");
        break;
    }
}

// The level load (v2_load_level_11080, the mirror of sub_11080) at its entry.
void v2_watch_level_load_entry(void) {
    // Invalidate cross-scenario snapshots: when sub_11080 runs (level transition),
    // orig main loop is bypassed, so the orig_post_vm_entry snapshot from a previous
    // frame's main loop becomes invalid for comparison against v2_level_init_render_115d2 internal
    // state. Without this, _postvm_diverge_trap(\"entry\") fires false-positive diffs
    // (e.g. addr=0x14E4 cross-scenario). Re-enabled when next main-loop sub_1386b runs.
    v2_invalidate_postvm_snaps();
}

// The level load after sub_173c7 set the scroll tracking up.
void v2_watch_level_load_scroll_ready(GameState& g, uint16_t new_level) {
    // FS compare with SNAPSHOT (taken right after orig sub_173c7, before game loop modifies it)
    if (v2_orig_fs_after_173c7_valid && new_level == 0x002B) {
        v2_orig_fs_after_173c7_valid = false;
        v2_judge_add(V2_JS_LEVEL_LOAD);
        uint16_t cols = g.map_bp();
        uint16_t rows = g.map_height();
        uint32_t fs_size = (uint32_t)cols * rows * 8;
        if (fs_size > 0x6000) fs_size = 0x6000;
        int d = 0;
        for (uint32_t i = 0; i < fs_size; i += 2) {
            uint16_t rv = ld16u(v2_orig_fs_after_173c7 + i);
            uint16_t sv = ld16u(g.eng.mem.fs + i);
            if (rv != sv) { if(d<10) { if(d==0) fprintf(stderr,"V2-FS-SNAP-173c7:\n");
                fprintf(stderr,"  FS[%04X]: snap=%04X v2=%04X\n",(uint16_t)i,rv,sv); } d++; }
        }
        fprintf(stderr,"V2-FS-SNAP-173c7: %d diffs\n",d);
    }
}

// The level load after its first frame (sub_115d2).
void v2_watch_level_load_first_frame(GameState& g) {
    // Verify sub_115d2 output: compare v2 shadow with orig snapshot
    if (v2_115d2_snapshot_valid) {
        v2_115d2_snapshot_valid = false; // one-shot
        v2_judge_add(V2_JS_LEVEL_LOAD);
        uint8_t* snap = v2_115d2_snapshot;
        int dc = 0;
        for (uint32_t i = 0; i < 0x10000 && dc < 20; i += 2) {
            if (v2_ds_hash_skip(i)) continue;  // centralized skip list
            uint16_t rv = ld16u(snap + i), sv = g.word(i);
            if (rv != sv) {
                if (dc == 0) fprintf(stderr, "V2-115d2-VERIFY: level=%04X DIFFS:\n",
                    g.level());
                fprintf(stderr, "  DS[%04X]: orig=%04X v2=%04X\n", (uint16_t)i, rv, sv);
                dc++;
            }
        }
        if (dc == 0) fprintf(stderr, "V2-115d2-VERIFY: level=%04X MATCH (0 diffs)\n",
            g.level());
        else fprintf(stderr, "V2-115d2-VERIFY: %d diffs total\n", dc);
        fflush(stderr);
    }
}

// The level is loaded (debug/watch.cpp's post-conditions of the input layer call this between their own two parts).
void v2_verify_level_loaded_input(GameState& g) {
    // 0x03BA: symmetric check vs real_ds (orig leaves stale, v2 must match).
    if (v2_vm_real_ds_ptr) {
        uint16_t s_3BA = g.input_prev();
        uint16_t r_3BA = ld16u(v2_vm_real_ds_ptr + 0x03BA);
        if (s_3BA != r_3BA) {
            static bool _logged_3ba = false;
            if (!_logged_3ba) {
                _logged_3ba = true;
                fprintf(stderr, "V2-INPUT-POST-11080: shadow[0x03BA]=0x%04X != real[0x03BA]=0x%04X (orig leaves stale, v2 should match)\n",
                    s_3BA, r_3BA);
            }
        }
    }
}

// An action bit of the keyboard word changed on the shadow DS: the stored phase snapshots follow (render.cpp writes
// the original's word at the same event).
void v2_watch_input_bit(uint16_t bit, bool press) {
    v2_patch_all_snaps_input(bit, press);
}

// The strip bytes a sprite's type handler is about to paint from: against the original's memory at the same
// address.
void v2_watch_sprite_strips(int16_t slot, uint16_t seg, uint16_t start, uint32_t n, const uint8_t* strips) {
    v2_judge_fault("strips", const_cast<uint8_t*>(strips));   // V2_JUDGE_FAULT (tests/judge_alive.sh)
    v2_verify_sprite_stream(slot, seg, start, n, strips);
}

// The world-script VM: an object's pass is entered.
void v2_watch_vm_object_entry(GameState& g, uint16_t obj_idx) {
    // Debug: verify shadow vs real DS for animation update flag
    if (v2_vm_real_ds_ptr) {
        uint8_t* real = v2_vm_real_ds_ptr;
        uint16_t shadow_flags = g.obj_at(obj_idx).flags();
        uint16_t real_flags = ld16u(real + obj_idx + OBJ_FLAGS);
        uint16_t shadow_32F = g.transition();
        uint16_t real_32F = v2gs(real).transition();
        bool shadow_update = (shadow_flags & 0x200) || (shadow_32F != 0);
        bool real_update = (real_flags & 0x200) || (real_32F != 0);
        if (obj_idx == 0 && shadow_update != real_update) {
            // ds:0x32F can differ at this verify point because v2 pre-VM INC's it
            // before original's sub_10138 does. Use snapshot taken before pre-VM.
            uint16_t snap_32F = g.eng.pre_vm_transition;
            bool snap_update = (shadow_flags & 0x200) || (snap_32F != 0);
            if (snap_update != real_update) {
                static bool flag_dbg = false;
                if (!flag_dbg) {
                    flag_dbg = true;
                    printf("V2-VM: FLAG MISMATCH obj=0: shadow=0x%04X/0x%04X(snap:%04X) real=0x%04X/0x%04X\n",
                           shadow_flags, shadow_32F, snap_32F, real_flags, real_32F);
                }
            }
        }
    }
}

// The world-script VM: an object's pass begins, before its animation update.
void v2_watch_vm_object_begin(GameState& g, uint16_t obj, int slot) {
    // Record pre-animation DS hash (opcode=0xFE marker, before animation update)
    // Trace records are only consumed by trace_compare (needs orig side) —
    // skipped in V2_ONLY like the per-opcode record below (64KB memcpy each).
    v2_vm_trace_record_v2(obj, v2_vm_step_per_obj[slot], 0xFE,
                          0, 0, 0, 0, g.ds); // opcode 0xFE = pre-anim marker
}

// An instruction of the world-script VM is about to run (the interpreter's loop and the executors' G_PRE).
V2WatchStep v2_watch_vm_step_begin(GameState& g, uint16_t obj) {
    // Snapshot DS hashes BEFORE opcode runs — used for hash-before verify.
    // Skipped in V2_ONLY: traces are never compared, hashes are pure overhead
    // (~64KB scan per opcode ≈ 100MB/frame at 1600 ops/frame).
    V2WatchStep before;
    before.ds_hash = v2_ds_hash(g.ds);
    before.obj_hash = v2_obj_hash(g.ds, obj);
    return before;
}

// The instruction has run (the interpreter's loop and the executors' G_POST).
void v2_watch_vm_step_end(const V2WatchStep& before, GameState& g, uint16_t obj, int slot, uint8_t opcode,
                          uint16_t pc_before, uint16_t pc_after, uint16_t acc_before, uint16_t acc_after,
                          uint16_t es) {
    // Record trace entry for ALL opcodes — used by trace_compare to find first
    // divergence between orig and v2. Heavy: 64KB memcpy + 4 hashes per opcode
    // (~1600 ops/frame ≈ 100MB+hash work/frame). Skipped in V2_ONLY where orig
    // isn't running and traces are never compared.
    {
      v2_vm_trace_record_v2_ext(obj, v2_vm_step_per_obj[slot]++, opcode,
                            pc_before, pc_after, acc_before, acc_after, g.ds,
                            before.ds_hash, before.obj_hash);
    }

    // Record trace for per-opcode verification
    int& cnt = v2_vm_trace_count[slot];
    if (cnt < V2_VM_TRACE_MAX) {
        v2_vm_trace[slot][cnt].opcode = opcode;
        v2_vm_trace[slot][cnt].pc_before = pc_before + 1;
        v2_vm_trace[slot][cnt].pc_after = pc_after;
        v2_vm_trace[slot][cnt].acc_before = acc_before;
        v2_vm_trace[slot][cnt].acc_after = acc_after;
        v2_vm_trace[slot][cnt].es_seg = es;
        cnt++;
    }
}

// Watch list: addresses scanned for changes around every opcode dispatch.
// Keep in sync with _postvm_diverge_trap watch list.
// 0x14E5/0x150D/0x1765 = obj 0 Y_start/Y_end/Y_world specifically (track per-obj fields).
static const uint16_t v2_coll_watch_addrs[] = { 0x0034, 0x0036, 0x14E4, 0x150C, 0x1764, OBJ_BBOX_Y0, OBJ_BBOX_Y1, OBJ_WORLD_Y };
static const int v2_coll_watch_count = (int)(sizeof(v2_coll_watch_addrs)/sizeof(v2_coll_watch_addrs[0]));
static_assert(sizeof(v2_coll_watch_addrs) == sizeof(V2WatchCollStep::pre), "the token of the collision step carries one word per watched address");

// An instruction of the collision VM is about to run: the watched words before it.
V2WatchCollStep v2_watch_coll_step_begin(GameState& g) {
    V2WatchCollStep before;
    uint16_t* pre_w = before.pre;
    for (int wi = 0; wi < v2_coll_watch_count; wi++)
        pre_w[wi] = g.word(v2_coll_watch_addrs[wi]);
    return before;
}

// The instruction has run.
void v2_watch_coll_step_end(const V2WatchCollStep& before, GameState& g, uint16_t obj_si, uint8_t opcode,
                            uint16_t pc_before, uint16_t pc_after) {
    // Collision-VM trace coverage — record every collision opcode for
    // index-by-index compare against orig (v2_vm_coll_trace_compare).
    {
        v2_coll_trace_record_v2(obj_si, opcode, pc_before, pc_after, g.ds);
    }
    const uint16_t* pre_w = before.pre;
    for (int wi = 0; wi < v2_coll_watch_count; wi++) {
        uint16_t post_w = g.word(v2_coll_watch_addrs[wi]);
        if (post_w != pre_w[wi]) {
            v2_coll_ring_push(v2_orig_post_vm_frame, obj_si, v2_coll_watch_addrs[wi],
                              opcode, pc_before, pre_w[wi], post_w);
        }
    }
}

// The frame state is reset (every frame's begin; the init path's full frame): the per-slot ring starts over.
void v2_watch_vm_frame_update(void) {
    memset(v2_vm_trace_count, 0, sizeof(v2_vm_trace_count));
}

// An effect starts in the mirror: the SFX audit's record of it (the original's side logs its own from inside
// sub_177bb, seg000).
void v2_watch_sfx_start(uint16_t seq, uint16_t obj) {
    // Compute deterministic handle: same input on orig + v2 → same handle.
    // obj from VM context (cur_obj = ds[0x42]).
    // the engine's game_frame: engine/engine.h
    int fire_idx = v2_audit_v2_next_fire_idx(obj);
    uint16_t handle = v2_audit_compute_handle(seq, obj, g_engine.game_frame, fire_idx);
    (void)handle;   // the deterministic-handle slot store is gone with the SDL pool — nothing takes the handle
    // Audit log: mirror orig sub_177bb internal audit hook (seg000:16352).
    // Orig logs from inside sub_177bb so all callers (op_sound + pause/inventory/
    // transition mirror sites) get audited. v2 must do the same here, NOT at
    // wrapper level (fx::play_sfx vs play_sfx_no_audit), to capture all paths.
    // Without this, audit shows false "missing in v2" for seq=0x00/0x01 fired
    // by pause entry / sub_11cbb arrow handlers via play_sfx_no_audit.
    v2_audit_log_sfx(1 /* v2 */, seq, obj);
}

// The frame of the original's post-VM records, for the probes that print it.
int v2_verify_orig_frame(void) { return v2_orig_post_vm_frame; }

#endif   // !V2_ONLY
