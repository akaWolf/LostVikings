// watch.h — what the engine tells whoever watches it run.
//
// The engine's phases say where they are, and that is all they know of it. Who listens:
//   - test mode's verification layer (verify/watch.cpp): the compares with the original's side at that point, the
//     judge's counters and the fault injection of the judge's own test. The game is built without that listener: a
//     point it alone listens at (V2_WATCH below) is an empty inline function there, and what the point does in test
//     mode is no part of the game's code;
//   - in every build, the game too: the mirror's own invariants (debug/watch.cpp).
//
// A point is named after the place in the engine that reports, never after what a listener does there — and never
// with an original address at the end of the name: such names are the replicas' (tests/call_order_audit.py pairs
// them with the original's calls).
#pragma once
#include <cstdint>

struct GameState;   // the game's state (v2_gamestate.h): a point that reports on it hands it to its listeners

#ifndef V2_ONLY
#define V2_WATCH(decl) decl;
#define V2_WATCH_R(type, decl) type decl;
#else
#define V2_WATCH(decl) inline decl {}
#define V2_WATCH_R(type, decl) inline type decl { return {}; }
#endif

// The steps of the frame's post-VM chain (v2_game_loop_post_vm; seg000 eips 0x3C..0x48), in the original's order.
enum V2MainStep {
    V2_MAIN_AFTER_1386B,    // sub_1386b: positions backed up, velocity applied
    V2_MAIN_AFTER_1625D,    // sub_1625d: ground detection, Y snap
    V2_MAIN_AFTER_15546,    // sub_15546: collision fields cleared, the collision VM run
    V2_MAIN_AFTER_13916,    // sub_13916: collisions resolved
    V2_MAIN_AFTER_1064B,    // sub_1064b: the camera followed
};
V2_WATCH(void v2_watch_main_step(GameState& g, V2MainStep step))

// The level transition of the frame's head (v2_game_loop_pre_vm, sub_10138's bit-1 path): around the VM pass over
// the old level and the load of the new one (sub_14207, then JMP sub_11080).
enum V2TransitionPoint { V2_TRANSITION_BEFORE_VM, V2_TRANSITION_AFTER_VM, V2_TRANSITION_AFTER_11080 };
V2_WATCH(void v2_watch_transition(GameState& g, V2TransitionPoint at))

// A phase of the frame at its entry (v2_phase_*, each called at the original's matching eip; the frame's end — once
// the frame is closed), and a frame phase done (v2_run_phase; frame_end: it was the frame's last).
enum V2PhaseAt {
    V2_AT_PRE_VM, V2_AT_VM, V2_AT_POST_VM, V2_AT_RENDER1, V2_AT_POST_FLIP1, V2_AT_RENDER2, V2_AT_POST_FLIP2,
    V2_AT_RENDER3, V2_AT_FRAME_END,
};
V2_WATCH(void v2_watch_phase_entry(V2PhaseAt at))
V2_WATCH(void v2_watch_phase_done(const char* phase_name, bool frame_end))

// The way out to DOS (V2_PHASE_QUIT): the original stands at loc_10E35, the mirror has run what led there.
V2_WATCH(void v2_watch_quit(void))

// The end of v2_phase_pre_vm, when both sides have run their pre-VM functions.
V2_WATCH(void v2_watch_pre_vm_end(void))

// The VM phase (v2_phase_vm): before its pass over the objects and after it.
V2_WATCH(void v2_watch_vm_begin(void))
V2_WATCH(void v2_watch_vm_end(void))

// The world-script VM (engine/vm_core.cpp v2_vm_execute_object; the generated executors' G_PRE / G_POST,
// engine/vm_gen.h). An object's pass is entered — the object has code, nothing of it has run; it begins: ds:42h
// names the object, its animation update is still ahead. And one
// instruction: before it runs, and after — what a listener took before it travels to the end in V2WatchStep (the
// engine carries the token, the listener keeps no state of its own between the two ends).
struct V2WatchStep { uint32_t ds_hash = 0, obj_hash = 0; };
V2_WATCH(void v2_watch_vm_object_entry(GameState& g, uint16_t obj))
V2_WATCH(void v2_watch_vm_object_begin(GameState& g, uint16_t obj, int slot))
V2_WATCH_R(V2WatchStep, v2_watch_vm_step_begin(GameState& g, uint16_t obj))
V2_WATCH(void v2_watch_vm_step_end(const V2WatchStep& before, GameState& g, uint16_t obj, int slot, uint8_t opcode,
                                   uint16_t pc_before, uint16_t pc_after, uint16_t acc_before, uint16_t acc_after,
                                   uint16_t es))

// The collision VM (engine/vm_collision.cpp v2_run_collision_vm): one instruction — before it runs, and after;
// what a listener took before it travels to the end in V2WatchCollStep.
struct V2WatchCollStep { uint16_t pre[8] = {}; };
V2_WATCH_R(V2WatchCollStep, v2_watch_coll_step_begin(GameState& g))
V2_WATCH(void v2_watch_coll_step_end(const V2WatchCollStep& before, GameState& g, uint16_t obj, uint8_t opcode,
                                     uint16_t pc_before, uint16_t pc_after))

// The frame state is reset (engine/vm_core.cpp v2_vm_frame_update: at every frame's begin, and in the init path's
// full frame).
V2_WATCH(void v2_watch_vm_frame_update(void))

// The post-VM phase (v2_phase_post_vm): at its entry, before the post-VM chain (v2_game_loop_post_vm) and after it.
enum V2PostVmPoint { V2_POST_VM_ENTRY, V2_POST_VM_BEFORE_CHAIN, V2_POST_VM_AFTER_CHAIN };
V2_WATCH(void v2_watch_post_vm(V2PostVmPoint at, uint16_t ds_val))

// The ends of three phases: v2_phase_post_flip1 (after sub_10130's vsync wait), v2_phase_render3 (after the third
// page flip) and v2_phase_post_flip3.
V2_WATCH(void v2_watch_post_flip1_end(void))
V2_WATCH(void v2_watch_render3_end(void))
V2_WATCH(void v2_watch_post_flip3_end(void))

// The first frame of a freshly loaded level (v2_level_init_render_115d2, the mirror of sub_115d2): after its VM pass,
// after the post-VM chain with sub_12fc6, and after each of its five page flips.
enum V2LevelInitPoint {
    V2_LEVEL_INIT_AFTER_VM, V2_LEVEL_INIT_AFTER_POST_VM, V2_LEVEL_INIT_AFTER_PF1, V2_LEVEL_INIT_AFTER_PF2,
    V2_LEVEL_INIT_AFTER_PF3, V2_LEVEL_INIT_AFTER_PF4, V2_LEVEL_INIT_AFTER_PF5,
};
V2_WATCH(void v2_watch_level_init_render(V2LevelInitPoint at))

// The level load (v2_load_level_11080, the mirror of sub_11080): at its entry, after sub_173c7 set the scroll
// tracking up, and after the first frame (sub_115d2).
V2_WATCH(void v2_watch_level_load_entry(void))
V2_WATCH(void v2_watch_level_load_scroll_ready(GameState& g, uint16_t new_level))
V2_WATCH(void v2_watch_level_load_first_frame(GameState& g))

// The strip bytes a sprite's type handler is about to paint from (engine/video.cpp v2_sprite_strips): the n bytes
// from seg:start, as gathered for the sub-sprite slot.
V2_WATCH(void v2_watch_sprite_strips(int16_t slot, uint16_t seg, uint16_t start, uint32_t n, const uint8_t* strips))

// An effect starts (engine/sound.cpp, the mirror of sub_177bb — past its mute gate and the check of the sound data):
// the sequence number and the object ds:42h names.
V2_WATCH(void v2_watch_sfx_start(uint16_t seq, uint16_t obj))

// An action bit of the keyboard word 0x86DE (word_30bbe) set or cleared on the shadow DS (v2_shadow_input_or /
// v2_shadow_input_and_not: the mirror of the original's INT 9 write, called from render.cpp's event handling).
V2_WATCH(void v2_watch_input_bit(uint16_t bit, bool press))

// ---------------------------------------------------------------------------------------------------------------------
// What every build has a listener for (debug/watch.cpp): the mirror's own invariants and the debug probes. Where test
// mode's verification listens at the same point, it is called first.
// ---------------------------------------------------------------------------------------------------------------------

// The frame's begin (v2_phase_frame_begin; the original's thread is parked on the FRAME_BEGIN signal): at its entry,
// once the frame is counted (the engine's game_frame is this frame's), before and after the sequencer's pump, and after
// the special keys' snapshot.
enum V2FrameBeginPoint {
    V2_FRAME_BEGIN_ENTRY, V2_FRAME_BEGIN_COUNTED, V2_FRAME_BEGIN_BEFORE_PUMP, V2_FRAME_BEGIN_AFTER_PUMP,
    V2_FRAME_BEGIN_KEYS_TAKEN,
};
void v2_watch_frame_begin(V2FrameBeginPoint at);

// The end of a frame (v2_phase_frame_end, its work done), and a level loaded (the end of v2_load_level_11080).
void v2_watch_frame_end(GameState& g);
void v2_watch_level_loaded(GameState& g);

// The VM stores a word into the shadow DS (V2VM::ds_write, engine/vm_gen.h). Reported only while a listener is
// armed: the write path tests the flag inline and pays nothing else.
extern bool v2_watch_ds_write_armed;
void v2_watch_ds_write(uint16_t obj, uint16_t pc, uint16_t addr, uint16_t val, const GameState& g);

// The run is about to end through _exit, which passes the atexit handlers by (the headless builds: the clean end at
// the frame budget, and the exit a divergence dump ends with): the time of the final reports. Every build has a
// listener (debug/watch.cpp).
void v2_watch_final_reports(void);
