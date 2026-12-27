// loop.h — what loop.cpp gives the other files: the frame loop: its phases, the blocking loops (viking switch, pause,
// the prompts), the game thread.
#pragma once
#include <cstdint>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include "engine/engine.h"  // the game-frame counter (v2_frame_step)
#include "v2_gamestate.h"   // GameState

// V2 game loop — runs in separate thread, synchronized with original via barriers.
// Each phase runs in parallel with the original's corresponding phase.
// seg000 calls v2_signal_phase() at each eip to trigger the v2 phase + wait for completion.
enum V2Phase {
    V2_PHASE_FRAME_BEGIN = 0,  // level check + state init (eip 0x001E)
    V2_PHASE_PRE_VM,           // sub_12352..sub_1673c (eip 0x001E..0x0036)
    V2_PHASE_VM,               // sub_14207 (eip 0x0039)
    V2_PHASE_POST_VM,          // sub_1386b..sub_1064b (eip 0x003C..0x004E)
    V2_PHASE_RENDER1,          // render + rotation1 + pageflip1 (eip 0x0051..0x0071)
    V2_PHASE_POST_FLIP1,       // sub_12e16..sub_12d2c (eip 0x0074..0x0083)
    V2_PHASE_RENDER2,          // rotation2 + pageflip2 (eip 0x0086..0x00A6)
    V2_PHASE_POST_FLIP2,       // sub_10753..sub_101be (eip 0x00A9..0x00B8)
    V2_PHASE_RENDER3,          // rotation3 + pageflip3 (eip 0x00BB..0x00D8)
    V2_PHASE_AUDIO_TICK,       // word_30C14=0 + sub_108c8 (eip 0x00DB..0x00E1) —
                               // №59: signaled BEFORE sub_1086f so the 108c8
                               // mirror runs in orig order (it used to ride
                               // POST_FLIP3, i.e. after the 1086f flip+vsync)
    V2_PHASE_POST_FLIP3,       // sub_10350 + sub_1086f epilogue (eip 0x00E4..0x00E7)
    V2_PHASE_FRAME_END,        // verify + cleanup

    // === Blocking phases (signaled around orig blocking loops) ===
    // Each maps 1:1 to specific v2 mirror function. orig signals BEFORE entering
    // its blocking loop, v2 dispatcher invokes corresponding mirror which has
    // the FULL blocking loop logic. Both threads spin reading input in parallel,
    // both exit when input matches. The engine's frame.render_buf shows v2's render (with palette
    // anim, dialog text, etc). In V2_ONLY same mirror functions called inline.
    V2_PHASE_VIKING_SWITCH_LOOP,  // sub_10138 loc_10169 — viking switch screen
    V2_PHASE_PAUSE_ENTRY,         // sub_11ba5 BEFORE loc_11c1f (eip 0x1bbd..0x1c1c) —
                                  // sets word_28925=0x11, word_28927=1 (mode=carrying),
                                  // sprite mode 2, cursor pos, sub_11f47 proximity.
                                  // Without it, v2 starts pause loop in mode 0 while
                                  // orig is in mode 1 → diverging item handler paths.
    V2_PHASE_PAUSE_LOOP,          // sub_11ba5 loc_11c1f — TAB pause
    V2_PHASE_TRANSITION_TEXT,     // sub_104A1 loc_104C3 — quit-prompt iter body
    V2_PHASE_PRE_SUB_1086F,       // BEFORE orig sub_1086f at eip 0xE7 — v2 mirror
                                  // processes shadow cmd buffer first so orig's
                                  // m2c v2_draw_ui inside sub_1086f reads fresh
                                  // shadow glyph buffer (dialog text).
    V2_PHASE_PW_ENTRY,            // orig signals at sub_104A1 entry, behind sub_1047C —
    V2_PHASE_PW_ENTRY_F10,        // or behind sub_103CA: the question whether to give up,
                                  // of Esc and of F10. v2 runs what the callers and the
                                  // head have done, so loop iters start aligned.
    V2_PHASE_PW_EXIT,             // orig signals at sub_104A1 loc_104FF (line 2748)
                                  // AFTER loop exit + post-loop sub_12352 + word_28814
                                  // toggle. v2 runs equivalent shadow cleanup
                                  // (sub_165aa/sub_1DD9C/sub_1C8F1/sub_1E0C7/sub_16775
                                  // pair + sub_12816 glyph clear).
    V2_PHASE_INPUT_UPDATE,        // orig signals from INSIDE sub_12352 (after ax is
                                  // computed and v2_input_snapshot written, before
                                  // word_28896/28898/2889A get set). v2 handler runs
                                  // v2_read_input_12352_iter ONCE per orig sub_12352 call,
                                  // so shadow input state tracks orig 1:1 across all
                                  // call sites (main loop + sub_1086f recursion +
                                  // VIKING_SWITCH/TRANSITION_TEXT/PAUSE_LOOP iters).
                                  // Without this signal, orig calls sub_12352 multiple
                                  // times per frame (sub_1086f recursion etc.) but v2
                                  // only mirrors at PRE_VM → shadow_28896/2889A lag,
                                  // PSNAP-DIVERGE at 0x03B6/0x03B8/0x03BA.
    V2_PHASE_QUIT,                // orig signals at loc_10E35, the way out to DOS: nothing is
                                  // run, the two worlds are compared as they are left
    V2_PHASE_COUNT
};
void v2_signal_phase(V2Phase phase, uint16_t ds_val);  // signal v2 thread + wait
void v2_game_thread_start();   // launch v2 thread (called once at startup)
void v2_game_thread_stop();    // stop v2 thread
// The twin of the game build (V2_TWIN=1, engine/loop.cpp): armed before the game's entry, entered after it.
void v2_twin_arm(void);
void v2_twin_entry(uint16_t ds_val);
void v2_game_entry(GameState& g, uint16_t ds_val);   // the mirror's entry: the one-time init chain and the first level's load (the original's 0000h..001Dh)

// The render thread's tick counter — bumped by render.cpp's render thread after each (orig + v2) render_callback pair;
// v2_phase_post_vm waits for one tick so the palette flag is cleared before the trace compare.
extern std::atomic<uint64_t> v2_render_tick;
extern std::condition_variable v2_render_tick_cv;
extern std::mutex v2_render_tick_mutex;

// (The game-frame counter — bumped at the FRAME_BEGIN barrier and once per iteration of a blocking loop, the
// replays' frame coordinate — is the engine's game_frame, and its pair for the diagnostics, bumped at the post-VM
// phase's entry, the engine's post_vm_iter: engine/engine.h.)
// The game's frame number for the other threads — the presenter, the window's event loop: the engine's game_frame
// is the game thread's own word, and every step of it is stored here as well (v2_frame_step; the co-op image's
// restore).
extern std::atomic<int> v2_frame_seen;
inline int v2_frame_now() { return v2_frame_seen.load(std::memory_order_relaxed); }
inline void v2_frame_step(Engine& eng) {
    ++eng.game_frame;
    if (eng.front) v2_frame_seen.store(eng.game_frame, std::memory_order_relaxed);   // the other threads follow the game the process shows
}
// (The deterministic render-frame index — one per game frame, not inflated by the blocking loops — is the engine's
// render_frame, engine/engine.h.)

// The world generation (the engine's world_gen, engine/engine.h): bumped on the game thread wherever the world is rebuilt
// wholesale — the level load (the sub_11080 mirror, right after the fade-out of the old world:
// a transition, a death restart of the same level number, the password / debug / START_LEVEL
// jumps), a state image (debug LOAD, the lockstep's images), a rewind step — and carried by
// every snapshot. The presenter's history across flips holds within one generation only: two
// flips of different generations are no sub-frame pair, a frame's camera end is no predecessor
// of a frame of another generation, the presentation camera and the object motion history
// start over. (2026-10-07: the level load runs inside PRE_VM and the loop returns to the VM of
// the same frame, so the new level's first sub-frames carried the frame counter of the old
// screen's last frame + 1 — the exact logical camera was the line from the old camera to the
// new one, and the picture jumped and slid back at every level start.)

// The engine's side of MOTION EXACT (compose.h): 1..3 inside render1..3, else 0 (the game thread, at the flip).
int v2_flip_subframe(void);

// The hang detector's blocking diagnostics, bumped by the original's sub_1797b and sub_10130 and by the render thread.
extern std::atomic<int64_t> v2_dbg_render_callback_calls;
extern std::atomic<int64_t> v2_dbg_word3287c_dec_calls;
extern std::atomic<int64_t> v2_dbg_sub10130_spins;
extern std::atomic<int64_t> v2_dbg_sub10130_exits;

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
void v2_vsync_wait_10130(GameState& g);   // sub_10130: VGA vsync wait.
void v2_phase_post_flip1(GameState& g, uint16_t ds_val);   // the frame behind its first flip, 0074h..0083h (tests/unit/test_engine.cpp)
// What the frame's flags, ds:334h, ask for. sub_10138 answers them at the top of a frame (002Ah) and behind every command
// of a dialogue (sub_1086F): nothing; the wait for a button (loc_10169); the load of the level ds:25C9h (loc_10151).
enum class V2FrameAsks { Nothing, Wait, Load };
V2FrameAsks v2_frame_flags_10138(GameState& g);
void v2_viking_wait_10169(GameState& g);
void v2_run_transition_chain(GameState& g);
void v2_game_loop_post_vm(GameState& g);
void v2_game_loop_post_render(GameState& g, bool include_anim_queue = true);
bool v2_run_viking_switch_loop(GameState& g);
void v2_transition_kick_102ad(GameState& g);
void v2_pw_blink_10555(GameState& g);
