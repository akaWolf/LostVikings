// judge.h — what judge.cpp gives the other files: how much the verification layer compared in a run. Every sensor
// adds what it compared to a counter of its own — a place the two programs met at, a traced opcode, a frame of pixels —
// and the run's end prints them as one line, JUDGE-COUNTS. A sensor that a change of the code detached from the game (its
// call lost, its gate never open, its trace empty) shows as a count that dropped: tests/judge_alive.sh holds the
// counts of two canon replays.
#pragma once
#include <cstdint>

enum V2JudgeSensor {
    V2_JS_PLACES,            // the places the two programs have met at (verify/meet.cpp): each time it was the same one
    V2_JS_WORLD,             // ... and the worlds compared whole there (v2_verify_world)
    V2_JS_CALLS,             // ... with the counts of the calls (the M1 channel, v2_callcount.h)
    V2_JS_TRACE_MAIN,        // instructions of the world-script VM compared one by one (v2_vm_trace_compare)
    V2_JS_TRACE_COLL,        // instructions of the collision VM (v2_vm_coll_trace_compare)
    V2_JS_ANIM_COUNT,        // animation commands counted on both sides
    V2_JS_REPLAY_ANIM,       // animation commands replayed on the original's state (v2_vm_replay_anim_cmd)
    V2_JS_SFX_START,         // effects started, by name and object (v2_audit_compare)
    V2_JS_AUDIO_SLOTS,       // the sound slot tables of both sides (v2_verify_audio_slots_symmetry)
    V2_JS_SPRITE_STREAM,     // sprites of the late pass whose strip bytes were compared with the original's (v2_verify_sprite_stream)
    V2_JS_PICTURE,           // flips whose composition was held against the page they show (v2_verify_picture)
    V2_JS_FAR_SEAMS,         // bytes around the ends of the original's allocations read through the far walk (v2_verify_far_seams)
    V2_JS_OBJECTS,           // the mirror's own invariants: object bounds, references, page roles
    V2_JS_COUNT
};

#ifndef V2_ONLY
void v2_judge_add(V2JudgeSensor sensor, uint64_t n = 1);
#else
inline void v2_judge_add(V2JudgeSensor, uint64_t = 1) {}   // the game has no judge: what counts itself there (the mirror's invariants) counts nothing
#endif
// The JUDGE-COUNTS line (stderr), printed with the exit reports of a test-mode run (verify/sfx_audit.h): at the
// frame budget's end and after a divergence's dump.
void v2_judge_report();
// V2_JUDGE_FAULT=<n>:<hex address>[@<what>] (tests/judge_alive.sh): the low bit of one byte of the mirror's is flipped,
// and the judge must end the run as a divergence — the proof that a difference found still stops a run. At the n-th top of
// a frame, where both programs stand, a byte of its world: of the DS (nothing named), of a block of the original's
// allocations ("block0" .. "block9", engine/memory.h V2_DOS_*), of the DAC ("dac"), of the VGA ("vga"). Or what the mirror
// has at hand, at its n-th pass of the place: "15546" — the DS behind its sub_15546; "strips" — the strip bytes of a sprite
// about to be painted by the late pass; "anim" — the state an animation command replayed has left. Test mode only.
void v2_judge_fault_at_top();
void v2_judge_fault(const char* what, uint8_t* bytes);
// V2_JUDGE_MUTE=<sensor>[,<sensor>...] (tests/judge_alive.sh): a difference this source finds is passed by
// (headless_dump_divergence's first argument: world, trace, coll-trace ...) — the way to see that the sensors behind the
// first one see it too.
bool v2_judge_muted(const char* source);
