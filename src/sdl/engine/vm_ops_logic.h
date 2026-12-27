// vm_ops_logic.h — what vm_ops_logic.cpp gives the other files: the script VM's opcodes that act: the accumulator and
// field arithmetic, flips, velocity and position, spawn and despawn, tiles, palette, the password pair.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState
struct V2VM;

void v2_vm_op_11_take_damage(V2VM& vm);
void v2_vm_op_3A_deal_damage(V2VM& vm);
void v2_vm_op_09_vflip_if_clear(V2VM& vm);
void v2_vm_op_1B_vel_obj0(V2VM& vm);
void v2_vm_op_15_delta_active_vik(V2VM& vm);
void v2_flip_pair_for_resolve(GameState& g, uint16_t si, uint16_t flags_xor);
void v2_vm_op_0C_vflip(V2VM& vm);
void v2_vm_op_0D_spawn_on(V2VM& vm);
void v2_despawn_13c93(V2VM& vm, uint16_t di);   // 0x10 (sub_14327): Destroy object via sub_13c93 + exit VM.
void v2_vm_op_17_vel(V2VM& vm);
void v2_vm_op_95_subflip_partner(V2VM& vm);
void v2_vm_op_9F_andmask_self(V2VM& vm);
void v2_vm_op_A0_andmask_glob(V2VM& vm);
void v2_vm_op_A1_addmask_partner(V2VM& vm);
void v2_vm_op_A2_ormask_self(V2VM& vm);
void v2_vm_op_A4_ormask_partner(V2VM& vm);
void v2_vm_op_A5_xormask_self(V2VM& vm);
void v2_vm_op_A6_xormask_glob(V2VM& vm);
void v2_vm_op_A7_xormask_partner(V2VM& vm);
void v2_vm_op_9B_load_bit_rand(V2VM& vm);
void v2_vm_op_BE_shl8_partner(V2VM& vm);
void v2_vm_op_A3_ormask_glob(V2VM& vm);
