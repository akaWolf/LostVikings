// loop.h — what loop.cpp gives the other files: the frame loop: its phases, the blocking loops (viking switch, pause,
// the prompts), the game thread.
#pragma once
#include <cstdint>
#include <atomic>
#include "engine/engine.h"  // the game-frame counter (v2_frame_step)
#include "v2_gamestate.h"   // GameState

// A game frame: twelve phases, in the original's order. The game thread turns them (v2_game_thread_func) — in the game and in
// test mode alike: there the original's translation runs the same frame on its own memory, and the two meet at places
// inside the phases (engine/watch.h, V2Place).
enum V2Phase {
    V2_PHASE_FRAME_BEGIN = 0,  // the frame is counted, the port's clock steps (eip 0x001E)
    V2_PHASE_PRE_VM,           // sub_12352..sub_1673c (eip 0x001E..0x0036)
    V2_PHASE_VM,               // sub_14207 (eip 0x0039)
    V2_PHASE_POST_VM,          // sub_1386b..sub_1064b (eip 0x003C..0x004E)
    V2_PHASE_RENDER1,          // render + rotation1 + pageflip1 (eip 0x0051..0x0071)
    V2_PHASE_POST_FLIP1,       // sub_12e16..sub_12d2c (eip 0x0074..0x0083)
    V2_PHASE_RENDER2,          // rotation2 + pageflip2 (eip 0x0086..0x00A6)
    V2_PHASE_POST_FLIP2,       // sub_10753..sub_101be (eip 0x00A9..0x00B8)
    V2_PHASE_RENDER3,          // rotation3 + pageflip3 (eip 0x00BB..0x00D8)
    V2_PHASE_AUDIO_TICK,       // word_30C14=0 + sub_108c8 (eip 0x00DB..0x00E1) — №59: before sub_1086f, the
                               // original's order (the 108c8 mirror used to ride POST_FLIP3, i.e. after the
                               // 1086f flip+vsync)
    V2_PHASE_POST_FLIP3,       // sub_10350 + sub_1086f (eip 0x00E4..0x00E7)
    V2_PHASE_FRAME_END,        // the debug keys (eip 0x00EA..0x012D)
    V2_PHASE_COUNT
};
void v2_game_thread_start();   // launch v2 thread (called once at startup)
void v2_game_thread_stop();    // stop v2 thread
// The twin of the game build (V2_TWIN=1, engine/loop.cpp): armed before the game's entry, entered after it.
void v2_twin_arm(void);
void v2_twin_entry(uint16_t ds_val);
void v2_game_entry(GameState& g, uint16_t ds_val);   // the mirror's entry: the one-time init chain and the first level's load (the original's 0000h..001Dh)

// (The game-frame counter — bumped at a frame's top and once per iteration of a blocking loop, the replays' frame
// coordinate — is the engine's game_frame: engine/engine.h.)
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

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
void v2_vsync_wait_10130(GameState& g);   // sub_10130: VGA vsync wait.
void v2_phase_post_flip1(GameState& g, uint16_t ds_val);   // the frame behind its first flip, 0074h..0083h (tests/unit/test_engine.cpp)
// sub_10138: what the frame's flags, ds:334h, ask for is answered — at the top of a frame (002Ah) and behind every command
// of a dialogue (08A0h): nothing; the wait for a button (loc_10169); the load of the level ds:25C9h (loc_10151).
void v2_frame_flags_10138(GameState& g);
void v2_game_loop_post_vm(GameState& g);
void v2_game_loop_post_render(GameState& g, bool include_anim_queue = true);
void v2_transition_kick_102ad(GameState& g);
void v2_pw_blink_10555(GameState& g);
