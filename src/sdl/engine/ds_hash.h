// ds_hash.h — the hash of a DS image by which the players of a lockstep are compared, frame by frame (v2_phase_frame_end).
// Test mode's compares with the original leave nothing out (verify/world.cpp) and do not use it.
#pragma once
#include <cstdint>

// The hash of a DS image without the words of the sound's, in which two games that run in step may differ.
uint32_t v2_ds_hash(const uint8_t* ds);
