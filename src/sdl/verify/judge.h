// judge.h — what judge.cpp gives the other files: how much the verification layer compared in a run. Every sensor
// adds what it compared to a counter of its own — a comparison, a traced opcode, a frame of pixels — and the run's end
// prints them as one line, JUDGE-COUNTS. A sensor that a change of the code detached from the game (its call lost,
// its gate never open, its trace empty) shows as a count that dropped: tests/judge_alive.sh holds the counts of a
// canon replay.
#pragma once
#include <cstdint>

enum V2JudgeSensor {
    V2_JS_PSNAP_RECORD,      // the original's DS snapshotted at a phase point (v2_record_orig_phase_snap)
    V2_JS_PSNAP_COMPARE,     // the mirror's DS compared with such a snapshot (v2_compare_phase_snap)
    V2_JS_CALL_PARITY,       // ... and the call counters with it (the M1 channel)
    V2_JS_POSTVM_HASH,       // the DS hash after a step of the post-VM chain (v2_postvm_check_hash)
    V2_JS_PHASE_TRAP,        // the per-phase divergence trap (v2_phase_verify)
    V2_JS_AFTER_INIT,        // all segments after the level init (v2_vm_verify_after_init)
    V2_JS_GAMELOOP,          // the whole DS after the game loop (v2_vm_verify_game_loop)
    V2_JS_SUBSPRITES,        // the sub-sprite tables (v2_vm_verify_subsprites)
    V2_JS_FS,                // the render tilemap (v2_vm_verify_fs)
    V2_JS_COLLISION,         // every object's collision word after sub_15546 (v2_vm_verify_collision)
    V2_JS_TILEMAP,           // the tile map (v2_vm_verify_tilemap)
    V2_JS_SEGMENTS,          // tile graphics, sprite bases, animation data, GS, the chunk buffer (v2_vm_verify_all_segments)
    V2_JS_OBJECTS,           // the mirror's own invariants: object bounds, references, page roles
    V2_JS_FRAME_END,         // the objects' columns, the accumulator, the DS as a whole at the frame's end (v2_frame_end_verify)
    V2_JS_AUDIO_SLOTS,       // the sound slot tables of both sides (v2_verify_audio_slots_symmetry)
    V2_JS_INIT,              // an object's es / pc at its VM entry (v2_vm_verify_init)
    V2_JS_TRACE_MAIN,        // opcodes of the main VM compared trace against trace (v2_vm_trace_compare)
    V2_JS_TRACE_COLL,        // opcodes of the collision VM compared (v2_vm_coll_trace_compare)
    V2_JS_REPLAY_OP,         // the original's opcodes recorded for the trace compare (v2_vm_replay_verify)
    V2_JS_REPLAY_ANIM,       // animation commands replayed on the original's state and compared (v2_vm_replay_anim_cmd)
    V2_JS_RENDER_A2,         // frames of the final page compared pixel by pixel (v2_verify_render_buf)
    V2_JS_PALETTE,           // DAC probes (v2_palette_probe)
    V2_JS_AUDIT_EVENT,       // effect starts logged, both sides (v2_audit_log_sfx)
    V2_JS_AUDIT_FRAME,       // their per-frame count compare (v2_audit_check_frame_end)
    V2_JS_LEVEL_LOAD,        // the DS after sub_115d2 and FS after sub_173c7 against the original's snapshots
    V2_JS_PRE_VM_DS,         // the whole DS, the HUD slots and the animation segment after the pre-VM chain (v2_phase_pre_vm)
    V2_JS_ANIM_COUNT,        // the number of animation commands of the frame's VM pass (v2_phase_vm)
    V2_JS_AFTER_VM_DS,       // the whole DS after both VM passes (v2_phase_vm)
    V2_JS_POST_FLIP1,        // the DS hash after the post-flip-1 block (v2_phase_post_flip1)
    V2_JS_TRANSITION,        // the sub-sprite rows around a level change: before the old level's VM pass, after it, after the load
    V2_JS_SPRITE_STREAM,     // sprites of the late pass whose strip bytes were compared with the original's (v2_verify_sprite_stream)
    V2_JS_FAR_SEAMS,         // bytes around the ends of the original's allocations read through the far walk (v2_vm_verify_far_seams)
    V2_JS_QUIT,              // the whole DS as the game leaves for DOS (v2_watch_quit)
    V2_JS_COUNT
};

#ifndef V2_ONLY
void v2_judge_add(V2JudgeSensor sensor, uint64_t n = 1);
#else
inline void v2_judge_add(V2JudgeSensor, uint64_t = 1) {}   // the game has no judge: what counts itself there (the mirror's invariants) counts nothing
#endif
// The JUDGE-COUNTS line (stderr), printed with the exit reports of a test-mode run (v2_dump_psnap_summary): at the
// frame budget's end and after a divergence's dump.
void v2_judge_report();
// V2_JUDGE_FAULT=<n>:<hex address>[@<point>] (tests/judge_alive.sh): at the mirror's n-th pass of a point the low bit
// of the byte at that address is flipped, and the judge must end the run as a divergence — the proof that a
// difference found still stops a run. The points, called in test mode only: "frame" (the default) — the head of
// the frame-begin phase, the address in the mirror's DS; "15546" — right after the mirror's sub_15546 in the post-VM
// chain, the same; "strips" — a sprite about to be painted by the late pass, the address in its strip bytes.
void v2_judge_fault(const char* point, uint8_t* shadow);
