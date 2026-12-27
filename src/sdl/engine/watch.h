// watch.h — what the engine tells whoever watches it run.
//
// The engine says where it is, and that is all it knows of it. Who listens:
//   - test mode's verification layer (verify/): the meetings with the original's translation and what is compared at
//     them, the traces of the script machines, the fault injection of the judge's own test. The game is built without
//     those listeners: a point they alone listen at (V2_WATCH below) is an empty inline function there, and what the
//     point does in test mode is no part of the game's code;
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

// ---------------------------------------------------------------------------------------------------------------------
// The places the engine passes where the original passes them
// ---------------------------------------------------------------------------------------------------------------------
// Test mode runs the game twice, as the original's translation and as this engine, each on a memory of its own. The two
// meet at these places, in the order they come to them: whoever has brought the engine there, a frame's head or a loop
// that waits for a key, it is the same place in the original's program. Both stand still, the worlds are compared whole,
// both go on (verify/meet.h). The game has no original: there a place is an empty call.
// The offset is the original's: the instruction it is about to run (segment 01A2h).
enum V2Place {
    V2_AT_STARTUP,          // 0015: the one-time start is run (0000..0012), no level is loaded
    // a frame
    V2_AT_FRAME,            // 001E: its top, the one before it closed
    V2_AT_INPUT,            // 237E: sub_12352 has read the input — at every call of it, wherever it is made
    V2_AT_HEAD,             // 0039: its head is run, the objects' scripts are next
    V2_AT_VM_PASS,          // 424B: sub_14207 has run them — a frame's pass, or the ones around a level's load
    V2_AT_VELOCITY,         // 003F (15DB in a level's first frame): behind sub_1386B
    V2_AT_GROUND,           // 0042 (15DE): behind sub_1625D
    V2_AT_COLLISIONS,       // 0045 (15E1): behind sub_15546
    V2_AT_RESOLVED,         // 0048 (15E4): behind sub_13916
    V2_AT_CAMERA,           // 004B (15E7): behind sub_1064B
    V2_AT_RENDER1,          // 0074: the first picture is shown
    V2_AT_POST_FLIP1,       // 0086
    V2_AT_RENDER2,          // 00A9: the second
    V2_AT_POST_FLIP2,       // 00BB
    V2_AT_RENDER3,          // 00DB: the third
    V2_AT_AUDIO,            // 00E4: the music's fade is stepped (sub_108C8)
    // the loops that wait for a key
    V2_AT_COMMAND,          // 0873: a turn of a dialogue's commands (sub_1086F) — the last one finds the queue empty
    V2_AT_WAIT_TURN,        // 016C: a turn of the wait for a button (sub_10138), the input read
    V2_AT_INVENTORY,        // 1C1F: the inventory stands open (sub_11BA5)
    V2_AT_INVENTORY_TURN,   // 1C22: a turn of it, the input read
    V2_AT_QUESTION,         // 04A1: the question whether to give up, its box printed (sub_104A1)
    V2_AT_QUESTION_TURN,    // 04E6: a turn of it, the input read
    V2_AT_QUESTION_GONE,    // 0554: it is answered and gone
    // a level's load (sub_11080)
    V2_AT_LOAD_DARK,        // 1100: the old picture is faded out
    V2_AT_LOAD_CHUNKS,      // 1159: the level's chunks are read (sub_11204)
    V2_AT_LOAD_MAP,         // 1180: the render map is built (sub_173C7)
    V2_AT_LOAD_OBJECTS,     // 1189: the objects in view are made; its first frame is next (sub_115D2)
    V2_AT_LOAD_POSED,       // 15EA: they have run and moved (sub_14207..sub_12FC6)
    V2_AT_LOAD_FLIP1,       // 15ED
    V2_AT_LOAD_FLIP2,       // 160B
    V2_AT_LOAD_FLIP3,       // 1632
    V2_AT_LOAD_FLIP4,       // 165C
    V2_AT_LOAD_FLIP5,       // the end of sub_115D2
    V2_AT_LOAD_LIT,         // 118F: the new picture is faded in
    // the way out to DOS
    V2_AT_QUIT,             // 0E35: loc_10E35
    V2_AT_DOS,              // 0E80: everything is put back, INT 21h/4Ch is next
    V2_AT_FATAL,            // 0DBA: sub_10DBA, the fatal exit
    V2_AT_FATAL_DOS,        // 0E30: its texts are printed, INT 21h/4Ch is next
    V2_PLACES
};
// The engine is at the place.
V2_WATCH(void v2_watch_at(V2Place at))
// The same where the port's clock steps — a frame's top, a turn of a loop that waits: what reaches the game from outside
// between two instructions of the original, the sound driver's timer and the keyboard, comes in the port at these
// places, and in test mode to both worlds at once. The original stands until the step is done.
V2_WATCH(void v2_watch_clock(V2Place at))
V2_WATCH(void v2_watch_clock_done(void))
// The hang detector's question (engine/loop.cpp): does the engine stand at a place and wait for the original?
V2_WATCH_R(bool, v2_watch_waits(void))

// ---------------------------------------------------------------------------------------------------------------------
// The script machines
// ---------------------------------------------------------------------------------------------------------------------
// The world-script VM (engine/vm_core.cpp v2_vm_execute_object; the generated executors' G_PRE / G_POST,
// engine/vm_gen.h): an object's pass begins — ds:42h names the object, its animation update is still ahead —, and an
// instruction has run.
V2_WATCH(void v2_watch_vm_object_begin(GameState& g, uint16_t obj))
V2_WATCH(void v2_watch_vm_step_end(GameState& g, uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after,
                                   uint16_t acc_before, uint16_t acc_after))

// The collision VM (engine/vm_collision.cpp v2_run_collision_vm): an instruction has run.
V2_WATCH(void v2_watch_coll_step_end(GameState& g, uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after))

// ---------------------------------------------------------------------------------------------------------------------
// The picture and the sound
// ---------------------------------------------------------------------------------------------------------------------
// A flip is published (engine/video.cpp v2_page_flip_16775, v2_render_funcs.cpp v2_swap_render_buf): the page of the VGA it
// shows, 176 rows of 320 pixels, and the engine's own composition of the same moment, which is the picture the game presents.
V2_WATCH(void v2_watch_flip(GameState& g, const uint8_t* page, const uint8_t* composed))

// The strip bytes a sprite's type handler is about to paint from (engine/video.cpp v2_sprite_strips): the n bytes
// from seg:start, as gathered for the sub-sprite slot.
V2_WATCH(void v2_watch_sprite_strips(int16_t slot, uint16_t seg, uint16_t start, uint32_t n, const uint8_t* strips))

// An effect starts (engine/sound.cpp, the mirror of sub_177bb — past its mute gate and the check of the sound data):
// the sequence number and the object ds:42h names.
V2_WATCH(void v2_watch_sfx_start(uint16_t seq, uint16_t obj))

// ---------------------------------------------------------------------------------------------------------------------
// What every build has a listener for (debug/watch.cpp): the mirror's own invariants and the debug probes. Where test
// mode's verification listens at the same point, it is called first.
// ---------------------------------------------------------------------------------------------------------------------

// The frame's begin (v2_phase_frame_begin; in test mode the original stands at the frame's top): at its entry,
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
