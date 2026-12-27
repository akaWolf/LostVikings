// loop.cpp — the frame loop: its phases, the blocking loops (viking switch, pause, the prompts), the game thread.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <SDL2/SDL.h>
#include "engine/loop.h"
#include "app/log.h"
#include "app/lvx.h"
#include "app/parallax.h"
#include "app/ui_service.h"
#include "debug/probes.h"
#include "debug/vars.h"
#include "engine/camera.h"
#include "engine/ds_hash.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/host.h"
#include "engine/hud.h"
#include "engine/input.h"
#include "engine/level.h"
#include "engine/memory.h"
#include "engine/objects.h"
#include "engine/palette.h"
#include "engine/sound.h"
#include "engine/startup.h"
#include "engine/text.h"
#include "engine/video.h"
#include "engine/vm_collision.h"
#include "engine/vm_core.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/vm_ops.h"
#include "engine/watch.h"
#include "headless/headless_dump.h"
#include "headless/headless_main.h"
#include "net/coop_engine.h"
#include "render.h"
#include "presenter.h"
#include "v2_ail.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_input_recorder.h"
#include "v2_main.h"
#include "v2_native_opl.h"
#include "v2_net.h"   // UX stage 8 step 3: the per-frame hash of the lockstep
#include "v2_obj_view.h"
#include "v2_render_funcs.h"
#include "compose.h"
#include "v2_snes_sound.h"   // UX stage 10: the SNES DE sound option (hooks below)
#include "v2_stats.h"   // FRAME DELAY: the delay and the misses (STATS)
#include "v2_timing.h"
#include "v2_ui.h"
#include "engine/words.h"

// (The mark of the frame's pre_vm input read — set around it, for the lockstep's image points — is the engine's
// input_main_read, engine/engine.h.)

// Forward declarations: what this file uses above its definition. (Nothing outside this file uses these; what other
// files use is in loop.h.)
void v2_render_callback(GameState& g);
void v2_run_pause_entry(GameState& g);
bool v2_run_pause_loop_iter_exit(GameState& g);
extern std::atomic<int64_t> v2_dbg_signal_phase_calls;
extern std::atomic<int64_t> v2_dbg_phase_complete;
static bool v2_pw_gate_1041c(const GameState& g); // fwd (V2_ONLY phase + fn-test)

// ============================================================================
// sub_10130: VGA vsync wait. Original (DOS, eip 0x0130-0x0137):
//   loop: cmp word_3287c, 1; jge loop; retn
// word_3287c was DEC'd by the VGA vertical-retrace interrupt (sub_1797b)
// at ~60Hz, which also dispatched palette writes via off_17974[word_303DE]
// (sub_10fe6 / sub_10ffc / nullsub_1).
//
// Port architecture: no real vsync interrupt — game thread + render thread.
// Previously render thread imitated the interrupt by DEC'ing shadow[0xA39C]
// and dispatching shadow palette async. That raced with trace_compare
// snapshots (taken at op-N moments in respective game threads): if render
// fired between orig snapshot and v2 snapshot, the two saw different DEC
// counts → forced 0xA39C / 0x7EFE into v2_ds_hash_skip.
//
// Fix: render thread no longer touches DS. v2_vsync_wait_10130 (this function)
// sleeps one vsync (~16ms) and then calls v2_render_callback, which is
// the v2 mirror of orig sub_1797b (DEC word_3287c + palette dispatch on
// shadow). This mirrors orig sub_10130 m2c calling sub_1797b on real.
// Each game thread mutates its own DS only — orig writes match orig
// DECs 1:1, v2 mirror writes match v2 mirror DECs 1:1 → snapshots agree
// byte-for-byte. Game pacing stays ~60 FPS because game code calls
// sub_10130 at every page-flip site.
// ============================================================================
void v2_vsync_wait_10130(GameState& g) {
    v2_cc_v2_hit(0);   // M1 call-parity CC_10130
    v2_probe_flip_wait(g);                  // V2_FLIPTRACE: the entry counter of this wait
    {
        // Groove trap: always record (see the flip-site note).
        // the engine's game_frame: engine/engine.h
        v2_flipring_push(2, (uint16_t)g.eng.game_frame,
                         g.vsync_count(), 0,
                         __builtin_return_address(0));
    }
    while ((int16_t)g.vsync_count() >= 1) {
        if (need_quit) return;
        // Native AIL: the DOS INT8 kept firing during vsync waits - every
        // blocking loop in the game funnels through here (fades, transitions,
        // level loads), so pumping per wait iteration keeps the sequencer fed
        // instead of building tick debt that would burst-replay afterwards
        // (user-audible: notes held long / swallowed around transitions).
        // V2_ONLY only: in default/verify mode ticks come solely from the
        // FRAME_BEGIN barrier so both worlds observe identical tick counts
        // at every mirrored chain call (deterministic frame pacing).
#ifdef V2_ONLY
        v2_ail_pump(g);
#endif
        v2_host_retrace_wait(g);      // the display's pace (engine/host.h)
        v2_render_callback(g);        // mirrors orig sub_10130 → sub_1797b call
    }
}
static bool v2_pw_iter_body(GameState& g);
static void v2_pw_post_loop(GameState& g);

// (The flag that gated v2_render_callback until the shadow DS was initialized — the callback ran on the render
// thread then — was set where the DS image is loaded, with the engine's world_loaded: the callback asks that.)

// sub_100bb (seg000): Render pass 3 + post-flip 3 + frame end. DEAD CODE (0 direct callers).
// In original, this is the tail of the main game loop (loc_1001E). In v2, it's split into
// v2_phase_render3 + v2_phase_post_flip3. The code below is the exact replica for reference.
// Verified with seg000 lines 104-136 (eip 0x00BB..0x012D).
// Forward decl issue prevents calling render functions here; v2 phases handle this.
//
// static void v2_render_pass3_100bb(uint8_t* s) {
//     v2_bg_latch_1de05(s);                              // 104 call sub_1DE05
//     v2_game_loop_post_render(s);                  // 105-106 call sub_165AA + sub_16661
//     v2_late_sprites_1dd9c(s);                              // 107 call sub_1DD9C
//     v2_dirty_tile_scan_1c8f1(s, 0xFFFE);                     // 108-109 mov ax,FFFEh; call sub_1C8F1
//     v2_glyph_flush_1e0c7(s);                              // 110 call sub_1E0C7
//     v2_page_flip_16775(s);                              // 111 call sub_16775
//     *(uint16_t*)(s + 0x8734) = 0;                 // 112 mov word_30C14, 0
//     v2_audio_tick_108c8(s);                              // 113 call sub_108C8
//     // sub_10350                                   // 114 call sub_10350 (transition)
//     // sub_1086f                                   // 115 call sub_1086F (cmd buffer)
//     if (s[0x91AA] == 1) {                         // 116-118 cmp byte_3168A,1; jnz skip
//         s[0x91AA] = 0;                            //   mov byte_3168A, 0
//         // INT 3 — debug trap, commented           //   int 3
//     }
//     // loc_100F7: level transition logic           // 122-136
//     if ((int16_t)*(uint16_t*)(s+0x25AD) < 0x25    // cmp word_2AA8D, 25h
//         && *(uint16_t*)(s+0x202) != 0) {          // test word_286E2
//         if (s[0x91AB] == 1) {                     // cmp byte_3168B, 1
//             *(uint16_t*)(s+0x334) |= 1;           // or word_28814, 1
//             int16_t ax = (int16_t)*(uint16_t*)(s+0x25AD) - 1;
//             if (ax < 0) ax = 0;
//             *(uint16_t*)(s+0x25C9) = (uint16_t)ax;// mov word_2AAA9, ax
//         }
//     }
// }

// v2 level loader — split into 2 phases matching original call order.
// Phase 1: sub_111b1 (template + level header)
// Phase 2: sub_11204 (tile/graphics chunks)
// Original order in sub_11080: sub_111b1 → sub_111df → sub_12ce4 → sub_117ad → sub_11204
// (The level loaded last is the engine's current_level, engine/engine.h: FFFFh until the first load.)

// Mirror orig render_callback (sub_1797b at seg000:0x7999) on SHADOW DS.
// Called from render.cpp render thread at ~60Hz. Does what orig render thread
// does on real_ds: DECs word_3287c (ds:0xA39C) and dispatches palette via
// off_17974[word_303DE]. Makes v2 architecturally match orig's async behavior
// — both have SAME race conditions on ds:0x7EFE so verify hashes converge
// instead of diverging due to orig clearing async while v2 stays static.
void v2_render_callback(GameState& g) {
    if (!g.eng.world_loaded) return;
    // Mirror orig sub_1797b (eip 0x7980..0x79A6):
    //   TEST byte_317df, 0xFF; JZ ret  ← gate (palette flip enable)
    //   TEST cs:byte_128A8, 0xFF; JNZ ret  ← skip flag
    //   OUT(0x3C0, 0x33)               ← VGA attribute controller select pixel pan
    //   al = byte_317CE                 ← shadow[0x92EE]
    //   OUT(0x3C0, al)                 ← write pixel pan value
    //   m2c-added: myDrawInfo->myPixelOffset = al / 2
    //   DEC word_3287C
    //   palette dispatch via off_17974[word_303DE]
    if (g.pan_gate_b() != 0) {                    // byte_317df at ds:0x92F2 (gate)
        // CRTC pixel pan mirror — the presenter's buffer offset follows (engine/host.h v2_host_pixel_pan)
        v2_host_pixel_pan(g, g.pixel_pan_b());    // al = byte_317CE at ds:0x92EE
    }
    // Match orig sub_1797b: unconditional DEC (wraps at 0 to 0xFFFF). Shadow
    // had a `> 0` guard that caused divergence — orig real wraps freely.
    g.vsync_count(g.vsync_count() - 1);
    // off_17974[word_303DE]: 0=nullsub_1, 2=sub_10ffc, 4=sub_10fe6.
    // sub_10fe6/sub_10ffc clear shadow[0x7EFE] = 0.
    uint16_t pal_mode = g.pal_req();
    v2_probe_ladder_vsync(g, pal_mode);     // V2_LADDER_TRACE: which palette path serviced this vsync
    if (pal_mode == 4) v2_pal_dac_write_10fe6(g);
    else if (pal_mode == 2) v2_pal_anim_10ffc(g);
    // The DAC goes to the presenter on every dispatch tick (engine/host.h v2_host_dac says why).
    if (pal_mode == 2 || pal_mode == 4) v2_host_dac(g);
}

// ============================================================================
// V2 Game Loop — replicate pre-VM procedures on shadow DS.
// Most check flags and return immediately. Only active ones modify state.
// ============================================================================


// sub_10138, 0138..0157 and 0164: the first flag that is set of 4, 1 and 2 — in that order — is the one that is answered.
//   0138 mov ax, [334h]
//   013B test ax, 4 / jnz loc_10164: and [334h], 0FFFBh — the wait; the other flags stay for the next time
//   0140 test ax, 1 / jnz loc_10151 — the level ds:25C9h, whatever flag 2 says
//   0145 test ax, 2 / jnz loc_1014B: mov [25C9h], 25h — every viking is dead: the shore; and on into loc_10151
//   014A retn
//   0151 mov [334h], 0 — and what follows is the transition's (v2_run_transition_chain)
V2FrameAsks v2_frame_flags_10138(GameState& g) {
    const uint16_t flags = g.frame_flags();
    if (flags & 4) {
        g.frame_flags(flags & 0xFFFB);
        return V2FrameAsks::Wait;
    }
    if (!(flags & 1)) {
        if (!(flags & 2)) return V2FrameAsks::Nothing;
        g.level_load(0x25);
    }
    g.frame_flags(0);
    return V2FrameAsks::Load;
}

// loc_10169: the wait's turns, until a button of the C0C0h mask. In test mode the original turns it and signals each
// turn (V2_PHASE_VIKING_SWITCH_LOOP); the game build turns it here.
void v2_viking_wait_10169(GameState& g) {
#ifdef V2_ONLY
    while (!need_quit)
        if (v2_run_viking_switch_loop(g)) break;           // a button: sub_12352 once more (0191), and back
#else
    (void)g;
#endif
}

// Mirror orig sub_10138 loc_10151 transition chain (bits 0/1 path):
//   1. word_28814 = 0                (mov word_28814, 0)
//   2. sub_1774f                      (level-exit music dispatch via off_3285A[ds:0x25B9 & 0xFF])
//   3. INC word_2880F                (frame counter)
//   4. sub_14207                      (FULL VM pass)
//   5. JMP sub_11080                  (level loader, never returns to sub_10138)
// Called from:
//   - v2_game_loop_pre_vm buttons&3 path (when transition flag set at frame start)
//   - v2 sub_10138 mirror inside v2_cmd_loop_1086f (when transition flag set during cmd loop)
void v2_run_transition_chain(GameState& g) {
    // 1. word_28814 = 0  (orig line 2206): v2_frame_flags_10138 has done it
    // 2. sub_1774f: level-exit music dispatch via off_3285A[ds:0x25B9 & 0xFF]
    v2_music_dispatch(g, 0x25B9);
            if (v2_snes_lane(g)) v2_snes_snd_level_exit(g.level());   // UX stage 10: $87F9 by head+6
    // 3. INC word_2880F (ds:0x032F)
    g.transition((uint16_t)(g.transition() + 1));
    // 4. sub_14207: full VM pass (with priority object loop)
    v2_vm_pass_14207(g);   // extracted exact sweep (live [372]/[376] re-reads)
    // 5. JMP sub_11080: level loader. Loads new level, clears state, runs sub_12345.
    v2_load_level_11080(g);
    // Update g.eng.current_level so FRAME_BEGIN doesn't re-run v2_load_level_11080.
    g.eng.current_level = g.level();
}

static void v2_game_loop_pre_vm(GameState& g, uint16_t ds_val) {
    v2_host_service(g);                // UX stage 3: menu pause / options / debug tools (v2_ui_service)
    // sub_12352: input processing. Exact replica.
    // ax = 0
    // sub_12352 mirror:
    // - TEST MODE: orig sub_12352 ran in main thread BEFORE PRE_VM signal,
    //   fired V2_PHASE_INPUT_UPDATE → v2_run_input_update already called
    //   v2_read_input_12352_iter on shadow. shadow_28896/8/A is current. Skip here.
    // - V2_ONLY: orig isn't running → no INPUT_UPDATE signal → drive ourselves.
#ifdef V2_ONLY
    g.eng.input_main_read = true;   // UX stage 8 tails: the lockstep's image points (snapshot / apply) sit on this read only
    v2_read_input_12352_iter(g);
    g.eng.input_main_read = false;
#endif

    // sub_12d72: demo input record/replay tick (extracted, see the helper zone).
    v2_demo_input_12d72(g);
    v2_parallax_tick(g);                    // UX stage 2: autoscroll axes, once per tick

    v2_probe_vik_slots(g);                  // V2_VIK_DBG=1 / 2 / 3: the viking slots' line
    // V2_START_LEVEL=<n> — jump straight to level n (playtest/
    // dev hook). One-shot, a few frames in: does exactly what the game's
    // own transition sites do (op_D3 password verify writes DS_LEVEL_LOAD;
    // sub_102ad arms frame_flags bit 0) — the regular buttons&3 path below
    // then runs v2_run_transition_chain -> sub_11080.
    {
        static int want = -2;
        if (want == -2) {
            const char* e = dbg::var("V2_START_LEVEL");
            want = (e && *e) ? atoi(e) : -1;
        }
        // the engine's game_frame: engine/engine.h
        if (want >= 0 && g.eng.game_frame >= 2) {
            g.level_load((uint16_t)want);
            // V2_START_PREV=<n>: also fake the CURRENT level so the loader
            // records it as word_2AA8B (prev) — the scene scripts dispatch
            // on prev (the S_8C00 world ladder), this hook lets a jump test
            // any transition edge.
            { const char* pe = dbg::var("V2_START_PREV");
              if (pe && *pe) {
                  g.level((uint16_t)atoi(pe));
                  v2_log(Log::Main, "V2: START_PREV hook -> level=%s\n", pe);
              } }
            g.frame_flags(g.frame_flags() | 1);
            v2_log(Log::Main, "V2: START_LEVEL hook -> level_load=%d (f%d)\n",
                    want, g.eng.game_frame);
            want = -1;
        }
    }
    v2_content_sweep_tick(g);   // V2_SPAWN_SWEEP=1: the content smoke's spawn sweep (debug/probes.cpp)
    {
        // debug: V2_TEST_GAMEOVER=<frame> raises the all-dead flag ([334] bit 1,
        // sub_12e16's game-over signal) at that pre-VM frame — drives the real
        // game-over path (password shore 0x25 under the world template) headless
        static const int go = dbg::num_if_value("V2_TEST_GAMEOVER", -1);
        if (go > 0 && g.eng.game_frame == go) {
            g.frame_flags(g.frame_flags() | 2);
            v2_log(Log::Main, "V2: TEST_GAMEOVER hook -> [334] |= 2 (f%d)\n", g.eng.game_frame);
        }
    }

    // sub_102ad: level transition trigger (extracted, see the helper zone).
    v2_transition_kick_102ad(g);


    // sub_1041c: password / quit-prompt screen (Start button trigger).
    //
    // Test mode: orig signals V2_PHASE_PW_ENTRY → v2_run_pw_entry, each
    // V2_PHASE_TRANSITION_TEXT iter → v2_run_transition_text_loop, finally
    // V2_PHASE_PW_EXIT → v2_run_pw_exit. All three call v2_pw_pre_loop /
    // v2_pw_iter_body / v2_pw_post_loop helpers — same code as V2_ONLY below.
    //
    // V2_ONLY: no orig running → no signals. v2 must drive the full pw screen
    // itself (trigger check → pre-loop → spin iter body → post-loop). Same
    // helpers, no logic duplication — just structural difference (signal
    // dispatch vs inline spin).
#ifdef V2_ONLY
    if (v2_pw_gate_1041c(g))                     // sub_1041c gates (extracted)
    {
        bool need_save = !(g.pal_shade_r_b() | g.pal_shade_g_b() | g.pal_shade_b_b());
        v2_pw_pre_loop(g);
        // loc_104c3 .. 04EE jmp loc_104c3: the prompt turns until sub_105cb answers with the carry — a choice made.
        // The original has no other way out and no count; neither has this loop. (It counted 10000 turns and then
        // went on as if a choice had been made: a prompt left alone for 143 s answered itself.) A frame budget
        // ends the run inside v2_pw_iter_body's tick; need_quit leaves the loop.
        for (;;) {
            if (need_quit) break;                 // Ctrl-C / SIGTERM exits dialog
            if (v2_pw_iter_body(g)) break;
            v2_do_render(g);
            v2_host_loop_wait(g);  // stage 6.3: single pacing source
        }
        v2_pw_post_loop(g);
        if (need_save) {
            // sub_14590 (only from loc_10469 path)
            v2_cc_v2_hit(CC_14590);   // M1 wave-2 — pw-path copy
            g.pal_shade_r_b(0); g.pal_shade_g_b(0); g.pal_shade_b_b(0);
            g.pal_flags_b(g.pal_flags_b() & (0xFE));
            if (g.pal_flags_b() == 0)
                g.pal_src_ptr(DS_PAL_SRC);
            v2_probe_ladder_req4(4);
            g.pal_req(4);
            v2_pal_correct_10e99(g);
        }
    }
#endif

    // sub_10138: what the frame's flags ask for. The wait: in test mode its turns came as phases of their own, before
    // this one (v2_run_viking_switch_loop took the flag then) — the original has gone back from the procedure with
    // that, and the other flags are the next frame's.
    {
        const uint16_t buttons = g.frame_flags();
        const V2FrameAsks asks = g.eng.frame_waited ? V2FrameAsks::Nothing : v2_frame_flags_10138(g);
        g.eng.frame_waited = false;
        if (asks == V2FrameAsks::Wait) v2_viking_wait_10169(g);
        if (asks == V2FrameAsks::Load) {
            v2_probe_transition_entry(g, buttons);   // the first ten transitions
            // Original: clear buttons (v2_frame_flags_10138), sub_1774f, INC word_2880F, sub_14207, JMP sub_11080.
            // sub_1774f: level-exit music dispatch via off_3285A[ds:0x25B9 & 0xFF].
            // Same dispatch as sub_17749 but reads ds:0x25B9 (current level's exit_sound)
            // instead of ds:0x25B7. Typically case 2 (fade) here; sub_11080 will reload
            // the new level's track via sub_17749 with new ds:0x25B7.
            v2_music_dispatch(g, 0x25B9);
            if (v2_snes_lane(g)) v2_snes_snd_level_exit(g.level());   // UX stage 10: $87F9 by head+6
            g.transition((uint16_t)(g.transition() + 1)); // INC word_2880F
            // sub_14207: full VM pass (with priority object loop)
            v2_watch_transition(g, V2_TRANSITION_BEFORE_VM);
            v2_vm_pass_14207(g);   // extracted exact sweep (live [372]/[376] re-reads)
            // Exact original flow: sub_10138 → VM(old level) → JMP sub_11080 → JMP sub_12345
            // → RETN(0x002D) → sub_11ba5..sub_1673c → sub_14207(VM on new level).
            // v2 replicates: v2_load_level_11080 loads new level, sub_12345 clears input.
            // V2_PHASE_VM will run VM on new level (frame_active stays true).
            // sub_11ba5..sub_1673c: mostly NOPs for v2 (pause, resource loading, sound).
            v2_watch_transition(g, V2_TRANSITION_AFTER_VM);
            v2_load_level_11080(g);
            v2_watch_transition(g, V2_TRANSITION_AFTER_11080);
            // sub_12345 equivalent already done inside v2_load_level_11080 (clears 0x03B6, 0x03B8).
            // Update g.eng.current_level so FRAME_BEGIN doesn't re-run v2_load_level_11080.
            g.eng.current_level = g.level();
            // Original: JMP sub_11080 = tail call. Remaining pre_vm funcs (sub_11ba5,
            // sub_12e79, sub_10813, sub_1673c) do NOT run on transition frame.
            // BUT v2 needs sub_1673c for scroll tracking on new level.
            // Solution: skip sub_10813 (blink, has sub_1086f with extra page flips)
            // but continue to sub_1673c. Use flag to skip sub_10813 block.
            // NOTE: Orig JMP sub_11080 is tail call — remaining pre_vm funcs don't run.
            // But v2 continues to sub_1673c (scroll tracking needed for new level).
            // sub_10813 (blink) may run with extra page flips — accepted for now.
            // Original flow: sub_10138 bit 1 does JMP sub_11080 (tail call).
            // sub_11080 → sub_115d2 → sub_10f5d → JMP sub_12345 → RETN.
            // RETN goes back to CALLER of sub_10138 (game loop at eip 0x002D).
            // This means sub_11ba5..sub_1673c and sub_10813 do NOT run on transition frame.
            // v2 must return from pre_vm after sub_11080 to match.
            // BUT: orig game loop restarts at loc_1001e on next frame, running sub_12352..sub_1673c
            // on the new level. v2's next frame FRAME_BEGIN will do the same.
            // Critical: sub_1673c must run on new level for scroll tracking.
            // Do sub_1673c here, then return to skip remaining pre_vm (sub_10813 etc).
            v2_scroll_spawn_tracker_1673c(g);        // CALL sub_1673C (extracted, unit 150)
            v2_coop_spawn_trackers(g);               // UX stage 8 step 2: the extra cameras' scans (inert with one player)
        }
    }

    // sub_11ba5: pause handler.
    //   Test mode: handled by V2_PHASE_PAUSE_LOOP barrier (orig signals from
    //                 seg000 sub_11ba5, v2_run_pause_loop runs same iter on shadow).
    //                 pre_vm does NOTHING here.
    //   V2_ONLY: orig not running → no signal. v2 drives full pause loop itself
    //            via v2_run_pause_entry + spin v2_run_pause_loop until exit.
#ifdef V2_ONLY
    if ((g.level_flags_b() & 1) && (g.input_edges() & 0x2000)) {
        // Mirror orig sub_11ba5 entry: clear bit, plays pause SFX, init state, render block.
        g.frame_flags(g.frame_flags() & (0xFFFB));       // clear word_28814 bit 4 (analog viking switch)
        v2_run_pause_entry(g);
        // Mirror orig sub_11ba5 loc_11c1f loop: continue while CF clear (no cbb_exit
        // and no transition+ESC). v2_run_pause_loop_iter_exit returns true on exit
        // matching orig's CF semantics.
        // 1C4C jnb loc_11C1F: the original turns for as long as the carry stays clear, with no count — and so does
        // this loop. (It counted 10000 turns: an inventory left open closed itself after 143 s and the game ran
        // on.) A frame budget ends the run inside the iteration's tick; need_quit leaves the loop.
        for (;;) {
            if (need_quit) break;                       // Ctrl-C / SIGTERM exits pause
            if (v2_run_pause_loop_iter_exit(g)) break;
            v2_do_render(g);
            v2_host_loop_wait(g);  // stage 6.3: single pacing source
        }
    }
#endif

    // sub_12e79 → sub_12e84: viking cycling (extracted, wave B3c-II).
    if (g_v2_coop_players > 1) v2_coop_cycle(g);      // UX stage 8: cycling per player, held vikings skipped
    else v2_viking_cycle_12e79(g);
#ifdef V2_ONLY
    if (v2_viking_keys_on()) v2_viking_select(g);     // 2026-10-06: KEYS 1/2/3 — direct selection (an option, off by default)
#endif

    // sub_10813 -> loc_107A2: viking blink (extracted: v2_viking_blink_10813, K4).
    v2_viking_blink_10813(g);
    v2_coop_blink(g);                   // UX stage 8 tails: the switch blink of players 2..3 (inert with one player)

    // NOTE: sub_1086f (command buffer dispatch) runs ONLY at orig eip 0x00E7
    // (POST_FLIP3 phase) — its mirror lives in v2_phase_post_flip3. A pre_vm
    // copy once double-advanced the cmd read pointer (shadow [334]|=4 ahead of
    // real, premature 0x96AE text writes) and was removed.

    // sub_1673c: tile scroll management + object spawn/despawn (extracted).
    v2_scroll_spawn_tracker_1673c(g);        // CALL sub_1673C (extracted, unit 150)
    v2_coop_spawn_trackers(g);               // UX stage 8 step 2: the extra cameras' scans (inert with one player)
}
// (The counters incremented at v2 phase entries to disambiguate iter timing are the engine's game_frame and
// post_vm_iter, engine/engine.h.)
std::atomic<int> v2_frame_seen{0};   // engine/loop.h: the frame counter for the other threads
// (The world generation — bumped wherever the world is rebuilt wholesale — and the mark of being inside
// v2_phase_post_vm are the engine's world_gen and in_phase_post_vm, engine/engine.h.)

// v2_game_loop_post_vm is ALSO the SF1 body of the transition render
// (v2_level_init_render_115d2, mirroring orig sub_115d2) — the engine's in_115d2_transition_render,
// defined near the top of this file, is set there. What that means for the compares of its
// steps is told at their listener (verify/watch.cpp, v2_watch_main_step).
void v2_game_loop_post_vm(GameState& g) {
    // sub_1386b: backup X/Y + apply velocity to positions
    v2_apply_velocity_1386b(g);
    v2_watch_main_step(g, V2_MAIN_AFTER_1386B);

    // sub_1625d: ground detection + position snapping for objects with flag 0x2000
    // NOTE: original order is sub_1386b → sub_1625d → sub_15546 (verified seg000 lines 3958-3960)
    // Matches original flow exactly: loc_16260 → loc_162c4/loc_162d3/loc_162e0 → loc_1636d
    v2_ground_snap_1625d(g);
    v2_watch_main_step(g, V2_MAIN_AFTER_1625D);

    // sub_15546: clear collision result fields + run collision detection VM (sub_15569)
    // NOTE: runs AFTER sub_1625d (verified seg000 line 3960, eip 0x15DE)
    v2_clear_coll_run_vm_15546(g);
    v2_watch_main_step(g, V2_MAIN_AFTER_15546);

    // sub_13916: collision resolution — process objects with active collision state
    v2_collision_resolve_13916(g);
    v2_watch_main_step(g, V2_MAIN_AFTER_13916);

    // sub_1064b: camera follow
    v2_camera_follow_1064b(g);
    v2_coop_cameras(g);                 // UX stage 8 step 2: the cameras of players 2..3 (inert with one player)
    v2_watch_main_step(g, V2_MAIN_AFTER_1064B);

    // NOTE: original eip order after sub_1064b (0x0048):
    //   [POST_VM signal at line 1959]
    //   sub_12fc6 (eip 0x004B) — moved to v2_phase_render1
    //   sub_10130 (eip 0x004E) — moved to v2_phase_render1
    // These run AFTER POST_VM compare in the original too.
}

// Post-RENDER game loop — runs AFTER render (eip 0x0056..0x005C).
// sub_165aa, sub_16661, sub_1406d.
void v2_game_loop_post_render(GameState& g, bool include_anim_queue) {
    // include_anim_queue: orig blocks 4 and 6 call sub_165aa+sub_16661+sub_1406d;
    // orig block 8 (render3, eips 0xBB-0xD8) calls only sub_165aa+sub_16661 (no
    // sub_1406d). Pass false from v2_phase_render3 to match orig block 8 exactly.
    v2_page_rotate_165aa(g);
    v2_scroll_tracker_16661(g);                   // CALL sub_16661 (extracted, unit 149)

    // sub_1406d: animation queue processing (extracted, unit 151).
    // SKIP if include_anim_queue=false (orig block 8 doesn't call sub_1406d).
    if (!include_anim_queue) return;
    v2_anim_queue_1406d(g);                       // CALL sub_1406D
}

// ============================================================================
// The mirror's entry — the original's start-up code before its main loop
// (seg000 0000h..001Dh), run once before the game thread starts — by v2_main.cpp
// in the game build, by the original's side right behind its own 0018h in test
// mode (seg000: the mirror's init result is then compared with the original's):
//   0000..0012  CALL sub_12948 .. sub_108B8 — the one-time init chain (v2_startup),
//   0015        CALL sub_11080 — the first level's load (the level sub_108B8 named: word_2AAA9),
//   0018        MOV word_3287C, 1 — the vsync counter armed for the main loop's first iteration.
// The frame itself is the twelve phases below, in the original's order:
//   PRE-VM: sub_12352..sub_10813(+sub_1086f)..sub_1673c
//   VM:     sub_14207
//   POST-VM: sub_1386b..sub_1064b, sub_12fc6, sub_10130
//   RENDER: sub_1DE05
//   POST-RENDER: sub_165aa, sub_16661, sub_1406d, sub_1DD9C, sub_1C8F1
//   UI: sub_1E0C7
//   PAGE FLIP: sub_16775
// (This function was the whole frame once, called every frame — v2_run_animation_vm — and kept a copy of that
// frame behind its level-load branch; the branch was taken on its only call in either build, the copy never ran.)
// ============================================================================
void v2_game_entry(GameState& g, uint16_t ds_val) {
    if (!v2_m2c_base || !myDrawInfo_v2) return;
#ifdef V2_RENDER_FROM_SHADOW
    g.eng.frame.vm_in_frame = true;
#endif

    v2_vm_init_table();

    uint8_t* ds = v2_m2c_base + ((uint32_t)ds_val << 4);

    // Reset per-frame shadow state from current game state
    v2_vm_reset_frame_state(g, ds);
    v2_current_ds_val = ds_val;

    // One-time startup: load ds_static.bin + sub_12948..sub_108b8.
    v2_startup(g);

    // 0015 CALL sub_11080: the level the startup named.
    {
        uint16_t cur_level = g.level_load();
        v2_log_out(Log::Game, "V2: level change %d → %d, running v2_load_level_11080\n",
               g.eng.current_level, cur_level);
        v2_load_level_11080(g);
        // Mirror orig seg000.cpp:1934 eip 0x18 (right after CALL sub_11080):
        //   MOV word_3287C, 1   ; arms vsync counter for first main-loop iteration
        // Without this, shadow[0xA39C]=0 (last sub_10130 in fade-in DECd it) while
        // real[0xA39C]=1 → 1-byte verify diff at frame 1.
        g.vsync_count(1);
        g.eng.current_level = cur_level;
    }
#ifdef V2_RENDER_FROM_SHADOW
    // The level's load is not a frame: the frame window closes here and opens again at the first
    // v2_phase_frame_begin.
    g.eng.frame.vm_in_frame = false;
#endif
}

// ============================================================================
// Phase-based game loop: each phase called from seg000 at matching eip.
// This ensures ds:0x92F9 etc. are in sync with the original at every point.
// ============================================================================

void v2_phase_frame_begin(GameState& g, uint16_t ds_val) {
    if (!v2_m2c_base || !myDrawInfo_v2) return;
    (void)ds_val;
    v2_watch_frame_begin(V2_FRAME_BEGIN_ENTRY);
    // Increment frame counter at FRAME_BEGIN barrier — single sync point both
    // orig and v2 cross together. Counter stays constant for entire outer
    // frame (incl. sub_115d2 internal sub-frames where orig doesn't signal
    // intermediate phases). Both sides read same value at SFX fire moment →
    // deterministic handle hash with frame entropy works correctly.
    v2_frame_step(g.eng);                   // the frame counter's step (engine/loop.h: the game thread's word and the other threads' copy)
    v2_watch_frame_begin(V2_FRAME_BEGIN_COUNTED);
    v2_watch_frame_begin(V2_FRAME_BEGIN_BEFORE_PUMP);
    // Native AIL: pump the verify-pair sequencer (V2_ONLY: the audible
    // one). Default is frame-based again — the audible sink ticks on
    // the audio thread instead.
    v2_ail_pump(g);
    v2_watch_frame_begin(V2_FRAME_BEGIN_AFTER_PUMP);
    // v2_input_snapshot set by seg000 right after orig sub_12352 reads input_keys
    // The keys' bytes are latched for the frame (engine/host.h v2_host_keys_latch).
    v2_host_keys_latch(g);
    // SFX stale-slot cleanup (the fix of the elevator sound regression).
    //
    // Orig DOS used AIL ISR callback to clear DS slot on natural-end immediately.
    // Our SDL port doesn't have that, so DS slot stays stale after audio ends
    // naturally. Then orig sub_177bb scan for free slot (cur==0xFFFF) finds NONE
    // — new SFX plays but handle isn't stored. Subsequent sub_1782a/1787f stop
    // by seq can't find matching slot → no-op → elevator/platform sound never
    // explicitly stops (only natural-ends after 1-2s, then immediately re-fired
    // by next animation tick = perceived as continuous loop).
    //
    // Earlier fix put is_handle_active() check inside sub_177bb scan loop, but
    // that raced between orig main thread and v2 mirror thread (both call
    // sub_177bb in parallel, see different pool states → different slot choices
    // → DS-DIFF at 0x9910). Reverted.
    //
    // Fix done HERE at FRAME_BEGIN sync point: orig main thread is blocked on
    // v2_signal_phase, no race possible. Both real_ds and shadow_ds updated
    // with same is_handle_active result → byte-identical mirror preserved.
    // The SDL-pool stale-slot machinery is gone — the native driver owns
    // slot reuse (fnAE status + fn98 release, the DOS mechanism). Only the
    // DS-vs-DS symmetry check remains in test mode (the listener's, at this point).
    v2_watch_frame_begin(V2_FRAME_BEGIN_KEYS_TAKEN);
#ifdef V2_RENDER_FROM_SHADOW
    g.eng.frame.vm_in_frame = true;
#endif
    v2_vm_init_table();
    uint8_t* ds = v2_m2c_base + ((uint32_t)ds_val << 4);
    v2_vm_reset_frame_state(g, ds);
    v2_current_ds_val = ds_val;

    // Level change detection — only for initial load.
    // Subsequent level transitions are driven by v2_phase_frame_end's end-of-frame check
    // (sets bit 0 of shadow[0x0334]) → PRE_VM sub_10138 → v2_load_level_11080.
    // This matches the original game architecture.
    if (g.eng.current_level == 0xFFFF) {
        uint16_t target_level = g.level_load();
        v2_log_out(Log::Game, "V2: initial level load → %d, running v2_load_level_11080\n", target_level);
        v2_load_level_11080(g);
        g.eng.current_level = target_level;
    }
    g.eng.frame_active = true;
    // Keyboard scancode dispatch (F10/X/F4/Q/etc) — implemented via render thread
    // sdl_spec_state[256] + sdl_spec_get(off). sub_10350/sub_108c8/etc read snap
    // values at orig+v2 mirror sites. INT 9 ISR replication semantically complete.
}

void v2_phase_pre_vm(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    // NOTE: counter increment moved to v2_phase_frame_begin (FRAME_BEGIN barrier)
    // so that orig+v2 see same the engine's game_frame throughout the entire outer
    // frame — including sub_115d2 internal sub-frames where orig doesn't signal.
    v2_watch_phase_entry(V2_AT_PRE_VM);
    // Arm HW WP on real_ds[0x8FB8] (row_offset[40] entry) at frame 1.
    // We want to catch the writer that produces orig's value 0x2E20 vs shadow's 0x2D00.
    // DISABLED: v2_watch_302 arms on real_ds[0x302] for music mute investigation.
    // { static int _f = 0; _f++;
    //   if (_f == 1 && v2_vm_real_ds_ptr) {
    //       fprintf(stderr, "HW-WP-PREARM[f%d]: arming real_ds[0x8FB8] (row_offset[40])\n", _f);
    //       v2_hw_wp_arm(v2_vm_real_ds_ptr + 0x8FB8, "real_ds[0x8FB8]");
    //   }
    // }
    // Snapshot ds:0x32F BEFORE pre-VM modifies it (sub_10138 INC)
    g.eng.pre_vm_transition = g.transition();
    v2_game_loop_pre_vm(g, ds_val);
    // sub_11b0b: portrait/sound state sync. orig calls this per-frame from sub_115d2
    // (eip 0x163B). v2 missed this — caused ds:0x423 to stay at init value 6 while
    // orig updated it to ds:0x15AD.
    v2_portrait_sync_11b0b_per_frame(g);
    v2_hw_wp_drain(); // read HW watchpoint samples

    v2_watch_pre_vm_end();
}
void v2_phase_vm(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    v2_watch_phase_entry(V2_AT_VM);
    v2_watch_vm_begin();

    // sub_14207 init: sub_15517 + clear priority + collision (eip 0x4207-0x4210)
    v2_vm_pass_14207_init(g);

    // Re-read ds:0x372 each iteration — VM opcode 0x14 creates objects and increases table_end
    for (uint16_t si = 0; si < g.obj_count(); si += 2) {
        v2_vm_execute_object(g, si);
        // Priority object loop: exact replica of sub_14207 loc_14219..loc_14241
        uint16_t prio_count = g.prio_count();
        if (prio_count != 0) {
            for (uint16_t di = 0; (int16_t)di < (int16_t)prio_count; di++) {
                uint16_t prio_obj = g.word((uint16_t)(di + DS_PRIO_QUEUE)) & 0xFF;
                v2_vm_execute_object(g, prio_obj);
            }
            g.prio_count(0);
        }
    }
    v2_watch_vm_end();
}

// Render-thread tick counter — incremented by render thread after each
// (orig+v2) render_callback pair completes. v2_phase_post_vm waits for at
// least one tick so shadow[0x7EFE] palette flag is cleared before
// trace_compare. Mirrors how orig main thread's signal_phase blocking gives
// render thread time to clear real[0x7EFE] before next phase.
std::atomic<uint64_t> v2_render_tick{0};
std::condition_variable v2_render_tick_cv;
std::mutex v2_render_tick_mutex;
void v2_phase_post_vm(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    v2_watch_post_vm(V2_POST_VM_ENTRY, ds_val);
    g.eng.post_vm_iter++;
    g.eng.in_phase_post_vm = true;
    v2_watch_phase_entry(V2_AT_POST_VM);
    v2_probe_cmdq_post_vm();                // V2_CMDQ_LOG=1: the command queue pointers of both worlds
    v2_watch_post_vm(V2_POST_VM_BEFORE_CHAIN, ds_val);
    v2_game_loop_post_vm(g);
    v2_watch_post_vm(V2_POST_VM_AFTER_CHAIN, ds_val);
    g.eng.in_phase_post_vm = false;
}

void v2_phase_render1(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    v2_watch_phase_entry(V2_AT_RENDER1);
    // Debug: trace sub-sprite Y inputs for transition frame
    // sub_111a1 clears 0x44D..0x204D. Sub-sprite Y at 0x77F is in this range.
    // After sub_11080, 0x77F should be 0. Any non-zero value is a residual from sub_115d2.
    // Both orig and v2 leave residuals — they just differ by 2.
    // Fix: clear sub-sprite residuals after sub_11080 transition, before first render.
    // This matches what happens in the original when the game loop restarts.

    // sub_12fc6(bx=0): sub-sprite position update type 0 (eip 0x004B) —
    // consolidated into v2_subsprite_walk_12fc6 (exact sub_1227e + object/slot do-while).
    v2_subsprite_walk_12fc6(g);

    // sub_10130: VGA vsync wait (eip 0x004E)
    v2_vsync_wait_10130(g);

    // sub_1DE05 (render 1, eip 0x0051)
    v2_bg_latch_1de05(g);
    // v2 single-buffer rendering: redraw tile background + sprites here. The full
    // v2_do_render() helper used to be called but it ALSO invokes v2_glyph_flush_1e0c7,
    // which gets called again 6 lines below — caused 0x98DC throttle to advance
    // 1 ahead of orig per game tick (orig calls sub_1e0c7 ONCE per pass at eip 0x006C).
    v2_draw_tiles(v2_current_ds_val);
    v2_pixwatch_stage("p2a-tiles");
    // Early sprite layer — orig sub_1de05 point: moving objects are erased and
    // repainted here, BEFORE the sub_165aa/16661 anim-state updates. (Static
    // objects' page pixels also correspond to this state.)
    v2_draw_sprites(v2_current_ds_val);
    v2_pixwatch_stage("p2a-sprites");
    // sub_165aa + sub_16661 + sub_1406d
    v2_game_loop_post_render(g);
    // Late sprite layer — orig sub_1dd9c point (AFTER the anim updates):
    // v2_late_sprites_1dd9c is the full orig loop (gate → VGA pixels via the
    // shadow-VGA type engines → DEC → sub_1cd7d OR3 per object, orig call order).
    v2_late_sprites_1dd9c(g);
    v2_draw_sprites_late(v2_current_ds_val);
    v2_pixwatch_stage("p2a-sprites-late");

    // FS verification: FS-SNAP-173c7 (snapshot-based) — a live-FS compare here
    // raced with orig timing and was removed.
    // sub_1C8F1: flagged tiles
    v2_dirty_tile_scan_1c8f1(g, 0xFFFE); v2_draw_flagged_tiles(v2_current_ds_val);
    // sub_1E0C7: UI
    v2_glyph_flush_1e0c7(g);
    v2_draw_ui(v2_current_ds_val);
    // sub_16775: page flip 1
    v2_page_flip_16775(g);
}

void v2_phase_post_flip1(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    v2_watch_phase_entry(V2_AT_POST_FLIP1);
    // sub_12E16 (seg000 6049-6057): active-viking death check — advance
    // [3C2] to the next living viking; none left → FRAME_FLAGS bit1.
    {
        uint16_t si = v2_viking_pick_next_12e2d(g, g.active_viking());
        g.active_viking(si);                     // 6051
        if (si == 0xFFFF) g.frame_flags(g.frame_flags() | (2));     // 6052-6054
    }
    // sub_15530: collision pass 2
    v2_coll_sweep_15530(g);
    // sub_10704: scroll clamp 1
    {
        auto scroll_lr = [&](int dir, uint16_t amount) {
            if (g.scroll_lock_x() != 0) return;
            int16_t ax;
            if (dir < 0) {
                ax = (int16_t)g.viewport_x() - (int16_t)amount;
                if (ax < 0) ax = 0;
            } else {
                ax = g.viewport_x() + amount;
                uint16_t limit = g.scroll_limit_x();
                if ((uint16_t)ax >= limit) ax = limit;
            }
            uint16_t dx = (dir < 0) ? (g.viewport_x() - (uint16_t)ax) : ((uint16_t)ax - g.viewport_x());
            g.viewport_x((uint16_t)ax);
            g.scroll_col((uint16_t)ax >> 3);
            g.scroll_delta_x(dx);
        };
        auto scroll_ud = [&](int dir, uint16_t amount) {
            if (g.scroll_lock_y() != 0) return;
            int16_t ax;
            if (dir < 0) {
                ax = (int16_t)g.viewport_y() - (int16_t)amount;
                if (ax < 0) ax = 0;
            } else {
                ax = g.viewport_y() + amount;
                uint16_t limit = g.scroll_limit_y();
                if ((uint16_t)ax >= limit) ax = limit;
            }
            uint16_t dx = (dir < 0) ? (g.viewport_y() - (uint16_t)ax) : ((uint16_t)ax - g.viewport_y());
            g.viewport_y((uint16_t)ax);
            g.scroll_row((uint16_t)ax >> 3);
            g.scroll_delta_y(dx);
        };
        uint16_t v;
        v = g.scroll_amt_left();
        if (v != 0) scroll_lr(-1, g.word((uint16_t)(v * 2 + DS_SCROLL_STEP1_TBL)));
        else { v = g.scroll_amt_right(); if (v != 0) scroll_lr(1, g.word((uint16_t)(v * 2 + DS_SCROLL_STEP1_TBL))); }
        v = g.scroll_amt_up();
        if (v != 0) scroll_ud(-1, g.word((uint16_t)(v * 2 + DS_SCROLL_STEP1_TBL)));
        else { v = g.scroll_amt_down(); if (v != 0) scroll_ud(1, g.word((uint16_t)(v * 2 + DS_SCROLL_STEP1_TBL))); }
    }
    // sub_12fcb: sub-sprite position update, delta type 1 — consolidated.
    v2_subsprite_walk_12fcb(g);
    // sub_12d2c: invincibility timer
    v2_flash_timers_12d2c(g);   // extracted (unit 69) — was an inline copy

    // sub_10130: VGA vsync wait (eip 0x0083) — last in POST_FLIP1 block
    v2_vsync_wait_10130(g);

    v2_watch_post_flip1_end();
}

void v2_phase_render2(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    v2_watch_phase_entry(V2_AT_RENDER2);
    // Mirrors orig pass 2 (eip 0x0086..0x00A6).
    // sub_1DE05 (render 2)
    v2_bg_latch_1de05(g);
    // 3-PASS SUB-FRAME 2: orig renders to a DIFFERENT VGA page here, with sub-sprite
    // positions updated by post_flip1's sub_12fcb (delta_type1 = 1/3 of remaining delta).
    // For 60fps animation parity v2 must redraw tiles+sprites at this intermediate
    // position too. Without this, render2/render3 show same buffer as render1
    // (effective 20fps animation).
    v2_draw_tiles(v2_current_ds_val);
    v2_pixwatch_stage("p2b-tiles");
    // Early sprite layer (orig sub_1de05 point) — see render1 note.
    v2_draw_sprites(v2_current_ds_val);
    v2_pixwatch_stage("p2b-sprites");
    // sub_165aa + sub_16661 + sub_1406d
    v2_game_loop_post_render(g);
    // Late sprite layer (orig sub_1dd9c point, gate before DEC) — render1 note.
    v2_late_sprites_1dd9c(g);
    v2_draw_sprites_late(v2_current_ds_val);
    v2_pixwatch_stage("p2b-sprites-late");
    // sub_1C8F1
    v2_dirty_tile_scan_1c8f1(g, 0xFFFE); v2_draw_flagged_tiles(v2_current_ds_val);
    // sub_1E0C7
    v2_glyph_flush_1e0c7(g);
    v2_draw_ui(v2_current_ds_val);
    // sub_16775: page flip 2
    v2_page_flip_16775(g);
}

void v2_phase_post_flip2(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    v2_watch_phase_entry(V2_AT_POST_FLIP2);
    // orig block 7 (eips 0xA9-0xB8): sub_10753 → sub_13c0c → sub_12fd0 →
    // sub_11792 → sub_101be → sub_10130. v2 mirrors in same order.
    // (previously v2_vsync_wait_10130 was at START — moved to END to match orig).
    // sub_10753: scroll clamp 2 — consolidated into v2_scroll_step2_10753
    // (v2_scroll_apply, table 0x2B80; lambdas removed).
    v2_scroll_step2_10753(g);
    // sub_13c0c: viewport bounds — consolidated (this was a FOURTH copy, and
    // like the others it carried the sign-of-difference JL/JGE model; the
    // single v2_despawn_bounds_13c0c has the corrected operand-compare semantics).
    v2_despawn_bounds_13c0c(g);
    // sub_12fd0: sub-sprite update, delta type 2 — consolidated.
    v2_subsprite_walk_12fd0(g);
    // sub_11792: per-frame HUD update — extracted chain incl. its gate
    // (healthbars 120ff → item sync 12199 with the orig DI-clobber bug →
    // selector sync 1205B → portraits 11b0b). See v2_hud_update_11792.
    v2_hud_update_11792(g);
    // sub_101be: palette cycling (eip 0xB5). DECs ds:[si+0x258C] for 8 channels;
    // when timer→0, rotates palette buffer at 0x8202+ and 0x7F02+, signals
    // word_303DE=2 (handled by v2_render_callback dispatch to sub_10ffc).
    // Without this call ds:0x258C..0x2591 diverges from orig.
    v2_pal_ui_cycle_101be(g);
    // sub_10130: VGA vsync wait (eip 0xB8) — last in POST_FLIP2 block (matches orig).
    v2_vsync_wait_10130(g);
}

void v2_phase_render3(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    v2_watch_phase_entry(V2_AT_RENDER3);
    // Mirrors orig pass 3 (eip 0x00BB..0x00D8).
    // sub_1DE05 (render 3)
    v2_bg_latch_1de05(g);
    // 3-PASS SUB-FRAME 3: orig renders to 3rd VGA page with sub-sprite positions
    // updated by post_flip2's sub_12fd0 (delta_type2 = 1/3 of remaining delta).
    v2_draw_tiles(v2_current_ds_val);
    v2_pixwatch_stage("r3-tiles");
    // Early sprite layer (orig sub_1de05 point) — see render1 note.
    v2_draw_sprites(v2_current_ds_val);
    v2_pixwatch_stage("r3-sprites");
    // sub_165aa + sub_16661 (NO sub_1406d — orig block 8 eips 0xC0/0xC3 only,
    // unlike blocks 4/6 which also call sub_1406d at eip 0x5C/0x91).
    v2_game_loop_post_render(g, /*include_anim_queue=*/false);
    v2_pixwatch_stage("r3-post_render");
    // Late sprite layer (orig sub_1dd9c point, gate before DEC) — render1 note.
    v2_late_sprites_1dd9c(g);
    v2_draw_sprites_late(v2_current_ds_val);
    v2_pixwatch_stage("r3-1DD9C");
    // sub_1C8F1 (flagged tiles)
    v2_dirty_tile_scan_1c8f1(g, 0xFFFE); v2_draw_flagged_tiles(v2_current_ds_val);
    v2_pixwatch_stage("r3-flagged");
    // sub_1E0C7 (UI)
    v2_glyph_flush_1e0c7(g);
    v2_draw_ui(v2_current_ds_val);
    v2_pixwatch_stage("r3-ui");
    // sub_16775 (page flip 3)
    v2_page_flip_16775(g);
    // One per game frame, never inflated by the blocking loops: the sound sink's frame mode accrues its ticks
    // by this index (v2_native_opl.cpp), and the pixel compare labels its frames with it.
    ++g.eng.render_frame;
    v2_watch_render3_end();
}

// №59 (M2): orig eips 0xDB..0xE1 — word_30C14=0 + sub_108c8. Signaled BEFORE
// sub_1086f (its own PRE_SUB_1086F barrier + the loc_108a5 flip/vsync tail),
// so the audio-tick mirror lands in orig call order.
void v2_phase_audio_tick(GameState& g, uint16_t ds_val) {
    (void)ds_val;
    if (!g.eng.frame_active) return;
    g.counter_8734(0);   // word_30C14 = 0 (eip 0x00DB)
    // sub_108c8 (eip 0x00E1): sound crossfade — ALT+S/M toggles + SDL
    // stop/play_xmidi_external.
    v2_audio_tick_108c8(g);
}

void v2_phase_post_flip3(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    v2_host_frame_limit(g);                 // the run's frame budget: the run ends here, after the third flip of frame N
    // PSNAP compare MOVED to end of body — see comment below.
    // Previously compared RENDER3_END here, but produced false-positive PSNAP-DIVERGE
    // because v2 PRE_SUB_1086F barriers (cmd dispatch) fired BETWEEN orig RENDER3_END
    // snap and orig POST_FLIP3 signal, leaving v2 shadow ahead of snap by cmd dispatch
    // effects (ds:0x117D sub-sprite mode bytes, ds:0x34/0x956A/B dialog cmd state,
    // ds:0x98DC etc). Two found divergences were this one architectural issue.
    // orig block 9 tail (eips 0xE4-0xE7): sub_10350, sub_1086f. №59: the
    // 0xDB/0xE1 pair (word_30C14=0 + sub_108c8) moved to the dedicated
    // V2_PHASE_AUDIO_TICK — signaled at eip 0xDB, BEFORE sub_1086f, so the
    // 108c8 mirror runs in orig order (it used to ride this handler, i.e.
    // after the 1086f flip+vsync pair; caught by the M2 golden trace).
    // NO sub_10130 in this block — previously v2 had v2_vsync_wait_10130(s) here, removed
    // for orig parity (orig does NOT call sub_10130 in this phase).
    // sub_10350: level transition check (eip 0x00E4) — F10/ALT+X/ALT+Q.
    // Structure splits into two parts:
    //   PART A: SDL spec_state OR's (mirrors orig seg000 lines 2560-2563 SDL
    //   adapter that writes byte_31690/31684/31679/3165C from sdl_spec_get).
    //   These must run in BOTH default and V2_ONLY modes — orig writes them
    //   to real DS in test mode, shadow MUST mirror to avoid divergence
    //   at ds:0x91B0/0x91A4/0x9199/0x917C. Gated by word_2A66F == 0 (matches
    //   orig sub_10350 entry test at eip 0x350; if cmd queue non-empty, skip).
    //
    //   PART B: F10/ALT+X/ALT+Q detection + inline sub_103ca/sub_104a1 path.
    //   ONLY run in V2_ONLY mode. In test mode orig drives this via main
    //   loop sub_10350 → sub_103ca → sub_104a1 → PW_ENTRY signal mirrored
    //   by v2_pw_pre_loop. Inline duplicate in default would write shadow
    //   states that orig didn't (or differently) → DS-DIFF cascade.
    if (g.cmd_write() == 0) {
#ifdef V2_ONLY
        // PART A (V2_ONLY only): direct snap mirror. In test mode the inline
        // v2_spec_ors_mirror_10350 (called from orig sub_10350) is the sole
        // shadow updater for these bytes — it shares orig's word_2a66f gate, so
        // shadow stays in lockstep with real (both update or both stay sticky
        // from sub_108c8 OR-in). Running PART A unconditionally would update
        // shadow even when orig skipped → divergence at 0x91A4 etc.
        g.key_f10_b(v2_host_key(g, DS_KEY_F10));
        V2_WRITE_91A4_SHAD(g, v2_host_key(g, DS_KEY_ALT), "v2:V2_ONLY:PART_A");
        g.key_x_b(v2_host_key(g, DS_KEY_X));
        g.key_q_b(v2_host_key(g, DS_KEY_Q));
#endif
#ifdef V2_ONLY
        // PART B (V2_ONLY only): detect F10/ALT+X/ALT+Q and drive quit-prompt.
        //
        // Orig flow (seg000:2589-2634):
        //   F10=1 OR (ALT+X) OR (ALT+Q) → loc_10374 →
        //     if word_288AC==0x8000 || byte_2AAAF&8: loc_10E35 (QUIT to DOS)
        //     else: loc_10389 → sub_103ca → sub_104a1 (password screen) →
        //           post-loop check word_28814 & 2 → if set, loc_10E35.
        //
        // V2 has canonical helpers v2_pw_pre_loop / v2_pw_iter_body /
        // v2_pw_post_loop that mirror sub_103ca + sub_104a1. The ESC path
        // uses them correctly. F10 path MUST use same — earlier
        // inline impl had broken loop body (no render calls) → menu invisible,
        // music_play looped (field-reported bug).
        bool trigger = false;
        if (g.key_f10_b() == 1) trigger = true;
        else if (g.key_alt_b() == 1) {
            if (g.key_x_b() == 1 || g.key_q_b() == 1) trigger = true;
        }
        if (trigger) {
            if (g.game_mode_ac() == GAME_MODE_DEMO || (g.level_flags_b() & 8)) {
                // 037C / 0386 JMP loc_10E35: the direct quit to DOS — the attract/title F10 (synth_title_f10
                // ends here; 2026-09-06: the wide canon had no golden for it). The chain is listed at
                // v2_quit_to_dos_10e35.
                v2_quit_to_dos_10e35(g);
            } else {
                // loc_10389 path: password screen via canonical helpers.
                // v2_pw_pre_loop detects F10 path internally via shadow
                // [0x91B0/A4/99/7C], runs sub_103ca setup
                // (palette clear, text/glyphs draw, password chars, prelude).
                bool need_save = !(g.pal_shade_r_b() | g.pal_shade_g_b() | g.pal_shade_b_b());
                v2_pw_pre_loop(g);
                for (;;) {                           // (loc_104c3: no count — the pre_vm prompt's note)
                    if (need_quit) break;
                    if (v2_pw_iter_body(g)) break;
                    v2_do_render(g);
                    v2_host_delay(g, 16);
                }
                v2_pw_post_loop(g);
                if (need_save) {
                    // sub_14590: orig JMP from loc_103b7 eip 0x3C6 (F10 path
                    // where sub_1450b ran). Clear palette transform + restore
                    // default via sub_10e99. Same as the ESC path.
                    g.pal_shade_r_b(0); g.pal_shade_g_b(0); g.pal_shade_b_b(0);
                    g.pal_flags_b(g.pal_flags_b() & (0xFE));
                    if (g.pal_flags_b() == 0)
                        g.pal_src_ptr(DS_PAL_SRC);
                    v2_probe_ladder_req4(6);
                    g.pal_req(4);
                    v2_pal_correct_10e99(g);
                }
                // Post-loop: check word_28814 & 2 → loc_10E35 (Y in quit prompt
                // sets this bit → "Quit to DOS").
                // The chain is listed at v2_quit_to_dos_10e35 (level5/level6 end here; 2026-09-06: the only
                // quit site that had no golden dump — the HEADLESS+V2_ONLY wide canon lost the goldens of
                // level5/level6/synth_title_f10, the dual-run judge reaches its dump through the orig side).
                if (g.frame_flags() & 2) v2_quit_to_dos_10e35(g);   // 0418 JMP loc_10E35: the quit to DOS
                // else: continue gameplay (user pressed N — return to game).
            }
        }
#endif  // V2_ONLY closes PART B (F10 → canonical pw helpers)
    }  // closes if (*(uint16_t*)(s + 0x218F) == 0) — gating for spec ORs and PART B
    // sub_1086f (orig eip 0xE7): drives shadow cmd queue dispatch.
    // Test mode: per-iter PRE_SUB_1086F barrier fires from orig sub_1086f
    //   loop top (seg000.cpp eip 0x873), v2 mirror runs one iter at a time.
    // V2_ONLY: orig main loop doesn't exist → mirror sub_1086f's outer loop
    //   locally. Each iter calls v2_cmd_loop_1086f which does one cmd
    //   dispatch OR final cleanup (mirrors orig loop+loc_108a5). Viking switch
    //   wait (bit 4 case) is handled inside v2_cmd_loop_1086f under
    //   #ifdef V2_ONLY (loops v2_run_viking_switch_loop until input).
#ifdef V2_ONLY
    {
        while (!need_quit) {
            uint16_t bx_read  = g.cmd_read();
            uint16_t bx_write = g.cmd_write();
            bool was_empty = (bx_read == bx_write);
            v2_cmd_loop_1086f(g);  // one cmd dispatch OR cleanup
            if (was_empty) break;        // cleanup case → exit drain loop
        }
    }
#endif
    // PSNAP compare at END of body.
    //
    // Orig timeline:
    //   eip 0x00D8: sub_16775 → snap RENDER3_END (idx 8) captured here
    //   eip 0x00DB: word_30C14 = 0
    //   eip 0x00E1: sub_108c8
    //   eip 0x00E4: sub_10350
    //   eip 0x00E7: sub_1086f (CMD DISPATCH, fires PRE_SUB_1086F barriers per iter)
    //   line 2097: snap POST_FLIP3_END (idx 9) captured here
    //   line 2142: signal POST_FLIP3 fires
    //
    // v2 timeline:
    //   v2_phase_render3 (RENDER3 signal handler) — runs pass 3 render
    //   PRE_SUB_1086F barriers (fired by orig during sub_1086f) — v2 mirrors per cmd
    //   v2_phase_post_flip3 ENTRY (POST_FLIP3 signal handler) — body runs:
    //     word_30C14 = 0, sub_108c8 mirror, sub_10350 mirror (PART A/B V2_ONLY only),
    //     V2_ONLY drain loop (skipped in test mode — orig drove via barriers).
    //
    // After body completes, v2 shadow = orig state at orig line 2097 (POST_FLIP3_END snap):
    // the listener compares here, NOT at body entry (where shadow != either snap cleanly).
    v2_watch_post_flip3_end();
}

void v2_phase_frame_end(GameState& g, uint16_t ds_val) {
    if (!g.eng.frame_active) return;
    g.eng.frame_active = false;
    v2_watch_phase_entry(V2_AT_FRAME_END);
    v2_host_frame_hash(g);                  // UX stage 8 step 3: the lockstep's proof (engine/host.h)

    // F4 — the debugger's trap (seg000 eip 0x00EA..0x00F6, right after sub_1086F's call):
    //   00EA cmp byte_3168A, 1 / 00EF jnz loc_100F7
    //   00F1 mov byte_3168A, 0
    //   00F6 int 3
    // The key's byte is the port's INT 9 here as at the other key sites: the snapshot's value goes into the DS
    // byte before the test. The game clears the byte itself, and the adapter is told (render.cpp
    // sdl_spec_consumed): F4 held on does not come back at the next frame. The trap leaves nothing else —
    // DOS's own INT 3 handler is an IRET.
    {
        g.byte(DS_SPEC_KEY_F4, v2_host_key(g, DS_SPEC_KEY_F4));              // SDL F4 — exact orig INT9
        if (g.byte(DS_SPEC_KEY_F4) == 1) {                                    // 00EA cmp byte_3168A, 1 / jnz loc_100F7
            g.byte(DS_SPEC_KEY_F4, 0);                                        // 00F1 mov byte_3168A, 0
            v2_host_key_consumed(g, DS_SPEC_KEY_F4);
            // 00F6 INT 3 — trap to the debugger
        }
    }

    // End-of-frame level transition check.
    // Verified with seg000 lines 122-146 (eip 0x00F7..0x012D, loc_100f7).
    // Original: after pass 3, check transition conditions:
    //   1. word_2AA8D < 0x25 (not a special level)
    //   2. word_286E2 != 0 (transition requested by VM)
    //   3. byte_3168B == 1 (all dead → restart) or byte_3168C == 1 (level complete → advance)
    //   If byte_3168B: next_level = max(current - 1, 0); OR word_28814, 1
    //   If byte_3168C: OR word_28814, 1 (next_level set by VM)
    //   Then JMP loc_1001E to restart outer loop (sub_10138 sees bit 0 and handles transition).
    {
        int16_t level = (int16_t)g.level(); // word_2AA8D
        // Ensure shadow word_286E2 stays set in --debug mode after level reloads
        // (sub_11080 wipes it). Mirrors what orig startup did once at boot.
        if (g_debug_mode) g.flag_202(1);
        // Dev: the F5/F6 cheats also work on LVX extra slots (48+) —
        // they are regular gameplay levels past the 0x25 scene boundary.
        // Debug-build behavior only (the whole block is word_286E2-gated).
        if (level < LEVEL_SCENES_FIRST || v2_lvx_find((uint16_t)level)) {
            uint16_t w286e2 = g.flag_202(); // word_286E2 (debug build flag)
            if (w286e2 != 0) {
                // Match orig structure (seg000:2159-2183): F5 OR'd first, ONLY if
                // F5 didn't fire is F6 OR'd inside loc_10121. Previous v2 ORed both
                // unconditionally → when F5 pressed AND F6 SDL state=1, v2 set
                // shadow[0x91AC]=1 but orig never touched real[0x91AC] (skipped F6
                // OR via JNZ from F5 path) → divergence at FIRST MISMATCH.
                g.spec_key_f5_b(v2_host_key(g, 0x91AB));  // SDL F5 — exact orig INT9
                if (g.spec_key_f5_b() == 1) { // byte_3168B == 1 (F5: prev level)
                    g.spec_key_f5_b(0); // SDL port: clear byte (no INT 9 KEYUP path)
                    g.frame_flags(g.frame_flags() | (1)); // OR word_28814, 1
                    int16_t ax = level;
                    ax -= 1; // DEC ax
                    if (ax < 0) ax = 0;
                    g.level_load((uint16_t)ax); // MOV word_2AAA9, ax
                } else {
                    // loc_10121: F5 didn't fire → check F6 (orig line 2177)
                    g.spec_key_f6_b(v2_host_key(g, 0x91AC));  // SDL F6 — exact orig INT9
                    if (g.spec_key_f6_b() == 1) { // byte_3168C == 1 (F6: next level)
                        g.spec_key_f6_b(0); // SDL port: clear byte (no INT 9 KEYUP path)
                        g.frame_flags(g.frame_flags() | (1)); // OR word_28814, 1
                        // word_2AAA9 already set by VM (next level destination)
                    }
                }
            }
        }
    }

    v2_watch_frame_end(g);
#ifdef V2_RENDER_FROM_SHADOW
    g.eng.frame.vm_in_frame = false;
#endif
}

// ============================================================================
// V2 blocking-loop mirror functions
// ----------------------------------------------------------------------------
// orig has 4 blocking loops (loc_10169 viking switch, loc_11c1f pause,
// loc_104c3 transition text, sub_1041c password) which spin reading input
// until user makes a choice. Each iteration of the orig loop calls one of
// these mirror functions via v2_signal_phase, so v2 stays in lock-step:
// each signal = one full iteration of the loop body.
//
// Per-iteration sync model:
//   1. orig calls sub_12352 → updates v2_input_snapshot atomic
//   2. orig calls v2_signal_phase(LOOP_PHASE) — synchronous, blocks until v2 done
//   3. v2 mirror reads snapshot, runs its own sub_12352 logic (sets shadow input),
//      checks exit condition, runs palette+render if not exiting
//   4. signal returns; orig continues with its own test/palette/render
//   5. both end the iteration with same DS state → verify clean
//
// In V2_ONLY mode there is no orig signaling — the engine turns each loop itself, where the original does
// (v2_viking_wait_10169, the pause and the prompt in v2_game_loop_pre_vm).
// ============================================================================

// V2_PHASE_VIKING_SWITCH_LOOP handler — one iteration of orig sub_10138 loc_10169.
// orig body (eip 0x0169..0x018F):
//   sub_12352
//   test word_28898, 0xC0C0   ; if any bit set → exit loop
//   jnz loc_10191
//   sub_101be                  ; palette anim DEC
//   sub_16775; sub_10130; sub_108c8   ; sub-frame 1
//   sub_16775; sub_10130; sub_108c8   ; sub-frame 2
//   sub_16775; sub_10130              ; sub-frame 3 (no sub_108c8 on third)
//   jmp loc_10169
//
// Returns true if exit triggered (input flag detected after first sub_12352),
// false if iteration continued (palette anim + 3 page flips). V2_ONLY outer
// loop uses the return value — cannot check ds:0x3B8 after return because
// the loc_10191 second sub_12352 resets it to 0.
// One "tick" per blocking wait-loop iteration. (1) Advance the game-loop
// frame counter — the main loop bumps the engine's game_frame once per frame in
// v2_phase_frame_begin, but blocking loops (viking-switch / pause / quit-prompt)
// never reach FRAME_BEGIN so it froze there. The input recorder tags key edges
// with this counter (at the game read-frame) and the replay gates events by it; a
// frozen counter meant a key recorded inside a wait-loop was tagged at a frame the
// replay's frozen counter never reached → deadlock, AND multi-step menu sequences
// (e.g. ALT+X opens the Yes/No quit prompt, then ENTER confirms) collapsed onto one
// frame so the steps couldn't be replayed apart. (2) HEADLESS: enforce --max-frames
// here too, so a wait-loop that has run out of replay input still terminates at the
// budget instead of spinning forever (the main-loop max-frames check is never
// reached while blocked). Called by BOTH the test-mode phase handlers and the
// V2_ONLY inline spins → record and replay step through menus with identical
// per-iteration counts.
static inline void v2_blocking_loop_tick(GameState& g, const char* site) {   // site: the loop mirror, for V2_DRAIN_LOG
    v2_frame_step(g.eng);                   // the frame counter's step (engine/loop.h)
    // №52: replay events must keep flowing INSIDE blocking loops too (engine/host.h v2_host_loop_keys has the
    // story).
    v2_probe_loop_tick(site);               // V2_DRAIN_LOG: the counter this tick produced
    v2_host_loop_keys(g, site);
    // Native AIL: the DOS INT8 kept ticking through blocking loops —
    // pump the (frame-based) verify-pair sequencer here too; in V2_ONLY this
    // is the audible instance.
    v2_ail_pump(g);
    v2_host_frame_limit(g);                 // the run's frame budget: the same deterministic stop inside the blocking loops
}

bool v2_run_viking_switch_loop(GameState& g) {
    // sub_12352 (input): test mode → INPUT_UPDATE signal already updated.
    // V2_ONLY → drive ourselves — BEFORE the tick: the orig reads (loc_10169 sub_12352)
    // and only then signals V2_PHASE_VIKING_SWITCH_LOOP, whose mirror body ticks the
    // frame counter and drains the frame-tagged replay; a tick before the read handed
    // a replay press to this iteration's read, one iteration earlier than the orig's
    // world (the replay-drain DS divergence between the builds, 2026-09-11).
#ifdef V2_ONLY
    v2_read_input_12352_iter(g);
#endif
    v2_blocking_loop_tick(g, "switch");
    // The flag the wait is for: v2_frame_flags_10138 has taken it, but for the wait at the top of a frame in test mode —
    // there this phase is the first the mirror hears of it (0164 and [334h], 0FFFBh; the frame's own look at the flags
    // comes with PRE_VM and must not answer them once more).
    if (g.frame_flags() & 4) {
        g.frame_flags(g.frame_flags() & (0xFFFB));
        g.eng.frame_waited = true;
    }

    // test word_28898 (DS:0x03B8 = ds_seg + 0x28898 - 0x284E0 = 0x3B8) & 0xC0C0
    uint16_t edges_c0c0 = g.input_edges();
    if (g_v2_coop_players > 1) {
        // UX stage 8 step 2: the loop runs inside the talker's execution (its
        // getter would hand back the talker's player only) — the DS word OR
        // the edges of players 2..3: any player turns the page
        edges_c0c0 = g.word(DS_INPUT_EDGES);
        for (int k = 1; k < g_v2_coop_players; k++) edges_c0c0 |= g.eng.coop.p[k].edges;
    }
    if (edges_c0c0 & 0xC0C0) {
        // loc_10191: exit loop. orig does JMP sub_12352 (one more input read).
#ifdef V2_ONLY
        v2_read_input_12352_iter(g);
#endif
        return true;   // signal exit
    }

    // sub_101be: palette animation DEC pass (writes ds:[7EFE] = 2 if loop ran)
    v2_probe_101be_viking_switch(g);   // the first 300 passes of the viking switch loop with the palette animation on
    v2_pal_ui_cycle_101be(g);

    // 3× sub-frame. orig (eips 0x0177..0x018C) is asymmetric:
    //   eip 0x0177 sub_16775+swap, 0x017A sub_10130, 0x017D sub_108c8
    //   eip 0x0180 sub_16775+swap, 0x0183 sub_10130, 0x0186 sub_108c8
    //   eip 0x0189 sub_16775+swap, 0x018C sub_10130   (no sub_108c8 in third!)
    // orig m2c port inserts v2_swap_render_buf at each sub_16775 site — mirror.
    v2_page_flip_16775(g); v2_swap_render_buf(g);  // sub-frame 1
    v2_vsync_wait_10130(g);
    v2_audio_tick_108c8(g);
    v2_page_flip_16775(g); v2_swap_render_buf(g);  // sub-frame 2
    v2_vsync_wait_10130(g);
    v2_audio_tick_108c8(g);
    v2_page_flip_16775(g); v2_swap_render_buf(g);  // sub-frame 3 (audio omitted to match orig)
    v2_vsync_wait_10130(g);
    return false;  // continue looping
}

// sub_102ad: level-transition trigger — [3CC]<0 && [3B6]&0x1000: mode 0x8000
// → per-level dispatch (0x2B: [3B6]==0xFFFF-gate, 0x2C, 0x2D, 0x2E, else
// table walk at [288B4]/[si+DS_TRANSITION_LEVEL_TBL]); 0x8002 → reload
// current level; anything else negative → queue the 0x1000/0xFFFF command
// pair, bump the head, set 0x8002 and reload. All taken paths end with
// [340] |= 1.
// sub_1041c gate (eips 0x41C..0x439): password/quit screen trigger — active
// viking selected, no transition bits, ESC edge pressed, cmd buffer empty.
// The open-gate tail (DAC 3 blank + shading check + sub_1450b/1047c/14590
// chain into the blocking pw loop) is class L — verified live via the
// V2_PHASE_PW_* machinery; this predicate is the diffable prefix.
static bool v2_pw_gate_1041c(const GameState& g) {
    return g.active_vk_sel_b() != 0 &&                       // byte_2AA9A
           (g.frame_flags() & 3) == 0 &&    // word_28814 & 3
           (g.input_edges() & 0x1000) != 0 && // word_28898 ESC
           g.cmd_write() == 0;                // word_2A66F
}

void v2_transition_kick_102ad(GameState& g) {
    int16_t ac = (int16_t)g.game_mode_ac();
    if (ac >= 0) return;
    if (!(g.input_keys() & 0x1000)) return;
    uint16_t ac_u = (uint16_t)ac;
    if (ac_u == GAME_MODE_DEMO) {
        uint16_t level = g.level();
        // Demo interludes: ESC during the scene demo = skip the scene.
        // DS_LEVEL_LOAD already carries the scene head's next level (the
        // stripe decompression wrote it), so stopping the demo and falling
        // into the shared frame_flags|=1 tail transitions straight there.
        if (v2_lvx_demo_cid(level)) {
            g.game_mode_ac(0);
        } else if (level == 0x2B) {
            if (g.input_keys() != 0xFFFF) {
                g.game_mode_ac(1);
            } else {
                g.level_load(0);
                g.active_viking(0);
                g.game_mode_ac(0);
            }
        } else if (level == 0x2C) {
            g.active_viking(0);
            g.game_mode_ac(0);
        } else if (level == 0x2D) {
            g.game_mode_ac(1);
        } else if (level == 0x2E) {
            g.level_load(0x27);
            g.game_mode_ac(0);
        } else {
            uint16_t si = g.hud_sel_si();
            si += 2;
            uint16_t ax = g.word((uint16_t)(si + DS_TRANSITION_LEVEL_TBL));
            if (ax == 0xFFFF) si = 0;
            g.hud_sel_si(si);
            g.level_load(0x27);
            g.game_mode_ac(0);
        }
    } else if (ac_u == GAME_MODE_REPLAY) {
        g.level_load(g.level());
    } else {
        uint16_t bx = g.obj_queue_head();
        g.transition_buf_at(bx, 0x1000);                    // [bx+2193h]: the member, and the image where there is one
        g.transition_buf_at((uint16_t)(bx + 2), 0xFFFF);    // [bx+2195h]
        g.obj_queue_head((uint16_t)(g.obj_queue_head() + 2));   // add word_2A671, 2
        g.game_mode_ac(GAME_MODE_REPLAY);
        g.level_load(g.level());
    }
    g.frame_flags(g.frame_flags() | (1));
}

// V2_PHASE_PAUSE_ENTRY handler — orig sub_11ba5 BEFORE loc_11c1f
// (eip 0x1bbd..0x1c1c). Initializes pause/inventory state:
//   word_28925 = 0x11           (blink counter)
//   word_28927 = 1               (mode = carrying)
//   sprite [di+0x44D] &= 0xDFFF  (clear bit 13 of viking sprite flags)
//   sprite [di+0x114D] = 2       (sprite mode)
//   word_28923 = computed cursor pos
//   word_28921 = item from slot
//   sub_11f47: word_28929 = 0xFFFF, byte_2892B = 0xFF + proximity bytes
// Without this, v2 starts pause loop in mode 0 → sub_11cbb takes mode 0
// (browsing) handlers while orig is in mode 1 (carrying) → ds:0x441-44B and
// 0x414 diverge over loop iterations.
void v2_run_pause_entry(GameState& g) {
    // Mirror orig sub_11ba5 eip 0x1bb7-0x1bba: MOV ax, 0; CALL sub_177bb.
    // Plays SFX 0 (pause sound). Allocates handle in shadow's slot 0 (ds:0x990E).
    if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 0);
    // Mirror orig sub_11ba5 eips 0x1bbd..0x1c1c (DS-only writes; render skipped).
    g.quit_blink(0x11);     // word_28925 = 0x11
    g.quit_mode(1);         // word_28927 = 1 (mode = carrying)
    // Viking sprite flags update: di = word_288A2, sprite_di = ds:[di+0x1A85].
    {
        uint16_t di = g.active_viking();                  // word_288A2
        uint16_t sprite_di = g.obj_at(di).sub_slot();
        g.obj_at((uint16_t)(sprite_di)).spr_flags((uint16_t)(g.obj_at((uint16_t)(sprite_di)).spr_flags() & (uint16_t)~SPRF_BLINK));          // clear bit 13
        g.obj_at((uint16_t)(sprite_di)).spr_dirty(2);                // sprite mode = 2
    }
    // Mirror orig pause-entry render block (eip 0x1bdd..0x1c00) — full set:
    //   sub_10130, [v2_draw_tiles + v2_draw_sprites + v2_draw_ui +] sub_1de05,
    //   sub_165aa, sub_16661, sub_1406d, sub_1dd9c, [v2_draw_flagged_tiles +]
    //   sub_1c8f1(0xFFFE), [v2_draw_ui +] sub_1e0c7, sub_16775.
    // Inline v2_draw_* calls mirror m2c-added inline render at orig lines 4897/4905/4908.
    v2_vsync_wait_10130(g);                       // vsync wait (DECs 0xA39C from prev sub_16775)
    v2_draw_tiles(v2_current_ds_val);             // m2c-inline at line 4897
    v2_draw_sprites(v2_current_ds_val);           // m2c-inline at line 4897
    v2_draw_ui(v2_current_ds_val);                // m2c-inline at line 4897
    v2_bg_latch_1de05(g);                         // sub_1DE05: dirty rect update
    v2_game_loop_post_render(g);                  // sub_165aa + sub_16661 + sub_1406d
    v2_late_sprites_1dd9c(g);                     // sub_1DD9C: sprite scan-out tracking
    v2_draw_flagged_tiles(v2_current_ds_val);     // m2c-inline at line 4905
    v2_dirty_tile_scan_1c8f1(g, 0xFFFE);          // sub_1C8F1(ax=0xFFFE): door rendering
    v2_draw_ui(v2_current_ds_val);                // m2c-inline at line 4908
    v2_glyph_flush_1e0c7(g);                      // sub_1E0C7: UI render
    v2_page_flip_16775(g);                        // sub_16775: VGA page flip + scroll save (sets 0xA39C=1)
    // Cursor pos: di = word_288A2, si = [di+0x414]; di<<=1; si += di;
    //   word_28923 = si; si <<= 1; word_28921 = [si+0x3E4]
    {
        uint16_t di = g.active_viking();
        uint16_t si = g.word((uint16_t)(di + (DS_HUD_SEL)));
        di <<= 1;
        si += di;
        g.quit_active(si);                                          // word_28923
        si <<= 1;
        g.hud_blink_field(g.word((uint16_t)(si + (DS_HUD_ITEMS)))); // word_28921
    }
    // sub_11f47: viking proximity check (extracted).
    v2_viking_proximity_11f47(g);
}

// V2_PHASE_PAUSE_LOOP handler — Phase 3. One iteration of orig sub_11ba5
// loc_11c1f pause loop. Orig body (eip 0x1c1f..0x1c4c):
//   sub_12352 (input) → sub_11cbb (inventory) → PUSHF → sub_11c52 (blink)
//   → sub_11792 (render) → sub_16775 (page flip) → sub_10130 (vsync)
//   → sub_108c8 (sound) → ESC check → POPF/JNC loop
// v2 mirror: sync input + selector blink DS writes. sub_11cbb is complex
// (200+ lines) — mirror exists in v2_game_loop_pre_vm under #if 0, full
// per-iter version is TODO. For test mode + simple pause (just blink
// + ESC exit), this is enough.
// Returns true if pause loop should EXIT (cbb_exit from sub_11cbb OR transition+ESC).
// orig sub_11ba5 loc_11c1f exit: CF set by sub_11cbb STC OR (word_288AC&0x8000 AND
// word_28898&0x1000). JNC loops while CF clear.
bool v2_run_pause_loop_iter_exit(GameState& g);
void v2_run_pause_loop(GameState& g) {
    (void)v2_run_pause_loop_iter_exit(g);
}
bool v2_run_pause_loop_iter_exit(GameState& g) {
    // Input read: test mode → INPUT_UPDATE signal already updated.
    // V2_ONLY → drive ourselves — before the tick (the orig reads at loc_11c1f and signals
    // V2_PHASE_PAUSE_LOOP after sub_12352; see v2_run_viking_switch_loop).
#ifdef V2_ONLY
    v2_read_input_12352_iter(g);
#endif
    v2_blocking_loop_tick(g, "pause");  // counter + HEADLESS max-frames (see v2_run_viking_switch_loop)
    // Per orig loc_11c1f iter (eip 0x1c1f..0x1c4c):
    //   sub_12352 → sub_11cbb → sub_11c52 → sub_11792 → sub_16775 → sub_10130
    //   → sub_108c8 → sub_12d72 (if word_288AC bit15 set).
    // ALL must be mirrored — orig calls these per-iter, shadow must too or DS diverges.
    bool cbb_exit = v2_pause_items_11cbb(g);               // item interaction (ds:0x441-44B)
    bool esc_quit = false;
    v2_selector_blink_11c52(g);                            // selector blink DEC
    v2_hud_update_11792(g);                            // HUD update: healthbar/item/selector/portrait
    v2_page_flip_16775(g);                             // page flip (sets 0xA39C=1, 0x92EE pan)
    v2_vsync_wait_10130(g);                            // vsync wait (DECs 0xA39C to 0)
    v2_audio_tick_108c8(g);                            // audio handler (mute toggles + ALT)
    // sub_12d72: transition tick (only if word_288AC bit 15 set — JNZ from TEST 0x8000)
    if (g.game_mode_ac() & 0x8000) {
        // sub_12d72 (mirror from the v2_game_loop_pre_vm body)
        int16_t ax = (int16_t)g.game_mode_ac();
        if (ax == (int16_t)GAME_MODE_DEMO || ax == (int16_t)GAME_MODE_REPLAY) {
            if (g.input_keys() & 0x1000) {
                g.scratch_3ce(0xFFFF);
                g.scratch_3d0(0xFFFF);
            }
            if (g.scratch_3ce() != 0) {
                g.scratch_3ce((uint16_t)(g.scratch_3ce() - 1));
                g.input_accum(g.input_accum() | g.scratch_3d0());
            } else {
                uint16_t bx = g.obj_queue_head();
                g.input_accum(g.word((uint16_t)(bx + DS_OBJ_QUEUE_HEAD)));
                g.scratch_3d0(g.word((uint16_t)(bx + DS_OBJ_QUEUE_HEAD)));
                uint16_t cnt = g.word((uint16_t)(bx + DS_TRANSITION_CHUNK_BUF));
                g.scratch_3ce(cnt - 1);
                g.obj_queue_head(bx + 4);
            }
        }
        // orig eip 0x1c40-0x1c4a: TEST word_28898, 0x1000; JZ loc_11c4b; STC.
        // ESC during transition = exit.
        if (g.input_edges() & 0x1000) { cbb_exit = true; esc_quit = true; }
    }
    // UX stage 10: the console restarts the looping effects when its menu closes on
    // the continue path ($84AC / $EF75) and not on the quit exit ($84A2: $0338 |= 2).
    if (cbb_exit && !esc_quit && v2_snes_lane(g)) v2_snes_snd_menu_close();
    return cbb_exit;
}

// ============================================================================
// Password / quit-prompt screen — shared mirror functions.
//
// orig flow (sub_1041c → sub_104a1 → loc_104c3 loop → loc_104ff cleanup):
//   1. sub_1041c trigger checks (Start press) — unchanged in v2
//   2. PRE-LOOP setup (palette + sub_1450b + sub_1047c body + sub_104a1 prelude
//      DS writes + first sub_1E0C7 + sub_16775)
//   3. LOOP body per iter (3× word_3287c=1+sub_10130 + sub_1DE05 + sub_12352
//      input + sub_10555 selector blink + sub_105cb Y/N exit check)
//   4. POST-LOOP cleanup (post-loop sub_12352 + word_28814 |= 2 if Y +
//      double render pass + sub_12816 glyph clear + optional sub_14590)
//
// Each step has shared helper. Test mode: orig signals PW_ENTRY (step 2),
// TRANSITION_TEXT per iter (step 3), PW_EXIT (step 4) and v2 mirrors. V2_ONLY:
// v2_phase_pre_vm calls all three inline (no orig signals). NO logic
// duplication — only the dispatch differs (signals vs inline spin).
// ============================================================================

// (The per-iter exit reason captured by v2_pw_iter_body and read by v2_pw_post_loop, and the mark that
// v2_pw_pre_loop called v2_save_game_1450b — which v2_pw_post_loop's JMP sub_14590 cleanup goes by — are the
// engine's pw_last_exit_ax / pw_last_exit_valid and pw_did_save_1450b, engine/engine.h.)

// Step 2: PRE-LOOP setup. Mirrors orig's pre-sub_104a1 setup, choosing
// between sub_1047c (ESC path, ax=2) and sub_103ca (F10/ALT+X/ALT+Q path,
// ax=3 + 4× password chars).
//
// Two paths reach sub_104a1:
//   1. ESC: sub_1041c → loc_10469 → sub_1450b + sub_1047c. sub_1047c falls
//      through into sub_104a1. Setup uses ax=2 / si=0xF / di=0xC.
//   2. F10/ALT+X/ALT+Q: sub_10350 sets byte_31690/31684/31679/3165C, then
//      loc_10389 → sub_103ca → CALL sub_104a1. Setup uses ax=3 / si=0xD /
//      di=0xC + 4× sub_1241e for password chars.
//
// PW_ENTRY signal fires INSIDE sub_104a1 (eip 0x04A1) — AFTER the path was
// already chosen and setup ran in real DS. We detect the path via shadow
// byte_31690/31684/31679/3165C state (mirrored by PART A in v2_phase_post_flip3).
// sub_10555: quit/password prompt blink tick. DEC [445]; every 16th tick
// ([445]&0xF==0) redraw the highlighted/normal option text (phase from
// [445]&0x10, option from [443]): texts 6/5/4 at si 0x10/0x15/0x16, di 0x0F;
// then 165AA + 1DD9C + 1C8F1(ax=0xFFFF — the ONLY 0xFFFF site) + 1E0C7 +
// the 16775 flip tail (no vsync wait inside).
void v2_pw_blink_10555(GameState& g) {
    g.quit_blink((uint16_t)(g.quit_blink() - 1));            // DEC word_28925
    if ((g.quit_blink() & 0xF) != 0) return;
    uint16_t si_b, ax_b;
    if (g.quit_blink() & 0x10) {
        si_b = (g.quit_active() != 0) ? 0x15 : 0x10;
        ax_b = 6;
    } else {
        if (g.quit_active() == 0) { si_b = 0x10; ax_b = 5; }
        else { si_b = 0x16; ax_b = 4; }
    }
    v2_text_print_1265b(g, ax_b, si_b, 0x0F);        // CALL sub_1265B (dedup — was an inline copy)
    // №53: orig 01A2:0580/0x5B2 call ONLY sub_165aa (no sub_16661/sub_1406d)
    v2_page_rotate_165aa(g);                         // sub_165AA
    v2_late_sprites_1dd9c(g);
    v2_dirty_tile_scan_1c8f1(g, 0xFFFF);
    v2_glyph_flush_1e0c7(g);
    v2_page_flip_16775(g);
}

void v2_pw_pre_loop(GameState& g) {
    // Detect F10/ALT+X/ALT+Q (quit-prompt path) vs ESC (pause path) via shadow
    // spec-state bytes. Match orig sub_10350 logic (seg000.cpp lines 2564-2570):
    //   F10 alone:    byte_31690 == 1
    //   ALT+X:        byte_31684 == 1 && byte_31679 == 1
    //   ALT+Q:        byte_31684 == 1 && byte_3165c == 1
    bool is_quit_path = (g.key_f10_b() == 1) ||
                        (g.key_alt_b() == 1 && g.key_x_b() == 1) ||
                        (g.key_alt_b() == 1 && g.key_q_b() == 1);
    uint16_t ax_first = is_quit_path ? 3 : 2;
    uint16_t si_first = is_quit_path ? 0x0D : 0x0F;

    // Palette source bytes ds:0x7F0B/C/D = 0 (mirror of orig loc_10389 eip
    // 0x396-0x03A3 — both F10 path's sub_10389 AND ESC path's sub_1041c eip
    // 0x448-0x455 do this; ESC path uses word_303eb at ds:0x340B aliasing).
    // Both orig paths also OUT color 3 = (0,0,0) (eip 0x38B / 0x43D).
    g.pal_src_bset(DS_DAC_R - DS_PAL_SRC, 0); g.pal_src_bset(DS_DAC_G - DS_PAL_SRC, 0); g.pal_src_bset(DS_DAC_B - DS_PAL_SRC, 0);
    g.eng.video.dac[9] = 0; g.eng.video.dac[10] = 0; g.eng.video.dac[11] = 0; // shadow DAC
   
    // Conditional sub_1450b: orig loc_10389 eip 0x3A8-0x3B3 (F10 path) and
    // sub_103ca eip 0x45A-0x465 (ESC path) check `byte_28822|28823|28824`. If
    // all 0 → call sub_1450b(4,4,4) which writes ds:0x342/343/344=8, ds:0x7EFD|=1,
    // ds:0x7EFE=4, ds:0x7F00=0x8202, then JMP sub_10e99 (palette transform).
    // Track the call so post_loop can mirror the matching sub_14590 cleanup
    // (orig's JMP sub_14590 at loc_103b7 eip 0x3C6 / loc_10469 eip 0x478).
    g.eng.pw_did_save_1450b = false;
    if (!(g.pal_shade_r_b() | g.pal_shade_g_b() | g.pal_shade_b_b())) {
        v2_save_game_1450b(g, 4, 4, 4);
        g.eng.pw_did_save_1450b = true;
    }
    // sub_177bb(0) — pause SFX (both paths)
    if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 0);

    // First text call: sub_1047c eip 0x489-0x492 (ax=2) OR sub_103ca eip
    // 0x03D7-0x03E0 (ax=3). Both go through loc_124a9 which calls sub_12515,
    // sub_12529, sub_12549, sub_12388, loc_124c5.
    v2_text_lookup_12515(g, ax_first);
    { uint16_t bx_t = g.text_idx();
      v2_text_dims_12529(g, bx_t);
      uint16_t ax_h = g.scratch_36();
      v2_text_align_12549(g, ax_h);
      uint16_t si_t = si_first, di_t = 0x0C;
      v2_text_frame_12388(g, si_t, di_t, (uint8_t)ax_h);
      v2_text_render_124c5(g, si_t + 1, di_t + 1, bx_t); }

    // Second text call: sub_1047c eip 0x495-0x49E / sub_103ca eip 0x03E3-0x03EC.
    // Both use ax=5, si=0x10, di=0xF via sub_1265b.
    v2_text_print_1265b(g, 5, 0x10, 0x0F);

    // F10/quit path only: 4× sub_1241e for saved password chars (sub_103ca
    // eip 0x03EF-0x040A). ESC path doesn't render password chars.
    if (is_quit_path) {
        uint16_t si_pw = 0x12, di_pw = 0x11;
        v2_glyph_put_1241e(g, (uint8_t)g.pw_chars(0), si_pw, di_pw); // word_287F0
        v2_glyph_put_1241e(g, (uint8_t)g.pw_chars(1), si_pw, di_pw); // word_287F2
        v2_glyph_put_1241e(g, (uint8_t)g.pw_chars(2), si_pw, di_pw); // word_287F4
        v2_glyph_put_1241e(g, (uint8_t)g.pw_chars(3), si_pw, di_pw); // word_287F6
    }

    // sub_104a1 prelude: DS writes + first render pair (eip 0x04A1-0x04C0)
    g.quit_blink(0x11);           // word_28925
    g.quit_active(1);             // word_28923 = cursor pos
    g.glyph_dirty_b(1);                            // byte_31A4B
    // №58: orig eip 0x4B4-0x4B9 (PUSHF/CLI; MOV ax,3Fh; OUT 3C9,al ×3; POPF)
    // writes DAC color 3 = white — the index was armed by the OUT 3C8,3 in
    // sub_103ca (0x3D5) / sub_1047c (0x487). Mirror into the shadow DAC.
    g.eng.video.dac[9] = 0x3F; g.eng.video.dac[10] = 0x3F; g.eng.video.dac[11] = 0x3F;
    // m2c-inline at orig 2739: v2_draw_ui before sub_1e0c7
    v2_draw_ui(v2_current_ds_val);
    v2_glyph_flush_1e0c7(g);
    v2_page_flip_16775(g);
    g.eng.pw_last_exit_valid = false;
}

// Step 3: ONE iter body (loc_104c3 per-iter): vsync ×3 + sub_1DE05 + sub_12352
// input + sub_10555 selector blink + sub_105cb Y/N+arrow handling. Returns
// true when exit condition met; in that case stores exit_ax in the engine's pw_last_exit_ax
// for v2_pw_post_loop to consume.
// sub_105cb: password/quit-screen exit check. Arrow edges 0x200/0x100 move
// the Y/N cursor ([443] DEC/INC bounded 0..1) and reprint the selection via
// sub_1265b (text 4 at (0x16,0x0F) / text 5 at (0x10,0x0F)), [445]=0x11
// blink reload. Exit: Enter (0x8000) → CF=1 ax=[443]; ESC (0x1000) → CF=1
// ax=1; spec-key Y ([9181], live SDL state — the m2c port refreshes the DS
// byte right before the TEST) → CF=1 ax=0; N ([919D]) → CF=1 ax=1; else
// CF=0. The port also consumes the taken Enter/ESC edge from
// (the press_snap consume that was inline in orig sub_105cb is gone
// with the snap itself).
static bool v2_pw_exit_check_105cb(GameState& g, uint16_t* out_ax) {
    uint16_t ni = g.input_edges();
    if (ni & 0x200) {
        if (g.quit_active() != 0) {
            g.quit_active((uint16_t)(g.quit_active() - 1));    // DEC word_28923
            g.quit_blink(0x11);
            v2_text_print_1265b(g, 4, 0x16, 0x0F);             // sub_1265b
        }
    }
    if (ni & 0x100) {
        if (g.quit_active() == 0) {
            g.quit_active((uint16_t)(g.quit_active() + 1));    // INC word_28923
            g.quit_blink(0x11);
            v2_text_print_1265b(g, 5, 0x10, 0x0F);             // sub_1265b
        }
    }
    uint16_t exit_ax; bool exit;
    if (ni & 0x8000) { exit_ax = g.quit_active(); exit = true; }
    else if (ni & 0x1000) { exit_ax = 1; exit = true; }
    else {
        // Y/N: live state read (no snap) — see seg000 sub_105cb note about why.
        g.spec_key_y_b(v2_host_key_now(g, 0x9181));  // SDL Y — live atomic
        if (g.spec_key_y_b() != 0) { exit_ax = 0; exit = true; }
        else {
            g.spec_key_n_b(v2_host_key_now(g, 0x919D));  // SDL N — live atomic
            if (g.spec_key_n_b() != 0) { exit_ax = 1; exit = true; }
            else { exit_ax = 0; exit = false; }
        }
    }
    // The explicit press_snap consume that lived here is gone with the
    // snap itself: the orig post-loop sub_12352 (eip 0x04F1) now kills the
    // edge exactly like DOS, and nothing resurrects it next frame.
    *out_ax = exit_ax;
    return exit;
}

static bool v2_pw_iter_body(GameState& g) {
    // (the frame-counter tick sits after this iteration's input read below: the orig
    // signals V2_PHASE_TRANSITION_TEXT after its sub_12352 — see v2_run_viking_switch_loop)
    g.vsync_count(1);            // word_3287C
    v2_vsync_wait_10130(g);
    // The orig loc_104c3 iteration draws nothing and flips nothing: sub_16775 ran once before
    // the loop (the box is on the shown page — the sub_1E0C7 mirror recorded its glyph cells,
    // the flip composed them, v2_render_funcs.h page lists) and runs again only inside the blink
    // branch (sub_10555, every 16 iterations). The m2c-inline composition + per-iteration
    // publish that lived here painted a fresh "all active objects" frame every iteration —
    // objects the passes had not drawn appeared, the priority tiles were missing, and the
    // erased sprites of this pass's sub_1DE05 lingered (the TLPT bomb / Olaf-behind-the-column
    // divergence, 2026-09-11). Gone: the display keeps the page of the last flip, as on DOS.
    v2_bg_latch_1de05(g);
    g.vsync_count(1);
    v2_vsync_wait_10130(g);
    g.vsync_count(1);
    v2_vsync_wait_10130(g);
    // sub_12352 (input): test mode → INPUT_UPDATE signal already updated
    // shadow_28896/8/A. V2_ONLY → drive ourselves.
#ifdef V2_ONLY
    v2_read_input_12352_iter(g);
#endif
    // The frame-counter tick (counter, frame-tagged replay drain, headless max-frames) after
    // this iteration's read — the orig signals V2_PHASE_TRANSITION_TEXT after its sub_12352,
    // so the test-mode mirror body (this function) always ran after the read; V2_ONLY now
    // reads first too (see v2_run_viking_switch_loop).
    v2_blocking_loop_tick(g, "pw_body");  // counter + HEADLESS max-frames (see v2_run_viking_switch_loop)
    // sub_10555: password blink (extracted).
    v2_pw_blink_10555(g);
    // sub_105CB: password exit check (extracted).
    uint16_t exit_ax;
    bool exit = v2_pw_exit_check_105cb(g, &exit_ax);
    if (exit) {
        g.eng.pw_last_exit_ax = exit_ax;
        g.eng.pw_last_exit_valid = true;
    }
    return exit;
}

// Step 4: POST-LOOP cleanup. Mirrors loc_104f0 (post-loop sub_12352 + word_28814
// toggle if Y) and loc_104ff (double render pass + sub_12816 glyph clear).
// Reads exit_ax stored by v2_pw_iter_body.
static void v2_pw_post_loop(GameState& g) {
    uint16_t exit_ax = g.eng.pw_last_exit_valid ? g.eng.pw_last_exit_ax : 1;
    // After loop: sub_12352 (one more input read).
    // Test mode → INPUT_UPDATE signal already updated shadow input.
    // V2_ONLY → drive ourselves.
#ifdef V2_ONLY
    v2_read_input_12352_iter(g);
#endif
    if (exit_ax == 0) g.frame_flags(g.frame_flags() | (2));   // OR word_28814, 2
    // UX stage 10: the prompt opened with the console's menu sound (SFX 0 -> $890A + 0xE7);
    // its continue exit restarts the looping effects ($8943), the quit exit (Y) does not.
    if (exit_ax != 0 && v2_snes_lane(g)) v2_snes_snd_menu_close();
    // loc_104FF: cleanup renders (orig lines 2779-2807, two iterations of full render block)
    g.text_fullscreen(1);        // word_31A49 = 1
    g.ui_throttle(0);            // word_31DBC = 0
    for (int i = 0; i < 2; i++) {
        v2_vsync_wait_10130(g);
        // m2c-inline at orig 2784/2797: v2_draw_tiles/sprites/ui before sub_1de05
        v2_draw_tiles(v2_current_ds_val);
        v2_draw_sprites(v2_current_ds_val);
        v2_draw_ui(v2_current_ds_val);
        v2_bg_latch_1de05(g);
        // №53: orig 01A2:0513/0533 call ONLY sub_165aa (no sub_16661/sub_1406d)
        v2_page_rotate_165aa(g);
        v2_late_sprites_1dd9c(g);
        // m2c-inline at orig 2788/2801: v2_draw_flagged_tiles before sub_1c8f1
        v2_draw_flagged_tiles(v2_current_ds_val);
        v2_dirty_tile_scan_1c8f1(g, 0xFFFE);
        // m2c-inline at orig 2792/2804: v2_draw_ui before sub_1e0c7
        v2_draw_ui(v2_current_ds_val);
        v2_glyph_flush_1e0c7(g);
        v2_page_flip_16775(g);
    }
    g.text_fullscreen(0);            // word_31A49 = 0
    v2_glyph_list_clear_12816(g);                          // sub_12816: clear glyph buffer
    // Orig JMP sub_14590 (loc_103b7 eip 0x3C6 / loc_10469 eip 0x478) after the
    // dialog loop exits. Body at seg000 line 10262+: clears ds:0x342/343/344=0,
    // ds:0x7EFD &= 0xFE, conditional ds:0x7F00 = 0x7F02, ds:0x7EFE=4, then JMP
    // sub_10e99 (palette retransform with shade=0). Only mirror if pre_loop
    // entered the path that called sub_1450b.
    if (g.eng.pw_did_save_1450b) {
        g.pal_shade_r_b(0); g.pal_shade_g_b(0); g.pal_shade_b_b(0);
        g.pal_flags_b(g.pal_flags_b() & (0xFE));
        if (g.pal_flags_b() == 0)
            g.pal_src_ptr(DS_PAL_SRC);
        v2_probe_ladder_req4(7);
        g.pal_req(4);
        v2_pal_correct_10e99(g);
        g.eng.pw_did_save_1450b = false;
    }
}

// V2_PHASE_PW_ENTRY signal handler — orig calls just before sub_104a1 prelude.
void v2_run_pw_entry(GameState& g) { v2_pw_pre_loop(g); }

// V2_PHASE_PW_EXIT signal handler — orig calls at loc_104ff after loop exit.
void v2_run_pw_exit(GameState& g) { v2_pw_post_loop(g); }

// V2_PHASE_INPUT_UPDATE signal handler — fires from inside orig sub_12352.
// One call per orig sub_12352 → one v2_read_input_12352_iter on shadow → shadow input
// (word_28896/28898/2889A) tracks orig 1:1 across all call sites.
void v2_run_input_update(GameState& g) { v2_read_input_12352_iter(g); }

// V2_PHASE_TRANSITION_TEXT handler — Phase 4. ONE iter of orig sub_104a1
// loc_104c3 quit-prompt loop. Discards iter exit return (orig's sub_105cb
// CF result) — orig's main thread observes it via its own jump; v2's exit
// signal is V2_PHASE_PW_EXIT below.
void v2_run_transition_text_loop(GameState& g) {
    // One tick per iteration, and it is v2_pw_iter_body's (after this iteration's
    // read, before the blink — the same place the V2_ONLY inline loops tick, so both
    // builds run the same replay clock here). An earlier fix had added a second tick in this
    // handler on the belief that the loop did not bump the counter at all; the body
    // already did, and the test build stepped the counter twice per iteration of the
    // quit prompt / text box (2026-09-12: a frame-tagged event inside the box landed
    // after half the iterations the game build needed, the box blinked every 32
    // counter steps instead of 16, and a max-frames budget was spent twice as fast).
    // The canon recordings that pass through the box were moved onto the single tick
    // (tests/replays, scratch retag.py: outside the box T - red(T), inside T0' + ceil((T-T0)/2)).
    (void)v2_pw_iter_body(g);
}

// V2_PHASE_PASSWORD_PROMPT handler — sub_1041c trigger only (no DS writes
// of its own). Loop body handled by V2_PHASE_TRANSITION_TEXT.
void v2_run_password_prompt(GameState& g) { (void)g; }

// ============================================================================
// V2 game thread — barrier-synchronized with original game loop.
// v2 runs in its own thread. seg000 signals each phase via v2_signal_phase().
// Both threads process the same phase simultaneously on different data.
// ============================================================================

static std::mutex v2_barrier_mutex;
static std::condition_variable v2_cv_start, v2_cv_done;
static int v2_pending_phase = -1;    // -1=idle, -2=quit
static bool v2_phase_complete = true;
static uint16_t v2_barrier_ds = 0;
static std::thread v2_game_thread;

// Hang detector: tracks current phase + last progress timestamp
static std::atomic<int> v2_current_phase{-1};       // phase v2 thread is processing right now
static std::atomic<int> v2_last_render_sub{0};      // the last render phase entered: 1..3, 0 from FRAME_BEGIN to render1 (compose.h MOTION EXACT)
// compose.h (the presenter's MOTION EXACT / CAMERA SMOOTH): the sub-frame of the flip being
// captured — the last render phase entered (1..3): a flip in render1..3 carries its own, a flip
// after it (post_flip1..3 flips again for the HUD) the sub-frame whose catch-up step the
// sub-sprites stand at; 0 from FRAME_BEGIN until render1 — a flip of the frame's PRE_VM / VM /
// POST_VM (a blocking loop's, the level load's: the fade-out of the old world, sub_115d2's five,
// the fade-in's 71) shows the objects at the previous frame's end (the integrator has not run)
// and the camera where the frame's render sequence will START (the movers have not run; sub_115d2
// moves it before the fade-in, each of its flips reports the camera as it then stands). Until
// 2026-10-07 the marker kept the previous frame's 3 through those flips; for the sprites 0 and 3
// are the same point (the frame's end), the camera ring needs the difference (compose.cpp
// cam_exact: a sub-frame-0 flip records the PREVIOUS frame's end, the new world's first frame
// found no predecessor otherwise and took its own clamped movement backwards).
int v2_flip_subframe(void) {
    return v2_last_render_sub.load(std::memory_order_relaxed);
}
static std::atomic<uint64_t> v2_last_progress_ms{0}; // last time signal_phase OR phase_complete advanced
static std::thread v2_hang_detector_thread;
static std::atomic<bool> v2_hang_detector_quit{false};

// one phase on the game thread — a frame phase, or a blocking-loop phase of the test build:
// the hang detector's marks, the dispatch, the per-phase verify
static void v2_run_phase(GameState& g, int phase, uint16_t ds) {
        static const char* phase_names[] = {
            "FRAME_BEGIN", "PRE_VM", "VM", "POST_VM",
            "RENDER1", "POST_FLIP1", "RENDER2", "POST_FLIP2",
            "RENDER3", "AUDIO_TICK", "POST_FLIP3", "FRAME_END",
            // Blocking phases:
            "VIKING_SWITCH_LOOP", "PAUSE_LOOP",
            "TRANSITION_TEXT", "PASSWORD_PROMPT", "PRE_SUB_1086F",
            "PW_ENTRY", "PW_EXIT"
        };
        // Track for hang detector
        v2_current_phase.store(phase, std::memory_order_relaxed);
        v2_shadow_input_apply(g);   // the live keys test mode's window reported since the last phase (engine/input.cpp)
        if (phase == V2_PHASE_RENDER1) v2_last_render_sub.store(1, std::memory_order_relaxed);   // the sub-frame the flips report (v2_flip_subframe)
        else if (phase == V2_PHASE_RENDER2) v2_last_render_sub.store(2, std::memory_order_relaxed);
        else if (phase == V2_PHASE_RENDER3) v2_last_render_sub.store(3, std::memory_order_relaxed);
        else if (phase == V2_PHASE_FRAME_BEGIN) v2_last_render_sub.store(0, std::memory_order_relaxed);   // a flip before render1 is the frame's start (see v2_flip_subframe)
        v2_last_progress_ms.store(SDL_GetTicks(), std::memory_order_relaxed);
        switch (phase) {
            case V2_PHASE_FRAME_BEGIN:  v2_phase_frame_begin(g, ds); break;
            case V2_PHASE_PRE_VM:       v2_phase_pre_vm(g, ds); break;
            case V2_PHASE_VM:           v2_phase_vm(g, ds); break;
            case V2_PHASE_POST_VM:      v2_phase_post_vm(g, ds); break;
            case V2_PHASE_RENDER1:      v2_phase_render1(g, ds); break;
            case V2_PHASE_POST_FLIP1:   v2_phase_post_flip1(g, ds); break;
            case V2_PHASE_RENDER2:      v2_phase_render2(g, ds); break;
            case V2_PHASE_POST_FLIP2:   v2_phase_post_flip2(g, ds); break;
            case V2_PHASE_RENDER3:      v2_phase_render3(g, ds); break;
            case V2_PHASE_AUDIO_TICK:   { v2_phase_audio_tick(g, ds); break; }
            case V2_PHASE_POST_FLIP3:   v2_phase_post_flip3(g, ds); break;
            case V2_PHASE_FRAME_END:    v2_phase_frame_end(g, ds); break;
            // === Blocking phase handlers ===
            // Each runs FULL blocking loop in v2 thread, parallel to orig's own
            // blocking loop. Both spin reading input from shared SDL state, both
            // exit on same input. Verify clean (input_keys/input_keys_v2 atomic).
            case V2_PHASE_VIKING_SWITCH_LOOP: v2_run_viking_switch_loop(g); break;
            case V2_PHASE_PAUSE_ENTRY: { v2_run_pause_entry(g); break; }
            case V2_PHASE_PAUSE_LOOP:         v2_run_pause_loop(g); break;
            case V2_PHASE_TRANSITION_TEXT:    v2_run_transition_text_loop(g); break;
            case V2_PHASE_PASSWORD_PROMPT:    v2_run_password_prompt(g); break;
            case V2_PHASE_PRE_SUB_1086F:      v2_cmd_loop_1086f(g); break;
            case V2_PHASE_PW_ENTRY:           v2_run_pw_entry(g); break;
            case V2_PHASE_PW_EXIT:            v2_run_pw_exit(g); break;
            case V2_PHASE_INPUT_UPDATE:       v2_run_input_update(g); break;
        }
        // Universal per-phase DS verify after each phase completes (skip blocking phases): the listener's
        if (phase >= 0 && phase <= V2_PHASE_FRAME_END)
            v2_watch_phase_done(phase_names[phase], phase == V2_PHASE_FRAME_END);

        // Phase done — clear current_phase to signal "idle"
        v2_current_phase.store(-1, std::memory_order_relaxed);
        v2_last_progress_ms.store(SDL_GetTicks(), std::memory_order_relaxed);
}

#ifndef V2_ONLY
// test mode: the phases arrive from the orig thread through the barrier (v2_signal_phase)
static void v2_game_thread_func() {
    while (true) {
        std::unique_lock<std::mutex> lock(v2_barrier_mutex);
        v2_cv_start.wait(lock, []{ return v2_pending_phase != -1; });

        int phase = v2_pending_phase;
        uint16_t ds = v2_barrier_ds;
        lock.unlock();

        if (phase == -2) break; // quit

        v2_run_phase(g_game, phase, ds);

        lock.lock();
        v2_pending_phase = -1;
        v2_phase_complete = true;
        v2_cv_done.notify_one();
    }
}
#else
std::atomic<bool> v2_game_thread_done{false};   // the frame loop has left (v2_game_thread_stop waits on it)
// The game build (2026-09-15): the simulation thread runs the frame loop itself — the twelve
// phases of one game frame in the orig's order, no barrier (nothing sits on the other side of
// it here; the blocking loops are inline in the mirrors). Formerly v2_main.cpp's loop signalled
// the phases one by one from the main thread, which now belongs to the SDL events and the
// presenter. The pacing is the vsync waits inside the phases (v2_tick_sleep); the 16 ms sleep
// at the bottom only bounds the spins that flip nothing (menus, idle).
// FRAME DELAY (v2_timing.h): the frame starts late by what the refresh leaves after the frame's own
// work up to render1's flip — measured as an average with a safety of half again, plus the
// presenter's latch margin (the flip must be captured before the presenter latches for that
// refresh) and a millisecond — counted from the last vsync wait's return. A wait that finds its
// vsync already fired (v2_vs_pending) means the flip missed the refresh: the work estimate is
// raised to what that frame took, times 1.5, and decays back through the average.
namespace {
struct FrameDelay { double work1_ema = 0.0; double slept = 0.0; uint64_t start = 0; uint32_t pending_seen = 0; bool active = false; };
FrameDelay g_fd;
void v2_frame_delay_sleep(bool novsync) {
    g_fd.active = false; g_fd.slept = 0.0;
    g_fd.start = SDL_GetPerformanceCounter();
    if (novsync || !v2_options.frame_delay.load()) return;
    const double period = v2_vsync_game_period_ms();
    const uint64_t wake = v2_vs_last_wake.load(std::memory_order_relaxed);
    if (period <= 0.0 || wake == 0) return;
    const double freq = (double)SDL_GetPerformanceFrequency();
    double margin = g_fd.work1_ema * 1.5 + v2_presenter_latch_margin_ms() + 1.0;
    if (g_fd.work1_ema <= 0.0) return;                 // nothing measured yet: no delay
    if (margin > period * 0.75) return;                // the frame's work fills the refresh: no room
    const double target_ms = period - margin;          // after the wake
    for (;;) {
        const double since = (double)(SDL_GetPerformanceCounter() - wake) / freq * 1000.0;
        if (since >= target_ms || need_quit) break;
        const double left = target_ms - since;
        if (left > 1.5) SDL_Delay((Uint32)(left - 1.0)); else SDL_Delay(0);
    }
    const uint64_t now = SDL_GetPerformanceCounter();
    g_fd.slept = (double)(now - g_fd.start) / freq * 1000.0;
    g_fd.start = now; g_fd.active = true;
    g_fd.pending_seen = v2_vs_pending.load(std::memory_order_relaxed);
}
// after render1 (its flip captured, its vsync waited): the work to the flip, the miss check
void v2_frame_delay_note_render1(void) {
    const double freq = (double)SDL_GetPerformanceFrequency();
    const uint64_t flip1 = v2_smooth_last_flip_ticks();
    if (!flip1 || flip1 < g_fd.start) return;          // no flip this frame (a chunk screen's frame without one, a menu)
    const double work1 = (double)(flip1 - g_fd.start) / freq * 1000.0;
    const bool late = g_fd.active && v2_vs_pending.load(std::memory_order_relaxed) != g_fd.pending_seen;
    if (late) { v2_stats.frame_delay_late.fetch_add(1, std::memory_order_relaxed); if (work1 * 1.5 > g_fd.work1_ema) g_fd.work1_ema = work1 * 1.5; }
    else g_fd.work1_ema = g_fd.work1_ema > 0.0 ? g_fd.work1_ema * 0.8 + work1 * 0.2 : work1;
    v2_stats.frame_delay_ms_x100.store((int)(g_fd.slept * 100.0 + 0.5), std::memory_order_relaxed);
    // debug: V2_FRAME_DELAY_TRACE=1 — one line per frame: the sleep, the work to the flip, its average, the miss
    static const bool tr = dbg::is_set("V2_FRAME_DELAY_TRACE");
    if (tr) v2_log(Log::Loop, "V2-FDELAY f%d slept=%.2f work1=%.2f ema=%.2f period=%.2f latch=%.2f%s\n", g_engine.game_frame, g_fd.slept, work1, g_fd.work1_ema,
                    v2_vsync_game_period_ms(), v2_presenter_latch_margin_ms(), late ? " LATE" : "");
}
}  // namespace

// ============================================================================
// The twin (debug: V2_TWIN=1) — the test of the engine as an instance.
//
// A second engine of the process — a state, far memory, a frame, pages, a shadow VGA and a sound driver of its
// own, none of them the game's — runs the same game beside the game's own engine. It has no devices (engine/host.h):
// what the game depends on of the process around it — the keys — it is given from the tape, the answers the game's
// engine got, in the order of the questions; it publishes nothing, waits for nothing, and its sound driver plays
// into a silent chip, ticked by its own frame counter. After the game's entry and after every frame of the game the
// twin runs the same — the entry, the twelve phases — and must stand where the game stands: every byte of the
// DS, the level's segments, the shadow VGA with its DAC, the pages' tile words and the engine's own words are
// compared, and the tape must be spent. A difference ends the run and says where.
//
// What the twin proves: a running game is its state and its engine — nothing a frame reads or stores lives in a
// variable of the process — and two of them stand side by side. Its limits: the native sound driver, the driver
// ticked by frames (arming the twin switches the frame mode on, as a lockstep game does), no state image loaded at
// the start (V2_LOAD_STATE) or by a lockstep's host, and no request of the F1 menu that changes the game (the twin
// follows the keys and the pads, not the menu).
// ============================================================================
namespace {
struct V2Twin {
    V2EngineParts parts;                                   // every part new, as an engine's start
    std::unique_ptr<V2GsEvac> fields{new V2GsEvac()};
    Engine eng{*parts.mem, *parts.frame, *parts.pages, *parts.video, *parts.sound};
    GameState g{*fields, eng};
    V2HostTape tape;
    long frames = 0;
};
V2Twin* g_twin = nullptr;

[[noreturn]] void v2_twin_parted(const char* text) {
    v2_log_out(Log::Game, "%s\n", text);
    v2_port_fatal(text);
}
// two runs of bytes that must be the same: the first difference ends the run
void v2_twin_same(const char* what, const uint8_t* a, const uint8_t* b, size_t n, const char* at) {
    if (memcmp(a, b, n) == 0) return;
    size_t i = 0, diffs = 0;
    for (size_t k = 0; k < n; k++) if (a[k] != b[k]) { if (!diffs) i = k; diffs++; }
    char text[320];
    snprintf(text, sizeof text, "V2-TWIN: DIVERGE at %s, game frame %d: %s differs in %zu bytes, the first at %04zX: game %02X, twin %02X",
             at, g_engine.game_frame, what, diffs, i, a[i], b[i]);
    v2_twin_parted(text);
}
void v2_twin_same_word(const char* what, long a, long b, const char* at) {
    if (a == b) return;
    char text[256];
    snprintf(text, sizeof text, "V2-TWIN: DIVERGE at %s, game frame %d: %s: game %ld, twin %ld", at, g_engine.game_frame, what, a, b);
    v2_twin_parted(text);
}
// the twin against the game, where both have finished the same step
void v2_twin_compare(const char* at) {
    V2Twin& t = *g_twin;
    if (!t.tape.spent()) {
        char text[256];
        snprintf(text, sizeof text, "V2-TWIN: DIVERGE at %s, game frame %d: the twin asked %zu of the game's %zu questions to the host",
                 at, g_engine.game_frame, t.tape.rd, t.tape.q.size());
        v2_twin_parted(text);
    }
    t.tape.rewind();
    static uint8_t held_a[0x10000], held_b[0x10000];
    v2_twin_same("the DS", g_game.segment(held_a), t.g.segment(held_b), 0x10000, at);
    const Engine& a = g_engine; const Engine& b = t.eng;
    v2_twin_same_word("the frame counter", a.game_frame, b.game_frame, at);
    v2_twin_same_word("the render frame", a.render_frame, b.render_frame, at);
    v2_twin_same_word("the level loaded", a.current_level, b.current_level, at);
    v2_twin_same_word("the world's generation", (long)a.world_gen, (long)b.world_gen, at);
    v2_twin_same_word("the view's width", a.view_w, b.view_w, at);
    v2_twin_same_word("the view's height", a.view_h, b.view_h, at);
    v2_twin_same_word("the script VM's DI", a.vm_di_track, b.vm_di_track, at);
    v2_twin_same_word("the palette's tick", a.pal_tick_acc, b.pal_tick_acc, at);
    v2_twin_same_word("the page flips", a.pageflip_count, b.pageflip_count, at);
    const V2FarMemory& ma = a.mem; const V2FarMemory& mb = b.mem;
    v2_twin_same("the tile map", ma.tilemap, mb.tilemap, sizeof ma.tilemap, at);
    v2_twin_same("the tile graphics", ma.tilegfx, mb.tilegfx, sizeof ma.tilegfx, at);
    v2_twin_same("the animation data", ma.animdata, mb.animdata, sizeof ma.animdata, at);
    v2_twin_same("the GS segment", ma.gs, mb.gs, sizeof ma.gs, at);
    v2_twin_same("the tile data", ma.gs_tiledata, mb.gs_tiledata, sizeof ma.gs_tiledata, at);
    v2_twin_same("the sound arena", ma.sound, mb.sound, sizeof ma.sound, at);
    v2_twin_same("the chunk buffer", ma.chunk, mb.chunk, sizeof ma.chunk, at);
    v2_twin_same("the FS segment", ma.fs, mb.fs, sizeof ma.fs, at);
    v2_twin_same("the sprite segment", ma.sprite, mb.sprite, sizeof ma.sprite, at);
    for (int k = 0; k < V2_DOS_BLOCKS; k++) {
        v2_twin_same_word("a block's segment", ma.block_seg[k], mb.block_seg[k], at);
        v2_twin_same_word("a block's size", (long)ma.block_bytes[k], (long)mb.block_bytes[k], at);
    }
    v2_twin_same_word("FS", ma.reg_fs, mb.reg_fs, at);
    v2_twin_same("the shadow VGA", a.video.vga, b.video.vga, sizeof a.video.vga, at);
    v2_twin_same("the background VGA", a.video.bg, b.video.bg, sizeof a.video.bg, at);
    v2_twin_same("the DAC", a.video.dac, b.video.dac, sizeof a.video.dac, at);
    v2_twin_same_word("the CRTC start", (long)a.video.crtc, (long)b.video.crtc, at);
    v2_twin_same("the HUD band", a.frame.hud_buf, b.frame.hud_buf, sizeof a.frame.hud_buf, at);
    v2_twin_same("the pages' tile words", (const uint8_t*)a.pages.tile, (const uint8_t*)b.pages.tile, sizeof a.pages.tile, at);
    v2_twin_same("the pages' erase epochs", (const uint8_t*)a.pages.cell_epoch, (const uint8_t*)b.pages.cell_epoch, sizeof a.pages.cell_epoch, at);
    v2_twin_same_word("the erase epoch", (long)a.pages.epoch, (long)b.pages.epoch, at);
    for (int i = 0; i < 3; i++) v2_twin_same_word("a page's records", a.pages.list[i].n, b.pages.list[i].n, at);
    v2_twin_same("the text items", (const uint8_t*)a.text_items, (const uint8_t*)b.text_items, sizeof a.text_items, at);
    v2_twin_same_word("the parallax layer", a.parallax.on, b.parallax.on, at);
    v2_twin_same("the timbre cache", a.sound.cache, b.sound.cache, sizeof a.sound.cache, at);
    v2_twin_same_word("the sound driver's boot", a.sound.booted, b.sound.booted, at);
    v2_twin_same_word("the music's handle", a.sound.id_music, b.sound.id_music, at);
    v2_twin_same_word("the co-op assignments' level", a.coop.sync_level, b.coop.sync_level, at);
    for (int k = 0; k < V2_COOP_MAX; k++) {
        const V2CoopPlayer& p = a.coop.p[k]; const V2CoopPlayer& q = b.coop.p[k];
        v2_twin_same_word("a player's keys", p.keys, q.keys, at);
        v2_twin_same_word("a player's key edges", p.edges, q.edges, at);
        v2_twin_same_word("a player's previous keys", p.prev, q.prev, at);
        v2_twin_same_word("a player's viking", p.active, q.active, at);
        v2_twin_same_word("a player's camera X", p.cam_x, q.cam_x, at);
        v2_twin_same_word("a player's camera Y", p.cam_y, q.cam_y, at);
        v2_twin_same_word("a player's camera", (p.cam_valid ? 1 : 0) | (p.cam_scanned ? 2 : 0), (q.cam_valid ? 1 : 0) | (q.cam_scanned ? 2 : 0), at);
        v2_twin_same_word("a player's tracker column", p.cam_col2, q.cam_col2, at);
        v2_twin_same_word("a player's tracker row", p.cam_row2, q.cam_row2, at);
        v2_twin_same_word("a player's blink", ((long)p.blink_prev << 16) | p.blink_cnt, ((long)q.blink_prev << 16) | q.blink_cnt, at);
    }
}
// one game frame of the twin: the twelve phases in the original's order, the passes of this thread rendering the
// twin's state for their length (v2_render_funcs.h v2_tls_state)
void v2_twin_frame(uint16_t ds) {
    V2Twin& t = *g_twin;
    v2_tls_state = &t.g;
    v2_phase_frame_begin(t.g, ds); v2_phase_pre_vm(t.g, ds); v2_phase_vm(t.g, ds); v2_phase_post_vm(t.g, ds);
    v2_phase_render1(t.g, ds); v2_phase_post_flip1(t.g, ds); v2_phase_render2(t.g, ds); v2_phase_post_flip2(t.g, ds);
    v2_phase_render3(t.g, ds); v2_phase_audio_tick(t.g, ds); v2_phase_post_flip3(t.g, ds); v2_phase_frame_end(t.g, ds);
    v2_tls_state = nullptr;
    t.frames++;
    // debug: V2_TWIN_POKE=<n> — after the twin's n-th frame one bit of its DS is turned (the camera's X, ds:0044h):
    // the comparison below must end the run (tests/twin_check.sh: the check that the comparison is alive)
    { static const int poke = dbg::num_if_set("V2_TWIN_POKE", -1);
      if (poke >= 0 && t.frames == poke) t.g.byte(0x0044, (uint8_t)(t.g.byte(0x0044) ^ 1)); }
    v2_twin_compare("the frame's end");
    if (t.frames == 1 || (t.frames & 0xFF) == 0)
        v2_log_out(Log::Game, "V2-TWIN: %ld frames, the twin stands where the game stands (game frame %d)\n", t.frames, g_engine.game_frame);
}
}  // namespace
// Before the game's entry: the twin is made and the tape laid, so that the game's first questions are heard.
void v2_twin_arm(void) {
    static const bool on = dbg::is_one("V2_TWIN");
    if (!on || g_twin) return;
    if (dbg::var("V2_LOAD_STATE")) { v2_log_out(Log::Game, "V2-TWIN: not armed — a state image is loaded at the start (V2_LOAD_STATE)\n"); return; }
    v2_nopl_force_frame_ticks();             // both drivers tick by their engines' frame counters
    g_twin = new V2Twin();
    g_twin->eng.tape = &g_twin->tape;
    g_engine.tape = &g_twin->tape;
    v2_log_out(Log::Game, "V2-TWIN: armed — a second engine follows the game's\n");
}
// After the game's entry (the startup, the first level's load): the twin's, and the first comparison.
void v2_twin_entry(uint16_t ds_val) {
    if (!g_twin) return;
    v2_tls_state = &g_twin->g;
    v2_game_entry(g_twin->g, ds_val);
    v2_tls_state = nullptr;
    v2_twin_compare("the entry");
    v2_log_out(Log::Game, "V2-TWIN: the entry — the twin stands where the game stands\n");
}

static void v2_game_thread_func() {
    static const int seq[12] = { V2_PHASE_FRAME_BEGIN, V2_PHASE_PRE_VM, V2_PHASE_VM, V2_PHASE_POST_VM,
                                 V2_PHASE_RENDER1, V2_PHASE_POST_FLIP1, V2_PHASE_RENDER2, V2_PHASE_POST_FLIP2,
                                 V2_PHASE_RENDER3, V2_PHASE_AUDIO_TICK, V2_PHASE_POST_FLIP3, V2_PHASE_FRAME_END };
    const uint16_t ds = 0;
    uint32_t frame_target_ms = SDL_GetTicks();
    const uint32_t FRAME_PERIOD_MS = V2_FRAME_BUDGET_MS;   // v2_timing.h
    // FPS instrumentation (formerly in v2_main.cpp): the work time per frame, the slow-frame
    // warning, the 2 s window stats — FPS-PHASE / FPS-SLOW / FPS-STATS lines
    uint32_t fps_window_start_ms = SDL_GetTicks();
    int fps_frames_in_window = 0; uint32_t fps_work_total_us = 0; int fps_slow_frames = 0;
    // V2_NOVSYNC=1 (diagnostics): no real-time pacing, a replay runs at CPU speed
    static const bool novsync = dbg::is_one("V2_NOVSYNC");
    while (!need_quit) {
        v2_frame_delay_sleep(novsync != 0);   // FRAME DELAY: the frame's start close to render1's vsync
        const uint32_t frame_start_ms = SDL_GetTicks();
        uint32_t phase_ms[12] = {0};
        for (int i = 0; i < 12; i++) {
            const uint32_t t = SDL_GetTicks();
            v2_dbg_signal_phase_calls++;
            v2_run_phase(g_game, seq[i], ds);
            v2_dbg_phase_complete++;
            phase_ms[i] = SDL_GetTicks() - t;
            if (seq[i] == V2_PHASE_RENDER1) v2_frame_delay_note_render1();
        }
        if (g_twin) v2_twin_frame(ds);        // V2_TWIN: the second engine's frame, and the comparison
        if (SDL_GetTicks() - frame_start_ms > 30)
            v2_log(Log::Loop, "FPS-PHASE: FB=%u PV=%u VM=%u PoV=%u R1=%u PF1=%u R2=%u PF2=%u R3=%u AT=%u PF3=%u FE=%u total=%u\n",
                    phase_ms[0], phase_ms[1], phase_ms[2], phase_ms[3], phase_ms[4], phase_ms[5],
                    phase_ms[6], phase_ms[7], phase_ms[8], phase_ms[9], phase_ms[10], phase_ms[11],
                    SDL_GetTicks() - frame_start_ms);
        const uint32_t work_end_ms = SDL_GetTicks();
        const uint32_t work_ms = work_end_ms - frame_start_ms;
        fps_work_total_us += work_ms * 1000;
        fps_frames_in_window++;
        if (work_ms > FRAME_PERIOD_MS) {
            fps_slow_frames++;
            v2_log(Log::Loop, "FPS-SLOW: frame_iter=%d work=%ums > budget=%ums\n", g_engine.game_frame, work_ms, FRAME_PERIOD_MS);
        }
        if (work_end_ms - fps_window_start_ms >= 2000) {
            const float avg_work_ms = (float)fps_work_total_us / (float)fps_frames_in_window / 1000.0f;
            const float effective_fps = 1000.0f * fps_frames_in_window / (float)(work_end_ms - fps_window_start_ms);
            v2_log(Log::Loop, "FPS-STATS: window=%ums frames=%d avg_work=%.1fms slow=%d effective_fps=%.1f (target=%.1f)\n",
                    work_end_ms - fps_window_start_ms, fps_frames_in_window, avg_work_ms, fps_slow_frames, effective_fps, 1000.0f / FRAME_PERIOD_MS);
            fps_window_start_ms = work_end_ms; fps_frames_in_window = 0; fps_work_total_us = 0; fps_slow_frames = 0;
        }
#ifdef HEADLESS
        // V2_ONLY+HEADLESS: --max-frames from the loop too (the barrier hook never runs standalone)
        headless_check_exit();
#endif
        // (V2_NOVSYNC: read once above the loop)
        frame_target_ms += FRAME_PERIOD_MS;
        const uint32_t now = SDL_GetTicks();
        if (!novsync && (int32_t)(frame_target_ms - now) > 0) SDL_Delay(frame_target_ms - now);
        else if ((int32_t)(frame_target_ms - now) <= 0) frame_target_ms = now;   // fell behind: no catch-up burst
    }
    v2_game_thread_done.store(true, std::memory_order_release);
}
#endif

// The detector's look at the game thread's words. It reads them as they stand, from its own thread and with no
// lock: it speaks when that thread has not answered for seconds, and there is nothing it could wait for. The words
// are the image's bytes (the carrier writes through to them) or, of a state without an image, the fields'
// (V2StateView::peek) — read here past the thread sanitizer.
#if defined(__clang__) || defined(__GNUC__)
__attribute__((no_sanitize("thread")))
#endif
static uint16_t v2_hang_peek16(const GameState& g, uint16_t off) {
    return (uint16_t)(g.peek(off) | (g.peek((uint16_t)(off + 1)) << 8));
}
// Hang detector — runs on separate thread, checks every 500ms.
// If v2 thread hasn't progressed for >2 sec while in a phase OR 5 sec while
// idle (orig hung), prints diagnostic info.
static void v2_hang_detector_func() {
    static const char* phase_names[] = {
        "FRAME_BEGIN", "PRE_VM", "VM", "POST_VM",
        "RENDER1", "POST_FLIP1", "RENDER2", "POST_FLIP2",
        "RENDER3", "POST_FLIP3", "FRAME_END"
    };
    uint64_t last_warn_ms = 0;
    int64_t last_signal_count = 0;
    int64_t last_complete_count = 0;
    while (!v2_hang_detector_quit.load(std::memory_order_acquire)) {
        SDL_Delay(500);
        uint64_t now = SDL_GetTicks();
        int phase = v2_current_phase.load(std::memory_order_relaxed);
        uint64_t last_prog = v2_last_progress_ms.load(std::memory_order_relaxed);
        uint64_t elapsed = (now > last_prog) ? (now - last_prog) : 0;
        int64_t sig = v2_dbg_signal_phase_calls.load();
        int64_t cmp = v2_dbg_phase_complete.load();
        bool in_phase = (phase >= 0);
        bool sig_advancing = (sig != last_signal_count);
        bool cmp_advancing = (cmp != last_complete_count);
        last_signal_count = sig;
        last_complete_count = cmp;
        // Threshold: 2 sec if v2 stuck in phase, 5 sec if everyone idle (orig stuck)
        uint64_t threshold = in_phase ? 2000 : 5000;
        if (elapsed > threshold && (now - last_warn_ms) > 5000) {
            last_warn_ms = now;
            const char* phase_name = (phase >= 0 && phase <= 10) ? phase_names[phase] : "IDLE";
            uint16_t shadow_25AD = v2_hang_peek16(g_game, DS_LEVEL);
            uint16_t shadow_25BA = v2_hang_peek16(g_game, DS_ACTIVE_VK_SEL) & 0xFF;
            uint16_t shadow_A39C = v2_hang_peek16(g_game, DS_VSYNC_COUNT);
            uint16_t shadow_218F = v2_hang_peek16(g_game, DS_CMD_WRITE);
            uint16_t shadow_2B64 = v2_hang_peek16(g_game, DS_CMD_READ);
            uint16_t shadow_445  = v2_hang_peek16(g_game, DS_QUIT_BLINK);
            v2_log(Log::Loop,
                "V2-HANG-DETECT[%lums elapsed]: phase=%s sig=%lld cmp=%lld sig_adv=%d cmp_adv=%d "
                "shadow lvl=%04X mode=%02X DS_VSYNC_COUNT(vsync)=%04X DS_CMD_WRITE(cmd_buf_wr)=%04X "
                "DS_CMD_READ(cmd_buf_rd)=%04X 0x445(28925)=%04X\n",
                (unsigned long)elapsed, phase_name, (long long)sig, (long long)cmp,
                (int)sig_advancing, (int)cmp_advancing,
                shadow_25AD, shadow_25BA, shadow_A39C, shadow_218F, shadow_2B64, shadow_445);
            fflush(stderr);
        }
    }
}

// BLOCKING-DIAGNOSTIC counters. Public so other code (sub_1797b, sub_10130) can bump.
std::atomic<int64_t> v2_dbg_render_callback_calls{0};
std::atomic<int64_t> v2_dbg_word3287c_dec_calls{0};
std::atomic<int64_t> v2_dbg_sub10130_spins{0};
std::atomic<int64_t> v2_dbg_sub10130_exits{0};
std::atomic<int64_t> v2_dbg_signal_phase_calls{0};
std::atomic<int64_t> v2_dbg_phase_complete{0};

void v2_signal_phase(V2Phase phase, uint16_t ds_val) {
    if (!v2_m2c_base || !myDrawInfo_v2) return;
    v2_dbg_signal_phase_calls++;
    // Forensics (V2_PHASE_LOG=1): exact signal order with the frame
    // counter — resolves which world-phase interleaving produced a split.
    {
        static const bool _pl = dbg::is_set("V2_PHASE_LOG");
        if (_pl) {
            // the engine's game_frame: engine/engine.h
            v2_log(Log::Loop, "PHASE[f%d]: %d\n", g_engine.game_frame, (int)phase);
        }
    }
    {
        std::unique_lock<std::mutex> lock(v2_barrier_mutex);
        v2_barrier_ds = ds_val;
        v2_pending_phase = (int)phase;
        v2_phase_complete = false;
        v2_cv_start.notify_one();
        v2_cv_done.wait(lock, []{ return v2_phase_complete; });
    }
    v2_dbg_phase_complete++;
    // Blocking diagnostic: every 60 FRAME_END signals print all counters.
    // If render_callback_calls or word3287c_dec stops growing → render thread blocked.
    // If signal_phase_calls > phase_complete by a lot → v2 thread blocked.
    // If sub10130_spins grows but exits doesn't → word_3287c not being DEC'd → render thread issue.
    static int fe_count = 0;
    static const bool diag_en = dbg::is_set("V2_BLOCK_DIAG");
    if (diag_en && phase == V2_PHASE_FRAME_END && ++fe_count % 60 == 0) {
        v2_log(Log::Loop,
          "V2-BLOCK-DIAG[%d frame_ends]: render_callback=%lld word3287c_dec=%lld "
          "sub10130: spins=%lld exits=%lld | signal_phase=%lld phase_complete=%lld\n",
          fe_count,
          (long long)v2_dbg_render_callback_calls.load(),
          (long long)v2_dbg_word3287c_dec_calls.load(),
          (long long)v2_dbg_sub10130_spins.load(),
          (long long)v2_dbg_sub10130_exits.load(),
          (long long)v2_dbg_signal_phase_calls.load(),
          (long long)v2_dbg_phase_complete.load());
    }
}

void v2_game_thread_start() {
    v2_game_thread = std::thread(v2_game_thread_func);
    v2_hang_detector_thread = std::thread(v2_hang_detector_func);
    // atexit detach: иначе при exit() из самого v2_game_thread (например
    // exit(1) в trace_compare на divergence) static destructor видит
    // joinable thread → std::terminate. Detach снимает joinable bit.
    static bool atexit_registered = false;
    if (!atexit_registered) {
        atexit_registered = true;
        std::atexit([]() {
            v2_hang_detector_quit.store(true, std::memory_order_release);
            if (v2_game_thread.joinable()) v2_game_thread.detach();
            if (v2_hang_detector_thread.joinable()) v2_hang_detector_thread.detach();
        });
    }
}

void v2_game_thread_stop() {
#ifdef V2_ONLY
    // the frame loop leaves on need_quit at its next frame boundary, or the game thread exits
    // the process itself from inside a wait (v2_nopl_pump's choke → v2_only_clean_exit): give
    // it a moment, then let it go
    need_quit = true;
    for (int i = 0; i < 200 && !v2_game_thread_done.load(std::memory_order_acquire); i++) SDL_Delay(10);
    if (v2_game_thread_done.load(std::memory_order_acquire)) { if (v2_game_thread.joinable()) v2_game_thread.join(); }
    else if (v2_game_thread.joinable()) v2_game_thread.detach();
#else
    {
        std::lock_guard<std::mutex> lock(v2_barrier_mutex);
        v2_pending_phase = -2;
        v2_cv_start.notify_one();
    }
    if (v2_game_thread.joinable()) v2_game_thread.join();
#endif
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/loop.inc"
#endif
