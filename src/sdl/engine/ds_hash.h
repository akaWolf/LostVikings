// ds_hash.h — the hash of a DS image by which two games are compared: the players of a lockstep, frame by frame
// (v2_phase_frame_end), and two runs of one replay (V2_DSHASH). Test mode's compares with the original leave nothing out
// (verify/world.cpp) and do not use it.
#pragma once
#include <cstdint>

// Is byte i one of those the hash passes over: words of the sound's, in which two games that run in step may differ.
bool v2_ds_hash_skip(uint32_t i);

// The hash of a DS image without them.
uint32_t v2_ds_hash(const uint8_t* ds);
