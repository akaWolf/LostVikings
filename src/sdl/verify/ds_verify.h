// ds_verify.h — what ds_verify.cpp gives the other files: the sound slots of both sides.
#pragma once
#include <cstdint>

void v2_verify_audio_slots_symmetry(uint8_t* real_ds, uint8_t* shadow_ds, int frame);
