// level.h — what level.cpp gives the other files: loading a level: the head, the templates, the sprite and animation
// banks, the first render.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState

// v2_load_chunk_10cd8: exact copy of orig sub_10cd8 (read_and_display_raw_chunk).
void v2_load_chunk_10cd8(GameState& g, uint16_t ax, uint16_t di);
void v2_viking_health_init_12ce4(GameState& g);
void v2_load_level_11080(GameState& g);
bool v2_load_exe_ds(GameState& g);
