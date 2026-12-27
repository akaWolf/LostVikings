// palette.h — what palette.cpp gives the other files: the palette: fades, the cycling animations, the UI colours, the
// DAC writes.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState

void v2_pal_dac_write_10fe6(GameState& g);   // sub_10fe6: write full palette to VGA DAC.
void v2_pal_anim_10ffc(GameState& g);   // sub_10ffc: palette animation (underwater/lava cycling).
void v2_pal_fade_seq_10fa0(GameState& g);
void v2_pal_ui_cycle_101be(GameState& g);
void v2_pal_correct_10e99(GameState& g);
void v2_shade_on_1450b(GameState& g, uint8_t al, uint16_t si, uint16_t di);
void v2_shade_off_14590(GameState& g);
void v2_pal_fade_in_10f5d(GameState& g);
// those files take a GameState.
