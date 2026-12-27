// objects.h — what objects.cpp gives the other files: the objects: slots and sub-sprites, spawning and despawning,
// the per-frame movement, ground snap and collision resolution.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState

// The engine's side of MOTION EXACT (compose.h): the catch-up step of render1 / 2 / 3 (type 0 / 1 / 2) for a whole
// step d.
int16_t v2_subsprite_delta_fn(int type, int16_t d);

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
void v2_spawn_table_13ba5(GameState& g);
void v2_despawn_bounds_13c0c(GameState& g);   // sub_13c0c: set viewport despawn bounds + mark out-of-bounds objects.
// sub_13ae0 (seg000 eips 0x3ae0..0x3ba4): spawn one visible spawn-table entry.
bool v2_spawn_visible_entry_13ae0(GameState& g, uint16_t si_idx, uint16_t di_off);
void v2_spawn_bounds_scan_13a94(GameState& g);   // loc_13a94: clamp bounds + spawn loop (per-entry body = sub_13ae0).
void v2_spawn_visible_13a0e(GameState& g);   // sub_13a0e: initial viewport scan — called from sub_11080 level init.
void v2_spawn_vikings_11569(GameState& g, uint16_t di_table);
uint16_t v2_spawn_table_end_11383(GameState& g);   // sub_11383: find end of spawn table.
bool v2_spawn_gate_13d30(GameState& g, uint16_t spawn_idx);
int32_t v2_spawn_slot_13d52(GameState& g);   // sub_13d52 (seg000 eips 0x3D52..0x3D67): first free slot in 0..0x28.
void v2_subsprite_walk_12fc6(GameState& g);
void v2_subsprite_walk_12fcb(GameState& g);
void v2_subsprite_walk_12fd0(GameState& g);
void v2_clear_velocities_15517(GameState& g);   // sub_15517 (eip 0x5517-0x552F): clear X/Y velocity for all objects.
void v2_apply_velocity_1386b(GameState& g);
void v2_ground_snap_1625d(GameState& g);
void v2_collision_resolve_13916(GameState& g);
void v2_anim_queue_1406d(GameState& g);
