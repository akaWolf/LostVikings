// vm_ops.h — what vm_ops.cpp gives the other files: the script VM's opcodes: the table of the 216 handlers, what the
// handlers share — the operand readers, the off_30C98 / off_30CA2 dispatchers, the branch tails — and the
// control-flow opcodes.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState
struct V2VM;

void v2_vm_ch67_ub_guard(V2VM& vm, const char* site);
uint16_t v2_field_addr_A(V2VM& vm);
uint16_t v2_field_addr_B(V2VM& vm);
uint16_t v2_vm_indexed_1995_target(V2VM& vm);   // Helper: compute indexed+1995 write target address.
uint16_t v2_vm_indexed_field_b_target(V2VM& vm);
uint16_t v2_vm_bittest_153ea(V2VM& vm);   // sub_153ea / sub_15403 / sub_1542a / sub_15445 — bit-test core family.
uint16_t v2_vm_bittest_15403(V2VM& vm);
uint16_t v2_vm_bittest_1542a(V2VM& vm);
uint16_t v2_vm_bittest_15445(V2VM& vm);
uint16_t v2_vm_read_literal(V2VM& vm);
uint16_t v2_vm_read_indexed_field(V2VM& vm);
uint16_t v2_vm_read_indirect(V2VM& vm);
uint16_t v2_vm_read_indexed_field_1995(V2VM& vm);
uint16_t v2_vm_dispatch_30c98(V2VM& vm, uint8_t mode, uint16_t site_ret_ip, bool* out_interrupt);
void v2_vm_do_jump(V2VM& vm);
void v2_vm_do_call_jump(V2VM& vm);
// sub_15403 helper: reads 2 bytes (two INC bx), pattern B (ds:0x42, NO 0x1995).
void v2_vm_setter_154bf(V2VM& vm, uint16_t ax_val, uint8_t mode);
void v2_vm_init_table();
