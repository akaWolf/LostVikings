// hud.h — what hud.cpp gives the other files: the HUD band, the inventory and the pause menu, the choice of the
// active viking.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState

void v2_viking_death_next_12e16(GameState& g);
void v2_viking_cycle_12e79(GameState& g);   // sub_12e79: gate — byte ds:0x25BA != 0 → sub_12e84.
void v2_viking_proximity_11f47(GameState& g);
void v2_hud_update_11792(GameState& g);
void v2_hud_item_sync_12199(GameState& g);   // sub_12199: the item slots that are not the ones shown are painted
uint16_t v2_hud_init_1133a(GameState& g, uint16_t di);   // sub_1133a: init HUD from spawn table extension.
void v2_viking_blink_10813(GameState& g);
void v2_flash_timers_12d2c(GameState& g);
void v2_active_viking_init_11784(GameState& g);   // sub_11784: init active viking.
void v2_hud_full_reinit_117ad(GameState& g);
// sub_11CBB (seg000 3719-3989): pause-menu inventory interaction, one frame.
bool v2_pause_items_11cbb(GameState& g);
void v2_selector_blink_11c52(GameState& g);   // sub_11c52 mirror: pause selector blink animation.
