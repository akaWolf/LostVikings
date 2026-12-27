// vm_trace.h — what vm_trace.cpp gives the other files: the traces of test mode — every instruction of the script
// machines on both sides — and the replay of the original's animation commands.
#pragma once
#include <cstdint>

// The world-script VM: an instruction has run (opcode FEh: an object's pass begins, before its animation update). The
// original's records come from its dispatch loop (seg000 42A6h) and from inside the three handlers that leave the loop
// by themselves; the engine's from its watch points (verify/watch.cpp).
void v2_vm_trace_record_orig(uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint16_t acc_before, uint16_t acc_after, uint8_t* ds);
void v2_vm_trace_record_v2(uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint16_t acc_before, uint16_t acc_after, uint8_t* ds);
// The collision VM: the original's from its dispatch loop (sub_15569), the engine's from its watch point.
void v2_coll_trace_record_orig(uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint8_t* ds);
void v2_coll_trace_record_v2(uint16_t obj, uint8_t opcode, uint16_t pc_before, uint16_t pc_after, uint8_t* ds);

// What the two have run since the last place they met at, instruction by instruction; the traces start over. A
// difference ends the run.
void v2_vm_trace_compare();
void v2_vm_coll_trace_compare();

// An animation command of the original has run: the engine's handler on a copy of the state it ran on must leave the
// same behind it. A difference ends a headless run.
void v2_vm_replay_anim_cmd(uint8_t* ds_before, uint8_t* ds_after, uint8_t* es_ptr, uint16_t obj_idx, uint8_t cmd, uint16_t bx_before, uint16_t bx_after);
extern uint32_t v2_orig_anim_cmd_count;       // the animation commands the original has run (the engine's: engine/vm_gen.h v2_v2_anim_cmd_count)
