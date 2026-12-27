// vm_collision.cpp — the collision checks and searches of the script VM with the opcodes that call them, and the
// collision VM (sub_15569).
#include <cstdint>
#include <cstdio>
#ifndef _WIN32
#include <unistd.h>    // _exit, close, syscall — some libcs pull these in transitively, Ubuntu's does not.
#endif
#include <SDL2/SDL.h>
#include "engine/vm_collision.h"
#include "debug/coverage.h"
#include "debug/probes.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/memory.h"
#include "engine/vm_core.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/vm_ops.h"
#include "engine/tile_words.h"
#include "engine/words.h"
#include "render.h"
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_ds_layout.h"
#include "v2_fn_test.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"

// sub_15911/15c93/15d3c/15d42: Collision helpers. Defined below.

// Forward declaration: collision VM runs from sub_15546 in game loop.
// Actual execution deferred to v2_run_collision_vm() called after V2VM is defined.
static void v2_run_collision_vm(GameState& g, uint16_t si);

// sub_15569 (seg000 eip 0x5569): alive gate + the collision-VM interpret loop
// (terminator opcode 0x01; PC is NOT written back to [si+132D]).
static void v2_coll_pass_15569(GameState& g, uint16_t si) {
    if (g.obj_at(si).code_seg() == 0) return;   // 0x5569 JZ
    v2_run_collision_vm(g, si);
}
// sub_1555c (seg000 eip 0x555C): [si+13F5]=0; [141D]==FFFF gate; falls into
// the sub_15569 body.
static void v2_coll_pass_1555c(GameState& g, uint16_t si) {
    g.obj_at((uint16_t)(si)).coll_bits(0);         // 0x555C
    if (g.obj_at(si).anim_table() != 0xFFFF) return; // 0x5562 JNZ
    v2_coll_pass_15569(g, si);
}

// sub_15530 (seg000 eip 0x5530): collision pass 2 — [0x390]=0xFFFF, then the
// slot do-while calling sub_15569 per slot (alive gate inside the callee).
void v2_coll_sweep_15530(GameState& g) {
    g.coll_phase(0xFFFF);
    uint16_t table_end = g.obj_count();
    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2)   // orig do-while
        v2_coll_pass_15569(g, si);
}

// clear per-object collision-result field + run collision-detect VM (orig sub_15546/1555c)
void v2_clear_coll_run_vm_15546(GameState& g) {
        g.coll_phase(1);
        uint16_t table_end = g.obj_count();
        for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
            v2_coll_pass_1555c(g, si);
        }
}

// Forward declarations for collision helpers
static bool v2_vm_tile_search_top_15a64(V2VM& vm, uint16_t filter_si, uint16_t obj_di);
static bool v2_vm_tile_search_bottom_15a7d(V2VM& vm, uint16_t filter_si, uint16_t obj_di);

// sub_15d3c (seg000): Y bbox overlap (Y_start). Verified seg000 13933-13963. No DS writes.
static bool v2_y_overlap_start_15d3c(V2VM& vm, uint16_t si, uint16_t di) {
    int16_t ax = (int16_t)vm.obj_at(di).bbox_y0();
    if (ax < (int16_t)vm.obj_at(si).bbox_y0()) return false;
    if ((int16_t)(uint16_t)(ax - 1) >= (int16_t)vm.obj_at(si).bbox_y1()) return false;
    if ((int16_t)vm.obj_at(di).bbox_x1() < (int16_t)vm.obj_at(si).bbox_x0()) return false;
    if ((int16_t)vm.obj_at(si).bbox_x1() < (int16_t)vm.obj_at(di).bbox_x0()) return false;
    return true;
}
// sub_15d42 (seg000): Y bbox overlap (Y_end). Verified seg000 13942-13963.
static bool v2_y_overlap_end_15d42(V2VM& vm, uint16_t si, uint16_t di) {
    int16_t ax = (int16_t)vm.obj_at(di).bbox_y1();
    if (ax < (int16_t)vm.obj_at(si).bbox_y0()) return false;
    if ((int16_t)(uint16_t)(ax - 1) >= (int16_t)vm.obj_at(si).bbox_y1()) return false;
    if ((int16_t)vm.obj_at(di).bbox_x1() < (int16_t)vm.obj_at(si).bbox_x0()) return false;
    if ((int16_t)vm.obj_at(si).bbox_x1() < (int16_t)vm.obj_at(di).bbox_x0()) return false;
    return true;
}
// sub_15c93 (seg000): Object Y-velocity collision search. DS: [3A],[38]. Verified seg000 13831-13879.
static bool v2_yvel_obj_search_15c93(V2VM& vm, uint16_t filter_si, uint16_t di, uint16_t& out_dir) {
    vm.ds_write(DS_SCRATCH_3A, filter_si);
    uint16_t table_end = vm.ds_read(DS_OBJ_COUNT);
    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        if (vm.obj_at(si).code_seg() == 0) continue;
        if (si == vm.global_r(DS_CUR_OBJ)) continue;
        vm.ds_write(DS_SCRATCH_38, si);
        uint8_t obj_type = (uint8_t)vm.obj_at(si).type_id();
        uint16_t f = filter_si; bool match = false;
        while (true) {
            uint8_t fv = vm.g.byte((uint16_t)(f - LUT_SCAN_FILTER));
            if (obj_type < fv) break;
            if (obj_type == fv) { match = true; break; }
            f++;
        }
        if (!match) continue;
        int16_t vel_diff = (int16_t)vm.obj_at(di).vel_y() - (int16_t)vm.obj_at(si).vel_y();
        if (vel_diff == 0) continue;
        if (vel_diff < 0) {
            if (v2_y_overlap_start_15d3c(vm, si, di)) { out_dir = 1; return true; }
        } else {
            if (v2_y_overlap_end_15d42(vm, si, di)) { out_dir = 0; return true; }
        }
    }
    return false;
}
// sub_15911 (seg000): Y tile check for collision. Verified seg000 13280-13297.
static bool v2_tile_coll_y_15911(V2VM& vm, uint16_t di, uint16_t filter_si, uint16_t& out_dir) {
    // Orig: caller passes filter via SI register; orig sub_157eb does NOT write ds:0x3A.
    // v2 takes filter_si as parameter to avoid touching ds:0x3A scratch.
    uint16_t cur_y = vm.obj_at(di).world_y();
    uint16_t old_y = vm.obj_at(di).y_prev();
    if (cur_y == old_y) return false;
    if ((int16_t)cur_y > (int16_t)old_y) {
        vm.carry = v2_vm_tile_search_bottom_15a7d(vm, filter_si, di);
        out_dir = 0;
    } else {
        vm.carry = v2_vm_tile_search_top_15a64(vm, filter_si, di);
        out_dir = 1;
    }
    return vm.carry;
}
bool v2_vm_obj_search_down_15fbe(V2VM& vm, uint16_t filter_si, uint16_t obj_di);
bool v2_vm_obj_search_up_15fb1(V2VM& vm, uint16_t filter_si, uint16_t obj_di);
bool v2_vm_obj_search_left_15de5(V2VM& vm, uint16_t filter_si, uint16_t obj_di);
bool v2_vm_obj_search_right_15df2(V2VM& vm, uint16_t filter_si, uint16_t obj_di);

// Helper: vikings-only object search wrapper.
// Temporarily sets ds:0x372=6 (only search 3 vikings), runs search, restores.
// Used by 0xC0-0xC6 opcodes.
[[maybe_unused]] static void v2_vm_vikings_obj_search(V2VM& vm, uint16_t off_c8e_idx,
    void (*search_fn)(V2VM&, uint16_t, uint16_t)) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved_372 = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    uint8_t filter = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    // Manually handle different search functions
    (void)search_fn; (void)filter; (void)di;
    vm.ds_write(DS_OBJ_COUNT, saved_372);
    // off_30C8E dispatch
    if (off_c8e_idx == 0) {
        if (vm.carry) { uint16_t target = ld16u(vm.es + vm.pc); vm.pc = target; }
        else { vm.pc += 2; }
    } else {
        if (vm.carry) { vm.pc += 2; }
        else { v2_vm_do_call_jump(vm); }
    }
}

// 0xC0 (sub_1518a): vikings-only sub_15fbe (Y_end+1) + off_30C8E[0]. 1 byte.
void v2_vm_op_C0_j_scan_c0(V2VM& vm) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    uint8_t filter = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.si_track = filter;   // orig si=byte; 15fbe is PUSH si,di balanced
    vm.di_track = di;
    vm.carry = v2_vm_obj_search_down_15fbe(vm, filter, di);
    vm.ds_write(DS_OBJ_COUNT, saved);
    if (vm.carry) { uint16_t t = ld16u(vm.es + vm.pc); vm.pc = t; } else { vm.pc += 2; }
}

// 0xC3 (sub_15160): vikings-only sub_15fb1 (Y_start-1) + off_30C8E[2]. 1 byte.
void v2_vm_op_C3_j_not_scan_up_vik(V2VM& vm) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    uint8_t filter = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.si_track = filter;   // orig si=byte; 15fb1 is PUSH si,di balanced
    vm.di_track = di;
    vm.carry = v2_vm_obj_search_up_15fb1(vm, filter, di);
    vm.ds_write(DS_OBJ_COUNT, saved);
    // off_30C8E[2] = loc_144f3: carry → skip 2, no carry → jump (simple, no save)
    if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0xC4 (sub_1518e): vikings-only sub_15fbe (Y_end+1) + off_30C8E[2]. 1 byte.
void v2_vm_op_C4_j_not_scan_down_vik(V2VM& vm) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    uint8_t filter = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.si_track = filter;   // orig si=byte; 15fbe is PUSH si,di balanced
    vm.di_track = di;
    vm.carry = v2_vm_obj_search_down_15fbe(vm, filter, di);
    vm.ds_write(DS_OBJ_COUNT, saved);
    // off_30C8E[2] = loc_144f3: carry → skip 2, no carry → jump (simple, no save)
    if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0xC1 (sub_151f2): vikings-only flip-aware X obj search + off_30C8E[0]. 1 byte.
// flag SET → loc_151da → sub_15df2 (X_end+1). NOT set → loc_15214 → sub_15de5 (X_start-1).
void v2_vm_op_C1_j_scan_x_vik_fwd(V2VM& vm) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    bool flag40 = vm.obj_at(si).flags() & OBJF_HFLIP;
    uint8_t filter = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    if (flag40) {
        vm.carry = v2_vm_obj_search_right_15df2(vm, filter, di);
    } else {
        vm.carry = v2_vm_obj_search_left_15de5(vm, filter, di);
    }
    vm.ds_write(DS_OBJ_COUNT, saved);
    if (vm.carry) { uint16_t t = ld16u(vm.es + vm.pc); vm.pc = t; } else { vm.pc += 2; }
}

// 0xC5 (sub_151f6): vikings-only flip-aware X obj search + off_30C8E[2]. 1 byte.
// Flag 0x40 INVERTED vs 0xC1: SET→sub_15df2, NOT set→sub_15de5
void v2_vm_op_C5_j_not_scan_x_vik_fwd(V2VM& vm) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    bool flag40 = vm.obj_at(si).flags() & OBJF_HFLIP;
    uint8_t filter = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    if (flag40) {
        vm.carry = v2_vm_obj_search_right_15df2(vm, filter, di);
    } else {
        vm.carry = v2_vm_obj_search_left_15de5(vm, filter, di);
    }
    vm.ds_write(DS_OBJ_COUNT, saved);
    // off_30C8E[2] = loc_144f3: carry → skip 2, no carry → jump (simple, no save)
    if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0xC6 (sub_151bc): vikings-only flip-aware X obj search + off_30C8E[2]. 1 byte.
// Same flip logic as 0xC1: NOT set→sub_15df2, SET→sub_15de5
void v2_vm_op_C6_j_not_scan_x_vik_back(V2VM& vm) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    bool flag40 = vm.obj_at(si).flags() & OBJF_HFLIP;
    uint8_t filter = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    if (!flag40) {
        vm.carry = v2_vm_obj_search_right_15df2(vm, filter, di);
    } else {
        vm.carry = v2_vm_obj_search_left_15de5(vm, filter, di);
    }
    vm.ds_write(DS_OBJ_COUNT, saved);
    // off_30C8E[2] = loc_144f3: carry → skip 2, no carry → jump (simple, no save)
    if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// Forward declarations for search functions defined later
static bool v2_vm_tile_scan_x_159f6(V2VM& vm, uint16_t filter_si, uint16_t obj_di, uint16_t dx);
bool v2_vm_obj_search_left_15de5(V2VM& vm, uint16_t filter_si, uint16_t obj_di);
void v2_vm_probe_right_158b9(V2VM& vm, uint16_t filter_si, uint16_t obj_di);

// sub_1603e (seg000 eips 0x603E..0x60CE): flip-aware single-point object
// search. Own prologue: ds:0x34=filter; probe X = [di+1535]-1 if flags&0x40
// else [di+155D]+1 → ds:0x36; ds:0x38 = [di+150D]+1 (self Y_end+1). Slot
// do-while loop (loc_16067), filter chain, then TARGET-span gates on both
// axes (JL + DEC/JGE, probe values from 0x36/0x38). Hit: ds:3B2 = [s+17DD]
// FULL word, ds:3B4 = slot, STC (ax leaves holding the type word).
static bool v2_vm_obj_probe_1603e(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    ObjRef self{vm, obj_di};
    vm.ds_write(DS_SCRATCH_34, filter_si);                        // 0x6040
    uint16_t x;
    if (self.flags() & OBJF_HFLIP) {                                     // 0x6044 TEST [di+1585],40
        x = (uint16_t)(self.bbox_x0() - 1);                 // loc_16053
    } else {
        x = (uint16_t)(self.bbox_x1() + 1);                 // 0x604C
    }
    vm.ds_write(DS_SCRATCH_36, x);                                 // loc_16058
    uint16_t y = (uint16_t)(self.bbox_y1() + 1);            // 0x605C..0x6060
    vm.ds_write(DS_SCRATCH_38, y);                                 // 0x6061
    uint16_t table_end = vm.g.obj_count();
    for (uint16_t si2 = 0; si2 == 0 || (int16_t)si2 < (int16_t)table_end; si2 += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        ObjMem cand{vm.g, si2};
        if (cand.code_seg() == 0) continue;
        if (si2 == vm.g.cur_obj()) continue;
        vm.ds_write(DS_SCRATCH_3A, si2);
        uint8_t ot = (uint8_t)cand.type_id();
        uint16_t f2 = filter_si;
        bool m2 = false;
        while (true) {
            uint8_t fv2 = vm.g.byte((uint16_t)(f2 - LUT_SCAN_FILTER));
            if (ot < fv2) break;
            if (ot == fv2) { m2 = true; break; }
            f2++;
        }
        if (!m2) continue;
        // X: ds:0x36 in [target.X_start, target.X_end)
        if ((int16_t)x < (int16_t)cand.bbox_x0()) continue;
        if ((int16_t)(uint16_t)(x - 1) >= (int16_t)cand.bbox_x1()) continue;
        // Y: ds:0x38 in [target.Y_start, target.Y_end)
        if ((int16_t)y < (int16_t)cand.bbox_y0()) continue;
        if ((int16_t)(uint16_t)(y - 1) >= (int16_t)cand.bbox_y1()) continue;
        // orig 0x60AF: MOV ax,[si+17DDh]; MOV ds:3B2h, ax — FULL word, not the
        // low byte used for the filter compare.
        vm.ds_write(DS_SEARCH_RES_TYPE, cand.type_id());
        vm.ds_write(DS_SEARCH_RES_SLOT, si2);
        return true;
    }
    return false;
}

// sub_15ac4 (seg000 eips 0x5AC4..0x5AE7): flip-aware SINGLE-POINT tile probe.
// ds:0x34=filter; probe X = [di+1535]-1 if flags&0x40 else [di+155D]+1;
// Y = [di+150D]+1; falls into the loc_15a93 single-point core (si==cx):
// one sub_14199 tile read + filter chain. Hit: ds:0x3B2 = type AND 0xFF
// (word write of the zero-extended byte), NO 0x3B4 write, STC.
static bool v2_vm_tile_probe_15ac4(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    ObjRef self{vm, obj_di};
    vm.ds_write(DS_SCRATCH_34, filter_si);                         // 0x5AC6
    uint16_t x;
    if (self.flags() & OBJF_HFLIP) {                                      // 0x5ACA TEST [di+1585],40
        x = (uint16_t)(self.bbox_x0() - 1);                  // 0x5AD9..0x5ADD
    } else {
        x = (uint16_t)(self.bbox_x1() + 1);                  // 0x5AD2..0x5AD6
    }
    uint16_t y = (uint16_t)(self.bbox_y1() + 1);             // loc_15ade: dx=[di+150D]+1
    uint16_t tile_val = v2_vm_tile_read_141ba(vm, x >> 4, y >> 4);  // loc_15a93: sub_14199
    uint8_t tt = (uint8_t)MapCell{tile_val}.cls();
    uint16_t flt = filter_si;
    while (true) {                                                  // loc_15a9c chain
        uint8_t fv = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
        if (tt < fv) return false;   // JB → single point (si==cx) → CLC
        if (tt == fv) {
            vm.ds_write(DS_SEARCH_RES_TYPE, tt);                    // loc_15ab6: AND ax,0xFF
            return true;
        }
        flt++;
    }
}

// sub_158e6: animation load using flip-aware SINGLE-POINT search.
// sub_15ac4: single tile check at (X_flip_edge, Y_end+1).
// sub_1603e: object search at X_flip_edge (own prologue re-writes 34/36/38).
void v2_vm_probe_front_158e6(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    if (v2_vm_tile_probe_15ac4(vm, filter_si, obj_di)) { vm.carry = true; return; }
    vm.carry = v2_vm_obj_probe_1603e(vm, filter_si, obj_di);
}

// sub_158aa: animation load using X_start-1 search (sub_159c6 tile + sub_15de5 obj).
void v2_vm_probe_left_158aa(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    bool found = v2_vm_tile_scan_x_159f6(vm, filter_si, obj_di, vm.obj_at(obj_di).bbox_x0() - 1);
    if (found) { vm.carry = true; return; }
    vm.carry = v2_vm_obj_search_left_15de5(vm, filter_si, obj_di);
}

// 0x24 (sub_144ad): Flip-aware animation load. 1 byte. off_30C8E[2].
// flag 0x40 SET → sub_158b9 (X_end+1 search)
// flag 0x40 NOT set → sub_158aa (X_start-1 search)
void v2_vm_op_24_j_probe_lr_fix(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig: MOV di,ds:42h; scans PUSH/POP-clean
    if (vm.obj_at(si).flags() & OBJF_HFLIP) {
        v2_vm_probe_right_158b9(vm, anim_idx, di);
    } else {
        v2_vm_probe_left_158aa(vm, anim_idx, di);
    }
    // orig sub_144ad: PUSH 2 → JMP off_30C8E[si] — honest table dispatch.
    // Stock table word[1] = 0x44F3: JC → carry = skip 2, no carry = jump.
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(1);
    if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 1);   // si=2 byte offset = word[1]
    }
}

// ============================================================================
// Animation load helper: loc_15A70 — search objects for type/position match.
// Input: si=filter, di=current obj. Output: carry=found, ds:0x3B2=type.
// ============================================================================
// Common tile search starting at loc_15a87. 4 entry points differ only in y_start:
// sub_15a57: y = ds:[di+0x14E5] - 1  (Y_start - 1)
// loc_15a64: y = ds:[di+0x14E5]      (Y_start)
// loc_15a70: y = ds:[di+0x150D] + 1  (Y_end + 1)
// loc_15a7d: y = ds:[di+0x150D]      (Y_end)
static bool v2_vm_tile_search(V2VM& vm, uint16_t filter_si, uint16_t obj_di, uint16_t y_start) {
    vm.ds_write(DS_SCRATCH_34, filter_si);
    uint16_t x_right = vm.g.obj_at(obj_di).bbox_x1();
    uint16_t x_left = vm.g.obj_at(obj_di).bbox_x0();
    [[maybe_unused]] uint16_t table_end = vm.global_r(DS_OBJ_COUNT);

    for (uint16_t si = x_left; ; ) {
        // sub_14199: tile type lookup at (si/16, y_start/16)
        // sub_141a7: sub_141ba → tile map read from shadow tilemap
        // Returns ax = tile type upper bits
        uint16_t si_div16 = si >> 4;
        uint16_t di_div16 = y_start >> 4;

        // sub_141ba: bounds check + tile map read (from shadow tilemap)
        uint16_t tile_val = v2_vm_tile_read_141ba(vm, si_div16, di_div16);
        // sub_141a7: the cell's class
        uint8_t al = (uint8_t)MapCell{tile_val}.cls();

        // Compare al with filter table at ds:[filter_si - 0x6B34]
        uint16_t flt = filter_si;
        while (true) {
            uint8_t fval = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (al < fval) break;
            if (al == fval) {
                v2_probe_tile_search_match(vm, si, y_start, al, fval, filter_si, si_div16, di_div16);   // the first match: the tile of both sides
                vm.ds_write(DS_SEARCH_RES_TYPE, al);
                return true;
            }
            flt++;
        }

        // Advance: loc_15AA7: si += 0x10; if si >= cx → try cx, then exit
        if ((int16_t)si == (int16_t)x_right) break; // already at end
        si += 0x10;
        if ((int16_t)si >= (int16_t)x_right) {
            si = x_right; // last attempt
        }
    }
    return false; // carry clear — no match
}

// Entry point wrappers for tile search
static bool v2_vm_tile_search_up_15a57(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_34, filter_si);  // MOV ds:34h, si ;~ 01A2:5A59
    uint16_t y = vm.obj_at(obj_di).bbox_y0() - 1;
    return v2_vm_tile_search(vm, filter_si, obj_di, y);
}
static bool v2_vm_tile_search_top_15a64(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_34, filter_si);  // MOV ds:34h, si ;~ 01A2:5A66
    uint16_t y = vm.obj_at(obj_di).bbox_y0();
    return v2_vm_tile_search(vm, filter_si, obj_di, y);
}
static bool v2_vm_tile_search_down_15a70(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_34, filter_si);  // MOV ds:34h, si ;~ 01A2:5A72
    uint16_t y = vm.obj_at(obj_di).bbox_y1() + 1;
    return v2_vm_tile_search(vm, filter_si, obj_di, y);
}
static bool v2_vm_tile_search_bottom_15a7d(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_34, filter_si);  // MOV ds:34h, si ;~ 01A2:5A7F
    uint16_t y = vm.obj_at(obj_di).bbox_y1();
    return v2_vm_tile_search(vm, filter_si, obj_di, y);
}

// Common object search starting at loc_15fc9. Two entry points:
// sub_15fb1: y = ds:[di+0x14E5] - 1 (Y_start - 1)
// sub_15fbe: y = ds:[di+0x150D] + 1 (Y_end + 1)
// The core begins at the store of the probe (5FC9 mov ds:36h, si) — ds:34h has the filter from the entry.
static bool v2_vm_obj_search(V2VM& vm, uint16_t filter_si, uint16_t obj_di, uint16_t y_check) {
    vm.ds_write(DS_SCRATCH_36, y_check);
    uint16_t table_end = vm.g.obj_count();

    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        if (vm.g.obj_at(si).code_seg() == 0) continue;
        if (si == vm.g.cur_obj()) continue;
        vm.ds_write(DS_SCRATCH_3A, si);
        uint8_t obj_type = (uint8_t)vm.g.obj_at(si).type_id();
        uint16_t flt = filter_si; // use original param, not shadow (which may be modified)
        // Type match search
        bool match = false;
        while (true) {
            uint8_t fval = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (obj_type < fval) break;
            if (obj_type == fval) { match = true; break; }
            flt++;
        }
        if (!match) continue;
        // Position bounds check — read from real DS
        if ((int16_t)y_check < (int16_t)vm.g.obj_at(si).bbox_y0()) continue;
        if ((int16_t)(y_check - 1) >= (int16_t)vm.g.obj_at(si).bbox_y1()) continue;
        // X bounds (eips 0x6008..0x601A): original uses JS (sign flag only), not JL (SF≠OF).
        // JS after SUB: jump if (uint16_t)(a - b) >= 0x8000 (bit 15 set).
        if ((uint16_t)(vm.g.obj_at(obj_di).bbox_x1() - vm.g.obj_at(si).bbox_x0()) & 0x8000) continue;
        if ((uint16_t)(vm.g.obj_at(si).bbox_x1() - vm.g.obj_at(obj_di).bbox_x0()) & 0x8000) continue;
        // Found! orig 0x601C: MOV ax,[si+17DDh]; MOV ds:3B2h, ax — FULL word.
        vm.ds_write(DS_SEARCH_RES_TYPE, vm.g.obj_at(si).type_id());
        vm.ds_write(DS_SEARCH_RES_SLOT, si);
        return true; // carry set
    }
    return false; // carry clear
}

// Entry point wrappers for object search: ds:34h takes the filter first, then the probe Y is read from the
// object's own column (5FB3 before 5FB7, 5FC0 before 5FC4). sub_15fbe is this one function for the opcodes, the
// generated code and the game loop's ground snap (objects.cpp).
bool v2_vm_obj_search_up_15fb1(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_34, filter_si);                                                        // 5FB3 mov ds:34h, si
    return v2_vm_obj_search(vm, filter_si, obj_di, vm.obj_at(obj_di).bbox_y0() - 1);     // 5FB7 mov si, [di+14E5h] / 5FBB dec si
}
bool v2_vm_obj_search_down_15fbe(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_34, filter_si);                                                        // 5FC0 mov ds:34h, si
    return v2_vm_obj_search(vm, filter_si, obj_di, vm.obj_at(obj_di).bbox_y1() + 1);     // 5FC4 mov si, [di+150Dh] / 5FC8 inc si
}

// sub_15ae9: tile search at ds:0x6C, ds:0x6E (single point, not range).
// Entry to loc_15a93 with si=ds:0x6C, di=ds:0x6E, dx=di, cx=si.
static bool v2_vm_tile_at_pos_15ae9(V2VM& vm, uint16_t filter_si) {
    vm.ds_write(DS_SCRATCH_34, filter_si);
    uint16_t x = vm.ds_read(DS_TEXT_COL);
    uint16_t y = vm.ds_read(DS_TEXT_ROW);
    // Single point tile check: x_left=x, x_right=x, y_start=y
    // Reuse tile search with y as-is. The loop checks one tile at (x,y).
    uint16_t si_div16 = x >> 4;
    uint16_t di_div16 = y >> 4;
    uint16_t tile_val = v2_vm_tile_read_141ba(vm, si_div16, di_div16);
    uint8_t al = (uint8_t)MapCell{tile_val}.cls();
    // Filter comparison
    uint16_t flt = filter_si;
    while (true) {
        uint8_t fval = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
        if (al < fval) break;
        if (al == fval) {
            vm.ds_write(DS_SEARCH_RES_TYPE, al);
            return true;
        }
        flt++;
    }
    return false;
}

// sub_160cf: object search using ds:0x6C (X) and ds:0x6E (Y) as reference.
// Checks: X in [obj.X_start, obj.X_end), Y in [obj.Y_start, obj.Y_end).
static bool v2_vm_obj_at_pos_160cf(V2VM& vm, uint16_t filter_si) {
    vm.ds_write(DS_SCRATCH_34, filter_si);
    uint16_t ref_x = vm.ds_read(DS_TEXT_COL);
    uint16_t ref_y = vm.ds_read(DS_TEXT_ROW);
    vm.ds_write(DS_SCRATCH_36, ref_x);
    vm.ds_write(DS_SCRATCH_38, ref_y);
    uint16_t table_end = vm.g.obj_count();

    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        if (vm.g.obj_at(si).code_seg() == 0) continue;
        if (si == vm.g.cur_obj()) continue;
        vm.ds_write(DS_SCRATCH_3A, si);

        // Type match via filter table
        uint8_t obj_type = (uint8_t)vm.g.obj_at(si).type_id();
        uint16_t flt = filter_si;
        bool match = false;
        while (true) {
            uint8_t fval = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (obj_type < fval) break;
            if (obj_type == fval) { match = true; break; }
            flt++;
        }
        if (!match) continue;

        // X bounds: ref_x >= obj.X_start AND ref_x-1 < obj.X_end
        if ((int16_t)ref_x < (int16_t)vm.g.obj_at(si).bbox_x0()) continue;
        if ((int16_t)(ref_x - 1) >= (int16_t)vm.g.obj_at(si).bbox_x1()) continue;

        // Y bounds: ref_y >= obj.Y_start AND ref_y-1 < obj.Y_end
        if ((int16_t)ref_y < (int16_t)vm.g.obj_at(si).bbox_y0()) continue;
        if ((int16_t)(ref_y - 1) >= (int16_t)vm.g.obj_at(si).bbox_y1()) continue;

        // Found!
        vm.ds_write(DS_SEARCH_RES_TYPE, vm.g.obj_at(si).type_id());
        vm.ds_write(DS_SEARCH_RES_SLOT, si);
        return true;
    }
    return false;
}

// sub_1589b: animation load using ds:0x6C/0x6E position search.
// ds:0x3B4=0xFFFF; call sub_15ae9 (tile at 6C/6E); JC→ret; call sub_160cf (obj at 6C/6E); ret.
void v2_vm_probe_at_pos_1589b(V2VM& vm, uint16_t filter_si) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    bool found_tile = v2_vm_tile_at_pos_15ae9(vm, filter_si);
    if (found_tile) {
        vm.carry = true;
        return;
    }
    vm.carry = v2_vm_obj_at_pos_160cf(vm, filter_si);
}

// loc_159f6: X-axis tile search core (vertical scan at given X).
// Used by sub_159df (X_end+1), sub_159d3 (X_start), loc_159ec (X_end).
static bool v2_vm_tile_scan_x_159f6(V2VM& vm, uint16_t filter_si, uint16_t obj_di, uint16_t dx) {
    vm.ds_write(DS_SCRATCH_34, filter_si);
    // orig 0x59FC: SUB ax,[196Dh]; JGE — the branch tests the SUB's own
    // SF^OF, i.e. the TRUE 32-bit difference vs 0; the kept value is the
    // wrapped 16-bit result. An intermediate int16_t truncates BEFORE the
    // compare and mis-clamps on signed overflow (e.g. (-15850)-(+16928):
    // orig clamps to 0, a truncated +32758 didn't — endless walk, caught
    // by the unit-20 fuzz under the v2 watchdog).
    int32_t y_top32 = (int32_t)(int16_t)vm.obj_at(obj_di).bbox_y1()
                    - (int32_t)(int16_t)vm.obj_at(obj_di).vel_y();
    uint16_t cx = (y_top32 >= 0) ? (uint16_t)y_top32 : 0;

    // First check: tile at (obj.X, y_top) — if slope (>= 0x30) → exit no match
    {
        uint16_t obj_x = vm.obj_at(obj_di).world_x();
        uint16_t tile_val = v2_vm_tile_read_141ba(vm, obj_x >> 4, cx >> 4);
        uint16_t tt = MapCell{tile_val}.cls();
        if (tt >= MapCell::SLOPE) return false;
    }

    // Y_start for vertical scan — orig 0x5A1B: SUB + JG (same SF^OF rule as
    // the y_top clamp above: decide on the true 32-bit difference, keep the
    // wrapped 16-bit value).
    int32_t y_start32 = (int32_t)(int16_t)vm.obj_at(obj_di).bbox_y0()
                      - (int32_t)(int16_t)vm.obj_at(obj_di).vel_y();
    uint16_t y_start = (y_start32 > 0) ? (uint16_t)y_start32 : 0;

    // Vertical scan from y_start to y_top
    for (uint16_t di = (uint16_t)y_start; ; ) {
        uint16_t tile_val = v2_vm_tile_read_141ba(vm, dx >> 4, di >> 4);
        uint8_t al = (uint8_t)MapCell{tile_val}.cls();

        // Filter comparison
        uint16_t flt = filter_si;
        while (true) {
            uint8_t fval = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (al < fval) break;
            if (al == fval) {
                vm.ds_write(DS_SEARCH_RES_TYPE, al);
                return true;
            }
            flt++;
        }

        // Advance Y
        if (di == cx) return false;
        di += 0x10;
        if ((int16_t)di >= (int16_t)cx) {
            di = cx; // last attempt
        }
    }
    return false;
}

// sub_158f5 (seg000 eips 0x58F5..0x5910): X-direction tile-check dispatcher.
// ax=[di+173D] (WORLD_X) vs [di+13A5] (prev X): JZ → CLC (ax keeps WORLD_X);
// JL (moved left) → sub_159d3 (X-walk probe X_start), ax=1; JG (moved right)
// → loc_159EC (X-walk probe X_end, no INC), ax=0. CF from the walk.
static bool v2_vm_xdir_tile_check_158f5(V2VM& vm, uint16_t filter_si, uint16_t di,
                                        int16_t& out_dir) {
    ObjRef self{vm, di};
    int16_t cur_x = (int16_t)self.world_x();
    int16_t old_x = (int16_t)self.x_prev();
    if (cur_x == old_x) { out_dir = (int16_t)cur_x; return false; }   // JZ: CLC, ax=WORLD_X
    if (cur_x < old_x) {
        out_dir = 1;                                                   // MOV ax,1 (after CALL)
        return v2_vm_tile_scan_x_159f6(vm, filter_si, di, self.bbox_x0());
    }
    out_dir = 0;                                                       // MOV ax,0 (after CALL)
    return v2_vm_tile_scan_x_159f6(vm, filter_si, di, self.bbox_x1());
}

// sub_1592d (seg000 eips 0x592D..0x5971): X snap after a tile hit, by dir ax.
// ax==0 (right): X1=(X1&0xFFF0)-1, delta=oldX1-newX1, [173D]-=delta,
// [1535]-=delta, [19BD]=0. ax!=0 (left): X0=(X0|0xF)+1, delta=new-old,
// [173D]+=delta, [155D]+=delta, [19BD]=0.
static void v2_vm_xsnap_1592d(V2VM& vm, uint16_t di, uint16_t ax) {
    ObjRef self{vm, di};
    if (ax == 0) {
        uint16_t x_end = self.bbox_x1();
        uint16_t snapped = (uint16_t)((x_end & 0xFFF0) - 1);
        self.bbox_x1(snapped);
        uint16_t delta = (uint16_t)(x_end - snapped);
        self.world_x((uint16_t)(self.world_x() - delta));
        self.bbox_x0((uint16_t)(self.bbox_x0() - delta));
        self.frac_x(0);
    } else {
        uint16_t x_start = self.bbox_x0();
        uint16_t snapped = (uint16_t)((x_start | 0xF) + 1);
        self.bbox_x0(snapped);
        uint16_t delta = (uint16_t)(snapped - x_start);
        self.world_x((uint16_t)(self.world_x() + delta));
        self.bbox_x1((uint16_t)(self.bbox_x1() + delta));
        self.frac_x(0);
    }
}

// Entry points for loc_159f6:
static bool v2_vm_tile_search_right_159df(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    return v2_vm_tile_scan_x_159f6(vm, filter_si, obj_di, vm.obj_at(obj_di).bbox_x1() + 1);
}
[[maybe_unused]] static bool v2_vm_tile_search_x_159df_at(V2VM& vm, uint16_t filter_si, uint16_t obj_di, uint16_t x) {
    return v2_vm_tile_scan_x_159f6(vm, filter_si, obj_di, x);
}

// loc_15dfd: X-axis object search core (common for sub_15df2 and sub_15de5). It begins at the store of the probe
// (5DFD mov ds:36h, si) — ds:34h has the filter from the entry.
static bool v2_vm_obj_scan_x_15dfd(V2VM& vm, uint16_t filter_si, uint16_t obj_di, uint16_t x_search) {
    vm.ds_write(DS_SCRATCH_36, x_search);
    uint16_t table_end = vm.g.obj_count();
    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        if (vm.g.obj_at(si).code_seg() == 0) continue;
        if (si == vm.g.cur_obj()) continue;
        vm.ds_write(DS_SCRATCH_3A, si);
        uint8_t obj_type = (uint8_t)vm.g.obj_at(si).type_id();
        uint16_t flt = filter_si;
        bool match = false;
        while (true) {
            uint8_t fval = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (obj_type < fval) break;
            if (obj_type == fval) { match = true; break; }
            flt++;
        }
        if (!match) continue;
        // X bounds: x_search >= target.X_start AND x_search - 1 < target.X_end
        if ((int16_t)x_search < (int16_t)vm.g.obj_at(si).bbox_x0()) continue;
        if ((int16_t)(x_search - 1) >= (int16_t)vm.g.obj_at(si).bbox_x1()) continue;
        // Y bounds: self adjusted Y range overlaps target Y range
        // self.Y_end - self.vel_Y >= target.Y_start
        int16_t self_y_end_adj = (int16_t)vm.obj_at(obj_di).bbox_y1() - (int16_t)vm.obj_at(obj_di).vel_y();
        if (self_y_end_adj < (int16_t)vm.g.obj_at(si).bbox_y0()) continue;
        // self.Y_start - self.vel_Y <= target.Y_end (equal counts as match)
        int16_t self_y_start_adj = (int16_t)vm.obj_at(obj_di).bbox_y0() - (int16_t)vm.obj_at(obj_di).vel_y();
        int16_t target_y_end = (int16_t)vm.g.obj_at(si).bbox_y1();
        if (self_y_start_adj > target_y_end) continue; // jz passes, jge skips
        // Found!
        vm.ds_write(DS_SEARCH_RES_TYPE, vm.g.obj_at(si).type_id());
        vm.ds_write(DS_SEARCH_RES_SLOT, si);
        return true;
    }
    return false;
}

// sub_15de5/sub_15df2 wrappers: the two entries of the search. ds:34h takes the filter first, then the probe X is
// read from the object's own column (5DE7 before 5DEB, 5DF4 before 5DF8) and the core stores it into ds:36h.
bool v2_vm_obj_search_left_15de5(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_34, filter_si);                                                             // 5DE7 mov ds:34h, si
    return v2_vm_obj_scan_x_15dfd(vm, filter_si, obj_di, vm.obj_at(obj_di).bbox_x0() - 1);    // 5DEB mov si, [di+1535h] / 5DEF dec si
}
bool v2_vm_obj_search_right_15df2(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_34, filter_si);                                                             // 5DF4 mov ds:34h, si
    return v2_vm_obj_scan_x_15dfd(vm, filter_si, obj_di, vm.obj_at(obj_di).bbox_x1() + 1);    // 5DF8 mov si, [di+155Dh] / 5DFC inc si
}

// sub_158b9: animation load using X-axis search paths (X_end + 1).
void v2_vm_probe_right_158b9(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    bool found = v2_vm_tile_search_right_159df(vm, filter_si, obj_di);
    if (found) {
        vm.carry = true;
        return;
    }
    vm.carry = v2_vm_obj_search_right_15df2(vm, filter_si, obj_di);
}

// sub_158c8: animation load using Y_start-1 search paths.
// ds:0x3B4 = 0xFFFF; call sub_15a57 (tile search Y_start-1);
// if carry → return; call sub_15fb1 (obj search Y_start-1); return carry.
void v2_vm_probe_up_158c8(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    bool found_a = v2_vm_tile_search_up_15a57(vm, filter_si, obj_di);
    if (found_a) {
        vm.carry = true;
        return;
    }
    vm.carry = v2_vm_obj_search_up_15fb1(vm, filter_si, obj_di);
}

// sub_158d7: animation load function. Sets carry based on search results.
void v2_vm_probe_down_158d7(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
// V2-158d7 spam — commented (599 lines/run)
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    bool found_a = v2_vm_tile_search_down_15a70(vm, filter_si, obj_di);
    if (found_a) {
        vm.carry = true;
        return;
    }
    bool found_b = v2_vm_obj_search_down_15fbe(vm, filter_si, obj_di);
    vm.carry = found_b;
}

// Animation load opcodes: read 1 byte (anim index), call sub_158d7, dispatch via off_30C8E.
// sub_158d7 sets carry flag. off_30C8E entries use carry for conditional branching.
// off_30C8E[0] = loc_144e9: no carry → skip 2, carry → jump
// off_30C8E[2] = loc_144f3: carry → skip 2, no carry → jump

// 0x1F (sub_14469): Animation load + off_30C8E[0] dispatch. 1 byte.
void v2_vm_op_1F_j_probe_down(V2VM& vm) {
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig: MOV di,ds:42h; 159xx/15dxx scans PUSH/POP-clean
    v2_vm_probe_down_158d7(vm, anim_idx, di);
    // off_30C8E[0] = loc_144e9: no carry → skip 2, carry → jump
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(0); // runtime read
    if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 0);
    }
}

// 0xC2 (sub_151b8): Player-proximity search + off_30C8E[0]. 1 byte.
// Saves ds:0x372, sets to 6 (search only player objects 0-5).
// NOT flipped → sub_15df2, flipped → sub_15de5.
void v2_vm_op_C2_j_scan_side_vik(V2VM& vm) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved_372 = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6); // limit search to players
    uint16_t si_obj = vm.global_r(DS_CUR_OBJ);
    bool flipped = vm.obj_at(si_obj).flags() & OBJF_HFLIP;
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    bool found;
    if (!flipped) {
        // sub_15df2: x_search = [di+0x155D] + 1
        found = v2_vm_obj_search_right_15df2(vm, anim_idx, di);
    } else {
        // sub_15de5: x_search = [di+0x1535] - 1
        found = v2_vm_obj_search_left_15de5(vm, anim_idx, di);
    }
    vm.carry = found;
    vm.ds_write(DS_OBJ_COUNT, saved_372); // restore
    // off_30C8E[0]
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(0);
    if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 0);
    }
}

// 0x1E (sub_1444f): Anim load via sub_158c8 (Y-search variant) + off_30C8E[0]. 1 byte.
// orig sub_1444f → loc_14455 → CALL sub_158c8 → JMP off_30C8E[0].
void v2_vm_op_1E_j_probe_up0(V2VM& vm) {
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig: MOV di,ds:42h; 159xx/15dxx scans PUSH/POP-clean
    v2_vm_probe_up_158c8(vm, anim_idx, di);
    // off_30C8E[0]
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(0);
    if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 0);
    }
}

// 0x20 (sub_144a9): Anim load + off_30C8E[0]. 1 byte. Mirror of op_21:
// flag 0x40 NOT set → sub_158aa (X_start-1), flag 0x40 SET → sub_158b9 (X_end+1).
// orig sub_144a9 → loc_144af → if [si+1585]&0x40 → loc_14495 (sub_158b9 path),
// else loc_144bb (sub_158aa path).
void v2_vm_op_20_j_probe_lr(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    bool flipped = vm.obj_at(si).flags() & OBJF_HFLIP;
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    if (!flipped) {
        v2_vm_probe_left_158aa(vm, anim_idx, di);
    } else {
        v2_vm_probe_right_158b9(vm, anim_idx, di);
    }
    // off_30C8E[0]
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(0);
    if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 0);
    }
}

// 0x21 (sub_14483): Anim load + off_30C8E[0]. 1 byte.
// NOT flipped → sub_158b9, flipped → sub_158aa.
void v2_vm_op_21_j_probe_rl(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    bool flipped = vm.obj_at(si).flags() & OBJF_HFLIP;
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    if (!flipped) {
        v2_vm_probe_right_158b9(vm, anim_idx, di);
    } else {
        v2_vm_probe_left_158aa(vm, anim_idx, di);
    }
    // off_30C8E[0]
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(0);
    if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 0);
    }
}

// 0x23 (sub_1446d): Animation load + off_30C8E[2] dispatch. 1 byte.
// 0x22 (sub_14453): Anim load via sub_158c8 (Y_start-1 paths) + off_30C8E[2]. 1 byte.
void v2_vm_op_22_j_probe_up(V2VM& vm) {
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig: MOV di,ds:42h; 159xx/15dxx scans PUSH/POP-clean
    v2_vm_probe_up_158c8(vm, anim_idx, di);
    // off_30C8E[si=2]: carry → skip 2, no carry → jump
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(1);
    if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 1);   // orig: JMP off_30C8E[si], si=2 BYTE offset = word[1]
    }
}

// 0x31 (sub_144d3): PUSH 2; byte filter; CALL sub_158E6 (flip-aware
// single-point X search: sub_15ac4 tile + sub_1603e obj) + off_30C8E[2].
// NOT the sub_158d7 (Y_end+1) family — the scratch protocol differs
// (0x36=X±1, 0x38=Y_end+1 vs 0x36=Y_end+1), caught by the class-B
// channel-data sweep.
void v2_vm_op_31_j_probe_front2(V2VM& vm) {
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig: MOV di,ds:42h; 159xx/15dxx scans PUSH/POP-clean
    v2_vm_probe_front_158e6(vm, anim_idx, di);
    // off_30C8E[si=2] = loc_144f3: carry → skip 2, no carry → jump
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(1);
    if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 1);   // orig: JMP off_30C8E[si], si=2 BYTE offset = word[1]
    }
}

void v2_vm_op_23_j_probe_down2(V2VM& vm) {
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig: MOV di,ds:42h; 159xx/15dxx scans PUSH/POP-clean
    v2_vm_probe_down_158d7(vm, anim_idx, di);
    // off_30C8E[si=2] = loc_144f3: carry → skip 2, no carry → jump
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(1); // si=2 → byte offset 2
    if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 1);   // orig: JMP off_30C8E[si], si=2 BYTE offset = word[1]
    }
}

// sub_15972: Y position snap after tile collision (sub_15AFD carry path).
// ax = collision result from sub_15AFD: 0 = plain match, negative = slope (|ax|=adjustment), positive = moved up
// di = object index
static void v2_vm_y_snap_tile_15972(V2VM& vm, int16_t ax, uint16_t di) {
    uint16_t dx;
    v2_probe_y_snap_tile(vm, ax, di);       // object 0: the first 30 snaps
    if (ax == 0) {
        // loc_15984: snap Y_end to tile boundary
        uint16_t y_end = vm.obj_at(di).bbox_y1();
        uint16_t snapped = (y_end & 0xFFF0) - 1;
        vm.obj_at(di).bbox_y1(snapped);
        dx = y_end - snapped;
    } else if (ax < 0) {
        // ax < 0: slope adjustment. dx = ax & 0xFF. Y_end -= dx.
        dx = (uint16_t)(ax & 0xFF);
        vm.obj_at(di).bbox_y1(vm.obj_at(di).bbox_y1() - dx);
    } else {
        // ax > 0: snap Y_start up to next tile boundary
        uint16_t y_start = vm.obj_at(di).bbox_y0();
        uint16_t snapped = (y_start | 0xF) + 1;
        vm.obj_at(di).bbox_y0(snapped);
        dx = y_start - snapped; // negative (wraps as uint16_t)
        vm.obj_at(di).world_y(vm.obj_at(di).world_y() - dx);
        vm.obj_at(di).bbox_y1(vm.obj_at(di).bbox_y1() - dx);
        vm.obj_at(di).frac_y(0);
        return;
    }
    // Common path for ax == 0 and ax < 0
    vm.obj_at(di).world_y(vm.obj_at(di).world_y() - dx);
    vm.obj_at(di).bbox_y0(vm.obj_at(di).bbox_y0() - dx);
    vm.obj_at(di).frac_y(0);
}

static bool v2_vm_collision_check_155d6(V2VM& vm);
// sub_16390 (seg000 eips 0x6390..0x63AB): slope height diff.
// idx = ((tile&0xF)<<4) | (x&0xF); sv = ds:[idx-0x7684] & 0xF;
// return ([di+150D]&0xF) - sv (true difference in AX).
int16_t v2_slope_diff_16390(GameState& g, uint16_t tile_ax, uint16_t x_si, uint16_t di) {
    uint16_t sidx = (uint16_t)(((tile_ax & 0xF) << 4) + (x_si & 0xF));
    uint8_t sv = g.byte((uint16_t)(sidx - 0x7684)) & 0xF;
    return (int16_t)((g.obj_at(di).bbox_y1() & 0xF) - sv);
}

// sub_161a1: bounding box check for sub_1614E. di=self, si=target.
// Returns true (carry) if collision.
static bool v2_vm_bbox_check_161a1(V2VM& vm, uint16_t di, uint16_t si) {
    ObjRef self{vm, di}, target{vm, si};
    // X overlap check
    if ((int16_t)self.bbox_x1() < (int16_t)target.bbox_x0()) return false;
    if ((int16_t)target.bbox_x1() < (int16_t)self.bbox_x0()) return false;

    // Y_end clamped to >= 0
    int16_t y_end = (int16_t)self.bbox_y1();
    if (y_end < 0) y_end = 0;
    vm.ds_write(DS_MODE_WORD, (uint16_t)y_end);             // MOV ds:32h, ax

    // Adjusted Y = Y_end - Y_center + old_Y_center, clamp to > 0
    // Orig 0x61cb-0x61d3: SUB ax,[1765]; ADD ax,[13CD]; JG — flags come from the ADD:
    // its operands are the WRAPPED int16 SUB result and [13CD]; JG tests the TRUE sum
    // of those two operands (SF^OF of the ADD), while AX keeps the wrapped bits.
    int16_t sub16 = (int16_t)(uint16_t)(self.bbox_y1() - self.world_y());
    int32_t add32 = (int32_t)sub16 + (int32_t)(int16_t)self.y_prev();
    uint16_t adj_y = (add32 > 0) ? (uint16_t)add32 : 0;

    // ds:0x34 = min, ds:0x36 = max of (ds32, adj_y)
    if ((int16_t)(uint16_t)adj_y < (int16_t)vm.ds_read(DS_MODE_WORD)) {
        vm.ds_write(DS_SCRATCH_34, (uint16_t)adj_y);          // MOV ds:34h, ax
        vm.ds_write(DS_SCRATCH_36, vm.ds_read(DS_MODE_WORD));         // MOV ds:36h, ax (= ds:32)
    } else {
        vm.ds_write(DS_SCRATCH_36, (uint16_t)adj_y);          // MOV ds:36h, ax
        vm.ds_write(DS_SCRATCH_34, vm.ds_read(DS_MODE_WORD));         // MOV ds:34h, ax (= ds:32)
    }
    uint16_t ds34 = vm.ds_read(DS_SCRATCH_34);
    uint16_t ds36 = vm.ds_read(DS_SCRATCH_36);

    // Target's adjusted Y: [si+14E5] - [si+1765] + [si+13CD]
    int16_t target_adj = (int16_t)target.bbox_y0() - (int16_t)target.world_y() + (int16_t)target.y_prev();
    if ((int16_t)target_adj < (int16_t)target.bbox_y0()) {
        // target_adj < target.Y_start: orig loc_161f2 — MOV ds:32h, ax (= target_adj) at eip 0x6204.
        vm.ds_write(DS_MODE_WORD, (uint16_t)target_adj);
        // check ds:0x36 >= target_adj AND target.Y_start >= ds:0x34
        if ((int16_t)ds36 < target_adj) return false;
        if ((int16_t)target.bbox_y0() < (int16_t)ds34) return false;
    } else {
        // target_adj >= target.Y_start: orig loc_1621c — MOV ds:32h, ax where AX is still
        // target_adj at the JGE entry (computed at eips 0x61F2-0x61FA, before the cmp/jge).
        vm.ds_write(DS_MODE_WORD, (uint16_t)target_adj);
        // check ds:0x36 >= target.Y_start AND target_adj >= ds:0x34
        if ((int16_t)ds36 < (int16_t)target.bbox_y0()) return false;
        if ((int16_t)target_adj < (int16_t)ds34) return false;
    }
    return true;
}

// sub_1614E: object collision detection for sub_1584e.
// Scans objects for type match + Y velocity comparison + sub_161a1 bounding box.
static bool v2_vm_obj_coll_scan_1614e(V2VM& vm, uint16_t filter_si, uint16_t obj_di) {
    vm.ds_write(DS_SCRATCH_3A, filter_si);
    ObjRef self{vm, obj_di};
    uint16_t table_end = vm.g.obj_count();
    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        ObjMem cand{vm.g, si};
        if (cand.code_seg() == 0) continue;
        if (si == vm.g.cur_obj()) continue;
        vm.ds_write(DS_SCRATCH_38, si);
        uint8_t obj_type = (uint8_t)cand.type_id();
        // Filter match
        uint16_t flt = filter_si;
        bool match = false;
        while (true) {
            uint8_t fv = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (obj_type < fv) break;
            if (obj_type == fv) { match = true; break; }
            flt++;
        }
        if (!match) continue;
        // Y velocity check: self.vel_Y - target.vel_Y
        // Orig 0x6181: SUB ax,[si+196D]; JZ skip; JL skip — JL is SF^OF of the SUB,
        // i.e. the sign of the TRUE 32-bit difference (not the truncated int16).
        int32_t vel_diff = (int32_t)(int16_t)self.vel_y() - (int32_t)(int16_t)cand.vel_y();
        if (vel_diff <= 0) continue; // JZ (ZF: wrapped==0 ⇔ diff==0 in ±65534) or JL (true sign) → skip
        // sub_161a1: bounding box check
        if (v2_vm_bbox_check_161a1(vm, obj_di, si)) {
            // Found! ax = 0, STC
            return true;
        }
    }
    return false;
}

// sub_15DA8: Y position snap after object collision.
// ax = direction (0 = moved down, !0 = moved up). si = partner, di = self.
static void v2_vm_y_snap_obj_15da8(V2VM& vm, int16_t ax_dir, uint16_t si_partner, uint16_t di) {
    uint16_t dx;
    v2_probe_y_snap_obj(vm, ax_dir, si_partner, di);   // object 0: the first 30 snaps
    ObjRef self{vm, di}, partner{vm, si_partner};
    if (ax_dir == 0) {
        // Moved down: snap up. dx = self.Y_end - partner.Y_start + 1
        dx = self.bbox_y1() - partner.bbox_y0() + 1;
        self.world_y(self.world_y() - dx);
        self.bbox_y0(self.bbox_y0() - dx);
        self.bbox_y1(self.bbox_y1() - dx);
    } else {
        // Moved up: snap down. dx = partner.Y_end - self.Y_start + 1
        dx = partner.bbox_y1() - self.bbox_y0() + 1;
        self.world_y(self.world_y() + dx);
        self.bbox_y0(self.bbox_y0() + dx);
        self.bbox_y1(self.bbox_y1() + dx);
    }
    self.frac_y(0);
}

// sub_15d6b: X position snap for sub_15788 (object collision from sub_15c37).
// ax = direction (0 = moved right, !0 = moved left). si = partner, di = self.
static void v2_vm_x_snap_obj_15d6b(V2VM& vm, int16_t ax_dir, uint16_t si_partner, uint16_t di) {
    uint16_t dx;
    ObjRef self{vm, di}, partner{vm, si_partner};
    if (ax_dir == 0) {
        // Moved right: snap self left. dx = self.X_end - partner.X_start + 1
        dx = self.bbox_x1() - partner.bbox_x0() + 1;
        self.world_x(self.world_x() - dx);
        self.bbox_x0(self.bbox_x0() - dx);
        self.bbox_x1(self.bbox_x1() - dx);
    } else {
        // Moved left: snap self right. dx = partner.X_end - self.X_start + 1
        dx = partner.bbox_x1() - self.bbox_x0() + 1;
        self.world_x(self.world_x() + dx);
        self.bbox_x0(self.bbox_x0() + dx);
        self.bbox_x1(self.bbox_x1() + dx);
    }
    self.frac_x(0); // clear X fractional accumulator
}

// sub_15afd (seg000 0x5afd-0x5c36): downward tile collision. si=filter, di=object.
// Returns CF; out_tile_ax = AX at the STC exits (slope paths: 0x8000|snap value
// via loc_15bab; horizontal-scan match: 0 via loc_15c20). DS writes: 0x6C/0x6E
// (only past the y_moved gate), 0x3A + 0x32 (slope probe), 0x36/0x38 (horizontal
// walk), [di+0x150D] pushed+restored around the slope probe.
// Orig does NOT write ds:0x34 — only ds:0x6C (filter) and ds:0x6E (di).
// (sub_15911, the Y-tile check for BOTH directions, has its own writers via loc_15a7d/64; not here.)
static bool v2_vm_tile_coll_down_15afd(V2VM& vm, uint16_t filter_si, uint16_t di, int16_t& out_tile_ax) {
    bool tile_found = false;
    int16_t tile_ax = 0; // result for sub_15972

    // Orig sub_15afd 0x5b01: SUB ax,[13CD]; JZ ret; JGE continue — continue iff the
    // TRUE difference (SF^OF of the SUB) is > 0, not the truncated int16.
    ObjRef self0{vm, di};
    int32_t y_moved = (int32_t)(int16_t)self0.world_y() - (int32_t)(int16_t)self0.y_prev();
    if (y_moved > 0) {
        vm.ds_write(DS_TEXT_COL, filter_si);
        vm.ds_write(DS_TEXT_ROW, di);

        // Scan filter for slope type
        uint16_t flt = filter_si;
        uint8_t filt_val;
        while (true) {
            filt_val = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (filt_val == 0xFF || filt_val >= MapCell::SLOPE) break;
            flt++;
        }

        if (filt_val >= MapCell::SLOPE && filt_val != 0xFF) {
            uint16_t obj_x = self0.world_x();
            int16_t adj_y = (int16_t)((int16_t)self0.y_prev() - (int16_t)self0.world_y() + (int16_t)self0.bbox_y1());
            uint16_t tt = MapCell{v2_vm_tile_read_141ba(vm, obj_x >> 4, (uint16_t)adj_y >> 4)}.cls();
            if (tt >= MapCell::SLOPE) {
                vm.ds_write(DS_SCRATCH_3A, tt);
                di = vm.ds_read(DS_TEXT_ROW);
                ObjRef selfA{vm, di};
                uint16_t cur_y_end = selfA.bbox_y1();
                uint16_t tt2 = MapCell{v2_vm_tile_read_141ba(vm, obj_x >> 4, cur_y_end >> 4)}.cls();
                if (tt2 < MapCell::SLOPE) {
                    uint16_t saved = cur_y_end;
                    uint16_t temp = (tt2 & 0xFFF0) - 1;
                    selfA.bbox_y1(temp);
                    uint16_t slope_tt = vm.ds_read(DS_SCRATCH_3A);
                    int16_t sr = v2_slope_diff_16390(vm.g, slope_tt, obj_x, (uint16_t)vm.obj);
                    if (sr >= 0) {
                        // Orig eip 0x5B72: MOV ds:32h, ax (=sr from sub_16390) — used at eip 0x5B7D ADD ax, ds:32h.
                        vm.ds_write(DS_MODE_WORD, (uint16_t)sr);
                        selfA.bbox_y1(saved);
                        tile_ax = (int16_t)((uint16_t)((saved & 0xF) + (uint16_t)sr + 1) | 0x8000);
                        tile_found = true;
                    } else {
                        // Orig loc_15b84: just POP into [di+150Dh] — restore saved.
                        selfA.bbox_y1(saved);
                    }
                }
            }
        }

        // loc_15b88 is reached ONLY from inside loc_15b2a (slope filter found path).
        // Orig SKIPS loc_15b88 when filter scan finds 0xFF (jmps directly to loc_15bb8).
        // Therefore guard on slope filter actually being found.
        bool slope_filter_found = (filt_val >= MapCell::SLOPE && filt_val != 0xFF);
        // skip_horizontal: orig at loc_15b88 with tt3>=0x30 AND sr<0 jumps to loc_15c2d
        // (CLC RET, no horizontal scan, no sub_1614e via carry — caller IS still
        // sub_1584e which on no-carry calls sub_1614e regardless).
        // So orig sr<0 path STILL runs sub_1614e but skips horizontal scan.
        bool skip_horizontal = false;
        if (!tile_found && slope_filter_found) {
            // loc_15b88: check slope at current position
            di = vm.ds_read(DS_TEXT_ROW);
            ObjRef selfB{vm, di};
            uint16_t obj_x = selfB.world_x();
            uint16_t cur_y = selfB.bbox_y1();
            uint16_t tt3 = MapCell{v2_vm_tile_read_141ba(vm, obj_x >> 4, cur_y >> 4)}.cls();
            if (tt3 >= MapCell::SLOPE) {
                int16_t sr = v2_slope_diff_16390(vm.g, tt3, obj_x, di);
                if (sr >= 0) { tile_ax = (int16_t)((uint16_t)sr | 0x8000); tile_found = true;
                } else {
                    // orig eip 0x5BA8: jmp loc_15c2d → CLC RET, skipping horizontal scan
                    skip_horizontal = true;
                }
            }
            // tt3 < 0x30: orig falls through to loc_15bb8 (horizontal scan)
        }

        if (!tile_found && !skip_horizontal) {
            // loc_15bb8: horizontal tile scan
            di = vm.ds_read(DS_TEXT_ROW);
            ObjRef selfC{vm, di};
            filter_si = vm.ds_read(DS_TEXT_COL);
            uint16_t ye = selfC.bbox_y1();
            uint16_t old_ye = (uint16_t)((int16_t)ye - (int16_t)selfC.world_y() + (int16_t)selfC.y_prev());
            if ((old_ye & 0xFFF0) != (ye & 0xFFF0)) {
                uint16_t xe = selfC.bbox_x1();
                vm.ds_write(DS_SCRATCH_36, ye); vm.ds_write(DS_SCRATCH_38, xe);
                for (uint16_t s = selfC.bbox_x0(); ; ) {
                    uint8_t al = (uint8_t)MapCell{v2_vm_tile_read_141ba(vm, s >> 4, vm.ds_read(DS_SCRATCH_36) >> 4)}.cls();
                    bool advance = false;
                    if (al >= MapCell::SLOPE) {
                        // orig loc_15bf0: if slope (>= 0x30), JGE loc_15c0b — SKIP slope, continue scan.
                        // Slope adjustment is NOT applied in horizontal scan.
                        advance = true;
                    } else {
                        // Filter scan (loc_15c00): cmp al with each filter byte until match or above.
                        uint16_t f = filter_si; bool m = false; bool below = false;
                        while (true) {
                            uint8_t fv = vm.g.byte((uint16_t)(f - LUT_SCAN_FILTER));
                            // JB (al < fv) → loc_15c0b (advance)
                            if (al < fv) { below = true; break; }
                            // JZ (al == fv) → loc_15c20 (match)
                            if (al == fv) { m = true; break; }
                            f++;
                        }
                        if (m) { tile_ax = 0; tile_found = true; break; }
                        // below or fall through: advance
                        (void)below;
                        advance = true;
                    }
                    if (advance) {
                        // loc_15c0b: cmp si, ds:38 (X_end)
                        if (s == xe) break; // jz loc_15c2d (CLC return)
                        s += 0x10;
                        // cmp si, ds:38; jl loc_15bf0 → continue
                        // else: si = ds:38 (clamp); jmp loc_15bf0
                        if ((int16_t)s >= (int16_t)xe) s = xe;
                        continue;
                    }
                }
            }
        }
    }
    out_tile_ax = tile_ax;
    return tile_found;
}

// sub_1584e collision check helper — different from sub_155d6!
// All paths consume 1 byte. Returns carry flag (true = collision).
// Path 1 (ds:0x390 > 0): full bounding box check via sub_15AFD etc.
// Path 2 (ds:0x390 < 0): no collision, just consume byte
// Path 3 (ds:0x390 == 0): check bit in [obj+0x13F5] → collision if set
bool v2_vm_collision_1584e_f(V2VM& vm, uint8_t filter);
static bool v2_vm_collision_check_1584e(V2VM& vm) {
    // stream wrapper: every phase branch consumes exactly 1 byte
    uint8_t filter = vm.read_u8();
    return v2_vm_collision_1584e_f(vm, filter);
}
bool v2_vm_collision_1584e_f(V2VM& vm, uint8_t filter) {
    int16_t state = (int16_t)vm.global_r(DS_COLL_PHASE);

    if (state == 0) {
        // loc_15886: INC bx (consumed by the wrapper) + check collision bit
        uint16_t di = vm.global_r(DS_CUR_OBJ);
        vm.di_track = di;   // orig: MOV di,ds:42h
        uint16_t si = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si - LUT_BIT_MASK));
        uint16_t flags = vm.obj_at(di).coll_bits();
        if (flags & mask) {
            return true;   // STC — collision
        }
        return false;      // CLC — no collision
    }

    if (state < 0) {
        // loc_15883: INC bx (consumed by the wrapper) + CLC
        return false;
    }

    // state > 0: full collision check path.
    // sub_15AFD (tile) → sub_15972 (snap), or sub_1614E (obj) → sub_15DA8 (snap).
    // Set collision bit if found. ALWAYS returns CLC (false).
    {
        uint16_t di = vm.global_r(DS_CUR_OBJ);
        vm.di_track = di;   // orig 0x585F: MOV di,ds:42h; scans preserve DI
        uint16_t filter_si = (uint16_t)filter;

        // sub_15AFD: downward tile collision (extracted — see v2_vm_tile_coll_down_15afd above).
        int16_t tile_ax = 0; // result for sub_15972
        bool tile_found = v2_vm_tile_coll_down_15afd(vm, filter_si, di, tile_ax);
        di = vm.global_r(DS_CUR_OBJ);
        bool collision_found = false;
        if (tile_found) {
            // sub_15972: Y tile snap
            v2_vm_y_snap_tile_15972(vm, tile_ax, di);
            collision_found = true;
        } else {
            // sub_1614E: object collision check.
            // orig sub_1614e at loc_16179 does `mov si, ds:0x38` before returning CARRY,
            // so SI register = ds:0x38 = matched partner index. sub_15DA8 uses si as partner.
            if (v2_vm_obj_coll_scan_1614e(vm, filter_si, di)) {
                uint16_t partner = vm.ds_read(DS_SCRATCH_38);
                v2_vm_y_snap_obj_15da8(vm, 0, partner, di); // ax=0 for sub_1584e (downward)
                collision_found = true;
            }
        }

        if (collision_found) {
            // loc_15875: set collision bit
            uint16_t si_38e = vm.global_r(DS_COLL_BIT_IDX);
            uint16_t mask = vm.g.word((uint16_t)(si_38e - LUT_BIT_MASK));
            vm.obj_at(di).coll_bits(vm.obj_at(di).coll_bits() | mask);
        }
        return false; // ALWAYS CLC
    }
}

// sub_157eb: UPward collision check (orig — analog sub_1584e but uses sub_15911/sub_15c93).
// Same state-machine: state==0 → check collision bit (return CARRY if set),
// state<0 → INC bx, no carry, state>0 → full check (always CLC).
bool v2_vm_collision_157eb_f(V2VM& vm, uint8_t filter);
static bool v2_vm_collision_check_157eb(V2VM& vm) {
    // stream wrapper: every phase branch consumes exactly 1 byte
    uint8_t filter = vm.read_u8();
    return v2_vm_collision_157eb_f(vm, filter);
}
bool v2_vm_collision_157eb_f(V2VM& vm, uint8_t filter) {
    int16_t state = (int16_t)vm.global_r(DS_COLL_PHASE);
    if (state == 0) {
        // loc_15823: INC bx (consumed by the wrapper) + check collision bit
        uint16_t di = vm.global_r(DS_CUR_OBJ);
        vm.di_track = di;   // orig: MOV di,ds:42h
        uint16_t si = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si - LUT_BIT_MASK));
        if (vm.obj_at(di).coll_bits() & mask) return true;
        return false;
    }
    if (state < 0) {
        // loc_15820: INC bx (consumed by the wrapper) + CLC — DI untouched
        return false;
    }
    // state > 0 (orig sub_157eb body):
    //   mov si, es:[bx]; inc bx; and si, 0xFF; mov di, ds:42
    //   call sub_15911; if carry → sub_15972 + set bit; else call sub_15c93;
    //   if carry → sub_15da8 + set bit; else skip. Returns CLC always.
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig 0x57FC: MOV di,ds:42h; scans preserve DI
    // NOTE: orig sub_157eb does NOT write ds:0x3A — filter is passed via SI register.
    // v2 passes filter as parameter to v2_tile_coll_y_15911 directly. Removed ds_write(0x3A).
    uint16_t out_dir = 0;
    bool collision_found = false;
    if (v2_tile_coll_y_15911(vm, di, (uint16_t)filter, out_dir)) {
        // sub_15972: Y tile snap. AX from sub_15911:
        //   out_dir=1 → cur_y < old_y (moved up)   → orig AX=1 → loc_159a5 snap Y_start UP
        //   out_dir=0 → cur_y > old_y (moved down) → orig AX=0 → loc_15984 snap Y_end DOWN
        v2_vm_y_snap_tile_15972(vm, (int16_t)out_dir, di);
        collision_found = true;
    } else {
        if (v2_yvel_obj_search_15c93(vm, (uint16_t)filter, di, out_dir)) {
            // orig sub_15c93 at loc_15CBE/loc_15CD7 also restores si from ds:0x38 before
            // CARRY return. AX is 0 or 1 (direction). sub_15DA8 uses si=ds:0x38 as partner.
            uint16_t partner = vm.ds_read(DS_SCRATCH_38);
            // AX from sub_15c93: 1 = vel_diff < 0 (moved up), 0 = vel_diff > 0 (moved down).
            // Pass via out_dir to match orig.
            v2_vm_y_snap_obj_15da8(vm, (int16_t)out_dir, partner, di);
            collision_found = true;
        }
    }
    if (collision_found) {
        di = vm.global_r(DS_CUR_OBJ);
        uint16_t si_38e = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si_38e - LUT_BIT_MASK));
        vm.obj_at(di).coll_bits(vm.obj_at(di).coll_bits() | mask);
    }
    return false; // ALWAYS CLC
}

// 0x3C (sub_15838): Collision check via sub_1584e + ds:0x38E increment.
// BOTH paths (collision and no-collision) add 2 to ds:0x38E.
// On collision: call-jump. On no collision: skip 2.
void v2_vm_op_3C_call_1584e_coll_down(V2VM& vm) {
    bool collision = v2_vm_collision_check_1584e(vm);
    // Both paths: ADD ds:38Eh, 2
    vm.ds_write(DS_COLL_BIT_IDX, vm.ds_read(DS_COLL_BIT_IDX) + 2);
    if (!collision) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}

// 0x2C (sub_15f2c): Collision search with type filter + jump. 3 bytes (1 mode + 2 target).
// Searches objects 0,2,4 for matching type + bounds overlap.
// On match: bx = jump target, stores matched obj. On no match: bx += 4 (3 params + 1 extra).
void v2_vm_search_2c_core(V2VM& vm, uint16_t filter_idx, uint16_t jump_target);
void v2_vm_op_2C_search_vik_up(V2VM& vm) {
    uint16_t ax_word = ld16u(vm.es + vm.pc); vm.pc += 1;
    uint16_t filter_idx = ax_word & 0xFF;
    uint16_t jump_target = ld16u(vm.es + vm.pc); vm.pc += 2;
    v2_vm_search_2c_core(vm, filter_idx, jump_target);
}
void v2_vm_search_2c_core(V2VM& vm, uint16_t filter_idx, uint16_t jump_target) {
    // ds:0x3AE = ds:[si+0x14E5] - 1 (self Y - 1)
    uint16_t self_si = vm.global_r(DS_CUR_OBJ);
    vm.ds_write(DS_SEARCH_Y, vm.obj_at(self_si).bbox_y0() - 1);

    vm.ds_write(DS_SEARCH_FILTER, filter_idx);
    vm.ds_write(DS_SEARCH_JUMP, jump_target);

    // Search objects 0, 2, 4
    for (uint16_t si = 0; si < 6; si += 2) {
        if (vm.obj_at(si).code_seg() == 0) continue;  // inactive
        if (si == self_si) continue;                   // skip self

        // Type match via sorted filter table at ds:[(uint16_t)(di - 0x6B34)]
        uint8_t obj_type = (uint8_t)vm.obj_at(si).type_id();
        uint16_t di = filter_idx;
        bool matched = false;
        for (;;) {
            uint8_t filt = vm.g.byte((uint16_t)(di - LUT_SCAN_FILTER));
            if (obj_type < filt) break;     // below range → no match
            if (obj_type == filt) { matched = true; break; }
            di++;  // scan next entry
        }
        vm.di_track = di;   // orig: filter-scan stop position stays in DI
        if (!matched) continue;

        // Y bounds: 3AE >= [si+14E5] AND (3AE-1) < [si+150D]
        uint16_t y_ref = vm.ds_read(DS_SEARCH_Y);
        if (y_ref < vm.obj_at(si).bbox_y0()) continue;
        if ((uint16_t)(y_ref - 1) >= vm.obj_at(si).bbox_y1()) continue;

        // X bounds: [di+155D] >= [si+1535] AND [si+155D] >= [di+1535]
        uint16_t di2 = self_si;
        vm.di_track = di2;  // orig: MOV di,ds:42h before the X bbox
        if (vm.obj_at(di2).bbox_x1() < vm.obj_at(si).bbox_x0()) continue;
        if (vm.obj_at(si).bbox_x1() < vm.obj_at(di2).bbox_x0()) continue;

        // Match found
        vm.ds_write(DS_SEARCH_SI, si);
        vm.obj_at(di2).partner(si);
        vm.obj_at(di2).alt_pc(vm.pc);
        vm.pc = jump_target;
        return;
    }
    // No match — extra INC bx
    vm.pc += 1;
}

// 0x35 (sub_15e91): Collision search ALL objects (not just vikings). 3 bytes + 1 skip on miss.
// Like 0x2C but loop range is 0..ds:0x372 instead of 0..6.
// Verified with seg000 lines 14143-14201.
void v2_vm_search_35_core(V2VM& vm, uint16_t filter_idx, uint16_t jump_target);
void v2_vm_op_35_search_all_up(V2VM& vm) {
    uint16_t ax_word = ld16u(vm.es + vm.pc); vm.pc += 1;
    uint16_t filter_idx = ax_word & 0xFF;
    uint16_t jump_target = ld16u(vm.es + vm.pc); vm.pc += 2;
    v2_vm_search_35_core(vm, filter_idx, jump_target);
}
void v2_vm_search_35_core(V2VM& vm, uint16_t filter_idx, uint16_t jump_target) {
    uint16_t self_si = vm.global_r(DS_CUR_OBJ);
    vm.ds_write(DS_SEARCH_Y, vm.obj_at(self_si).bbox_y0() - 1);

    vm.ds_write(DS_SEARCH_FILTER, filter_idx);
    vm.ds_write(DS_SEARCH_JUMP, jump_target);

    uint16_t max_obj = vm.ds_read(DS_OBJ_COUNT);
    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)max_obj; si += 2) {   // orig do-while (sub_15e91 tail: ADD si,2; CMP si,[372]; JL)
        if (vm.obj_at(si).code_seg() == 0) continue;
        if (si == self_si) continue;

        uint8_t obj_type = (uint8_t)vm.obj_at(si).type_id();
        uint16_t di = filter_idx;
        bool matched = false;
        for (;;) {
            uint8_t filt = vm.g.byte((uint16_t)(di - LUT_SCAN_FILTER));
            if (obj_type < filt) break;       // JB: unsigned below
            if (obj_type == filt) { matched = true; break; }
            di++;
        }
        vm.di_track = di;   // orig: filter-scan stop position stays in DI
        if (!matched) continue;

        // Y bounds: signed JL comparisons (phase-B pilot: ObjRef views)
        ObjRef cand{vm, si};
        int16_t y_ref = (int16_t)vm.ds_read(DS_SEARCH_Y);
        if (y_ref < (int16_t)cand.bbox_y0()) continue;
        if ((int16_t)(uint16_t)(y_ref - 1) < (int16_t)cand.bbox_y1()) continue;

        // X bounds: signed JL comparisons
        ObjRef self{vm, self_si};
        vm.di_track = self.slot;  // orig 0x5EE3: MOV di,ds:42h before the X bbox
        if ((int16_t)self.bbox_x1() < (int16_t)cand.bbox_x0()) continue;
        if ((int16_t)cand.bbox_x1() < (int16_t)self.bbox_x0()) continue;

        // Match found
        vm.ds_write(DS_SEARCH_SI, si);
        self.partner(si);
        self.alt_pc(vm.pc);
        vm.pc = jump_target;
        return;
    }
    vm.pc += 1; // not found: skip 1 extra byte
}

// 0x2D (sub_15f25): Continue collision search from previous match. 0 bytes on miss.
// Resumes search from ds:0x3B0 + 2. On match: jump to ds:0x3AC. On miss: 0 bytes.
void v2_vm_op_2D_search_next_vik(V2VM& vm) {
    // DEC bx (original decrements PC by 1)
    vm.pc -= 1;
    uint16_t self_si = vm.global_r(DS_CUR_OBJ);
    uint16_t start_si = vm.ds_read(DS_SEARCH_SI);
    uint16_t filter_idx = vm.ds_read(DS_SEARCH_FILTER);

    for (uint16_t si = start_si + 2; si < 6; si += 2) {
        if (vm.obj_at(si).code_seg() == 0) continue;
        if (si == self_si) continue;

        uint8_t obj_type = (uint8_t)vm.obj_at(si).type_id();
        uint16_t di = filter_idx;
        bool matched = false;
        for (;;) {
            uint8_t filt = vm.g.byte((uint16_t)(di - LUT_SCAN_FILTER));
            if (obj_type < filt) break;
            if (obj_type == filt) { matched = true; break; }
            di++;
        }
        vm.di_track = di;   // orig: filter-scan stop position stays in DI
        if (!matched) continue;

        uint16_t y_ref = vm.ds_read(DS_SEARCH_Y);
        if (y_ref < vm.obj_at(si).bbox_y0()) continue;
        if ((uint16_t)(y_ref - 1) >= vm.obj_at(si).bbox_y1()) continue;

        uint16_t di2 = self_si;
        vm.di_track = di2;  // orig: MOV di,ds:42h before the X bbox
        if (vm.obj_at(di2).bbox_x1() < vm.obj_at(si).bbox_x0()) continue;
        if (vm.obj_at(si).bbox_x1() < vm.obj_at(di2).bbox_x0()) continue;

        vm.ds_write(DS_SEARCH_SI, si);
        vm.obj_at(di2).partner(si);
        vm.obj_at(di2).alt_pc(vm.pc);  // bx = B-1
        vm.pc = vm.ds_read(DS_SEARCH_JUMP);
        return;
    }
    // No match — INC bx restores PC
    vm.pc += 1;
}

// Helper: collision search loop (shared by 0xD0, 0xD1, 0x35, 0x36).
// Iterates objects from si_start, checks type/bounds match, sets ds:0x3B0/0x1995/0x137D.
static void v2_vm_collision_search_loop(V2VM& vm, uint16_t si_start) {
    uint16_t table_end = vm.global_r(DS_OBJ_COUNT);
    uint16_t di = vm.global_r(DS_CUR_OBJ);

    for (uint16_t si = si_start + 2; (int16_t)si < (int16_t)table_end; si += 2) {
        if (vm.obj_at(si).code_seg() == 0) continue;
        if (si == di) continue;
        // Type match
        uint8_t obj_type = (uint8_t)vm.obj_at(si).type_id();
        uint16_t flt = vm.ds_read(DS_SEARCH_FILTER);
        bool match = false;
        while (true) {
            uint8_t fval = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (obj_type < fval) break;
            if (obj_type == fval) { match = true; break; }
            flt++;
        }
        if (!match) continue;
        // Bounds check
        if ((int16_t)vm.ds_read(DS_SEARCH_Y) < (int16_t)vm.obj_at(si).bbox_y0()) continue;
        if ((int16_t)(vm.ds_read(DS_SEARCH_Y) - 1) < (int16_t)vm.obj_at(si).bbox_y1()) continue;
        if ((int16_t)vm.obj_at(di).bbox_x1() < (int16_t)vm.obj_at(si).bbox_x0()) continue;
        if ((int16_t)vm.obj_at(si).bbox_x1() < (int16_t)vm.obj_at(di).bbox_x0()) continue;
        // Match found
        vm.ds_write(DS_SEARCH_SI, si);
        vm.obj_at(di).partner(si);
        vm.obj_at(di).alt_pc(vm.pc);
        vm.pc = vm.ds_read(DS_SEARCH_JUMP);
        return;
    }
    // No match: INC bx (extra byte consumed — original has INC bx after loop exit)
    vm.pc += 1;
}

// 0xD0 (sub_15e7c): Collision search. 3 bytes consumed (1 filter + 2 target addr).
// Sets up ds:0x3AE (Y bound), ds:0x3AA (filter), ds:0x3AC (jump target), then searches.
void v2_vm_op_D0_j_search_vik_d0(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    vm.ds_write(DS_SEARCH_Y, vm.obj_at(si).bbox_y1() + 1);
    // Read 1 byte filter → ds:0x3AA
    uint8_t filter = vm.read_u8();
    vm.ds_write(DS_SEARCH_FILTER, filter);
    // Read 2 bytes jump target → ds:0x3AC
    uint16_t target = vm.read_u16();
    vm.ds_write(DS_SEARCH_JUMP, target);
    // Search from si=0
    v2_vm_collision_search_loop(vm, 0xFFFE); // -2 so first iteration = 0
}

// 0xD1 (sub_15f17): Vikings-only collision search (unsigned comparisons). 3 bytes.
// DIFFERENT from D0: loop limit si<6 (3 vikings only), unsigned JB/JNB for Y bounds,
// inverted second Y check (JNB = skip if >=, NOT JL = skip if <).
void v2_vm_search_d1_core(V2VM& vm, uint16_t filter, uint16_t target);
void v2_vm_op_D1_search_vik_down(V2VM& vm) {
    uint8_t filter = vm.read_u8();
    uint16_t target = vm.read_u16();
    v2_vm_search_d1_core(vm, filter, target);
}
void v2_vm_search_d1_core(V2VM& vm, uint16_t filter, uint16_t target) {
    uint16_t si_self = vm.global_r(DS_CUR_OBJ);
    vm.ds_write(DS_SEARCH_Y, vm.obj_at(si_self).bbox_y1() + 1);
    vm.ds_write(DS_SEARCH_FILTER, filter);
    vm.ds_write(DS_SEARCH_JUMP, target);
    // D1 search loop: vikings only (si<6), unsigned comparisons
    for (uint16_t si = 0; si < 6; si += 2) {
        if (vm.obj_at(si).code_seg() == 0) continue;
        if (si == si_self) continue;
        // Type match (same as D0)
        uint8_t obj_type = (uint8_t)vm.obj_at(si).type_id();
        uint16_t flt = vm.ds_read(DS_SEARCH_FILTER);
        bool match = false;
        while (true) {
            uint8_t fval = vm.g.byte((uint16_t)(flt - LUT_SCAN_FILTER));
            if (obj_type < fval) break;  // JB (unsigned)
            if (obj_type == fval) { match = true; break; }
            flt++;
        }
        if (!match) continue;
        // Y bounds: unsigned, inverted second check
        uint16_t y_ref = vm.ds_read(DS_SEARCH_Y);
        if (y_ref < vm.obj_at(si).bbox_y0()) continue;  // JB: unsigned <
        if ((uint16_t)(y_ref - 1) >= vm.obj_at(si).bbox_y1()) continue;  // JNB: unsigned >=
        // X bounds: unsigned
        if (vm.obj_at(si_self).bbox_x1() < vm.obj_at(si).bbox_x0()) continue;  // JB
        if (vm.obj_at(si).bbox_x1() < vm.obj_at(si_self).bbox_x0()) continue;  // JB
        // Match found
        vm.ds_write(DS_SEARCH_SI, si);
        vm.obj_at(si_self).partner(si);
        vm.obj_at(si_self).alt_pc(vm.pc);
        vm.pc = vm.ds_read(DS_SEARCH_JUMP);
        return;
    }
    // No match: INC bx (skip 1 extra byte)
    vm.pc += 1;
}

// sub_163ac: Tile type check for platform detection. 0 bytes. Sets carry.
// sub_163ac: Exact tile check chain. 3 sub_14199 calls with conditional logic.
bool v2_vm_platform_check_163ac(V2VM& vm) {
    uint16_t obj = vm.global_r(DS_CUR_OBJ);
    uint16_t si_x;
    if (!(vm.obj_at(obj).flags() & OBJF_HFLIP)) {
        si_x = vm.obj_at(obj).world_x() + 0x10;
    } else {
        si_x = vm.obj_at(obj).world_x() - 0x10;
    }
    uint16_t di_y = vm.obj_at(obj).bbox_y1();

    // Helper: tile type at (si, di) via sub_14199
    auto tile_type_at = [&](uint16_t sx, uint16_t dy) -> uint16_t {
        return MapCell{v2_vm_tile_read_141ba(vm, sx >> 4, dy >> 4)}.cls();
    };

    // Check 1: tile at (si_x, di_y)
    // (sub_14199 is PUSH si,di balanced; the orig DI register follows the
    //  local di variable through the branches — tracked below.)
    uint16_t ax = tile_type_at(si_x, di_y);
    vm.di_track = di_y;
    if (ax >= MapCell::SLOPE) return true; // carry

    if (ax == 1) {
        // Type 1: check tile above (di_y - 0x10)
        ax = tile_type_at(si_x, (uint16_t)(di_y - 0x10));
        vm.di_track = (uint16_t)(di_y - 0x10);
        if (ax >= MapCell::SLOPE) return true;
        if (ax == 0 || ax == 0x0C || ax == 3) return true;
        // Fall through to check 2
    }

    // Check 2: tile at original X position (si from obj+0x173D, NOT si_x)
    // Original reloads: di = ds:0x42; di = ds:[di+0x150D]; si preserved from check 1
    uint16_t di_y2 = vm.ds_read(vm.global_r(DS_CUR_OBJ) + OBJ_BBOX_Y1);
    ax = tile_type_at(si_x, di_y2);
    vm.di_track = di_y2;
    if (ax == 0 || ax == 0x0C || ax == 3) {
        // Check 3: tile below (di_y2 + 0x10)
        ax = tile_type_at(si_x, (uint16_t)(di_y2 + 0x10));
        vm.di_track = (uint16_t)(di_y2 + 0x10);
        if (ax >= MapCell::SLOPE) return true;
        if (ax == 1 || ax == 5 || ax == 0x20 || ax == 4 || ax == 2) return true;
        return false; // no carry
    }
    return false; // no carry
}

// 0x4E (sub_144fd): sub_163ac tile check + off_30C8E[0]. 0 bytes.
void v2_vm_op_4E_j_not_platform0(V2VM& vm) {
    vm.carry = v2_vm_platform_check_163ac(vm);
    // off_30C8E[0] = loc_144e9: no carry → skip 2, carry → jump
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(0);
    if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 0);
    }
}

// 0x2E (sub_1522c): The screen shake along x: the word's low byte to DS_SHAKE_SRC_X, DS_SHAKE_X = 0,
// (word >> 7) & 0x1FE to DS_SHAKE_GATE_X. 2 bytes consumed.
void v2_vm_op_2E_shake_x(V2VM& vm) {
    uint16_t word = vm.read_u16();
    vm.ds_write(DS_SHAKE_SRC_X, word & 0xFF);
    vm.ds_write(DS_SHAKE_X, 0);
    vm.ds_write(DS_SHAKE_GATE_X, (word >> 7) & 0x1FE);
}

// 0xBF (sub_1515c): vikings sub_15fb1 + off_30C8E[0]. 1 byte.
// Verified: seg000 lines 11895-11923. push 0, jmp loc_15162 (shared with 0xC3 but off_30C8E[0]).
void v2_vm_op_BF_j_scan_up_vik(V2VM& vm) {
    vm.ds_write(DS_SEARCH_RES_SLOT, 0xFFFF);
    uint16_t saved = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    uint8_t filter = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.si_track = filter;   // orig si=byte; 15fb1 is PUSH si,di balanced
    vm.di_track = di;
    vm.carry = v2_vm_obj_search_up_15fb1(vm, filter, di);
    vm.ds_write(DS_OBJ_COUNT, saved);
    // off_30C8E[0]: carry → jump, !carry → skip 2
    if (vm.carry) { uint16_t t = ld16u(vm.es + vm.pc); vm.pc = t; } else { vm.pc += 2; }
}

// 0x36 (sub_15e8a): Search objects for collision match starting from ds:0x3B0.
// DEC bx first. If match found: save bx to alt_pc, set ds:0x1995=matched obj, jump to ds:0x3AC.
// If no match: INC bx (net 0 bytes).
void v2_vm_op_36_search_next_all(V2VM& vm) {
    vm.pc -= 1; // DEC bx
    uint16_t si = vm.ds_read(DS_SEARCH_SI);
    uint16_t table_end = vm.global_r(DS_OBJ_COUNT);
    uint16_t di = vm.global_r(DS_CUR_OBJ);

    for (si += 2; (int16_t)si < (int16_t)table_end; si += 2) {
        if (vm.obj_at(si).code_seg() == 0) continue;
        if (si == di) continue;
        // Type match: compare ds:[si+0x17DD] with filter table at ds:0x3AA
        uint16_t obj_type = vm.obj_at(si).type_id();
        uint16_t filter_idx = vm.ds_read(DS_SEARCH_FILTER);
        // Search filter table
        bool type_match = false;
        while (true) {
            uint8_t fval = vm.g.byte((uint16_t)(filter_idx - LUT_SCAN_FILTER));
            if ((uint8_t)obj_type < fval) break;           // below range
            if ((uint8_t)obj_type == fval) { type_match = true; break; }
            filter_idx++;
        }
        if (!type_match) continue;

        // Y bounds check
        int16_t ds_3AE = (int16_t)vm.ds_read(DS_SEARCH_Y);
        if (ds_3AE < (int16_t)vm.obj_at(si).bbox_y0()) continue;
        if (ds_3AE - 1 < (int16_t)vm.obj_at(si).bbox_y1()) {} else continue; // actually: ds_3AE-1 < 150D → skip
        // Wait, re-read: CMP ax, [si+150D]; JL → skip. So if (ds_3AE-1) < [si+150D] → skip

        // Actually let me re-read the comparisons:
        // CMP ax(=ds:3AE), [si+14E5]; JL → skip (ax < y_top → skip)
        // DEC ax; CMP ax, [si+150D]; JL → skip (ax-1 < y_bot → skip, i.e. ax <= y_bot)
        // Hmm no: JL after CMP means skip if ax < operand.
        // So: ds_3AE < [si+0x14E5] → skip; (ds_3AE-1) < [si+0x150D] → skip
        // That doesn't make sense for an overlap test. Let me re-read carefully:
        // CMP ax, [si+14E5h]; JL loc_15f0c → if ax < y_top → no match → continue
        // DEC ax; CMP ax, [si+150Dh]; JL loc_15f0c → if (ax-1) < y_bot → skip...
        // This checks ds:3AE >= [si+14E5] AND (ds:3AE-1) >= [si+150D]
        // Actually that's: ds:3AE >= y_top AND ds:3AE > y_bot (since DEC)
        // Hmm, let me just translate literally:

        // Actually I'll just do it literally without over-thinking:
        // (already checked type match)
        if ((int16_t)vm.ds_read(DS_SEARCH_Y) < (int16_t)vm.obj_at(si).bbox_y0()) continue;
        if ((int16_t)(vm.ds_read(DS_SEARCH_Y) - 1) < (int16_t)vm.obj_at(si).bbox_y1()) continue;

        // X bounds: di=ds:0x42
        if ((int16_t)vm.obj_at(di).bbox_x1() < (int16_t)vm.obj_at(si).bbox_x0()) continue;
        if ((int16_t)vm.obj_at(si).bbox_x1() < (int16_t)vm.obj_at(di).bbox_x0()) continue;

        // Match found!
        vm.ds_write(DS_SEARCH_SI, si);
        vm.obj_at(di).partner(si);
        vm.obj_at(di).alt_pc(vm.pc); // save current PC as alt_pc
        vm.pc = vm.ds_read(DS_SEARCH_JUMP);        // jump to ds:0x3AC
        return;
    }

    // No match: INC bx (restore the DEC we did)
    vm.pc += 1;
}

// 0x37 (sub_155c0): Collision check sub_155d6 (1 byte) + skip/call-jump.
// Like 0x1A but without PUSH/POP ds:0x372 (no temporary limit change).
void v2_vm_op_37_call_155d6_coll(V2VM& vm) {
    bool collision = v2_vm_collision_check_155d6(vm);
    vm.ds_write(DS_COLL_BIT_IDX, vm.ds_read(DS_COLL_BIT_IDX) + 2); // ALWAYS increment
    if (collision) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x25 (sub_14487): Animation load + off_30C8E dispatch. 1 byte + dispatch.
// 0x25 (sub_14487): test flag 0x40 → if NOT set: read filter, call sub_158b9, off_30C8E[2]
//                                     if SET: fall to loc_144bb (different path)
void v2_vm_op_25_j_probe_rl2(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    bool flag40 = vm.obj_at(si).flags() & OBJF_HFLIP;
    uint8_t anim_idx = vm.read_u8();
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig: MOV di,ds:42h; scans PUSH/POP-clean
    if (!flag40) {
        v2_vm_probe_right_158b9(vm, anim_idx, di);
    } else {
        v2_vm_probe_left_158aa(vm, anim_idx, di);
    }
    // off_30C8E[si=2]: carry → skip 2, no carry → jump
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(1);
    if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 1);   // orig: JMP off_30C8E[si], si=2 BYTE offset = word[1]
    }
}

// ============================================================================
// Collision check helper — replicates sub_155d6 (for opcode 0x1A)
// Returns true if collision found (carry set in original).
// Always consumes 1 byte from bytecode.
// ============================================================================
// sub_155d6: Full collision check. ALL paths consume 1 byte.
// 3 paths based on ds:0x390:
//   state == 0 (loc_1566a): check collision BIT in [di+0x13F5] → STC if set
//   state > 0 (loc_15667): CLC always (no collision)
//   state < 0 (loc_155e5): bounding box check, SET collision bit, CLC always
// sub_16235 (eips 0x6235..0x6242): the collided partner goes into the object's table —
// [(di << 4) + ds:38Eh + 1B25h] = si. DI comes back as it was (PUSH/POP).
static void v2_vm_partner_stash_16235(V2VM& vm, uint16_t si, uint16_t di) {
    uint16_t idx = (uint16_t)((uint16_t)(di << 4) + vm.global_r(DS_COLL_BIT_IDX));   // 6236 shl di, 4 / 6239 add di, ds:38Eh
    vm.ds_write((uint16_t)(idx + OBJ_COLL_TABLE), si);                               // 623D mov [di+1B25h], si
}
// sub_16243 (eips 0x6243..0x6250): and comes back from it — ax = [(di << 4) + ds:38Eh + 1B25h].
static uint16_t v2_vm_partner_fetch_16243(V2VM& vm, uint16_t di) {
    uint16_t idx = (uint16_t)((uint16_t)(di << 4) + vm.global_r(DS_COLL_BIT_IDX));   // 6244 shl di, 4 / 6247 add di, ds:38Eh
    return vm.ds_read((uint16_t)(idx + OBJ_COLL_TABLE));                             // 624B mov ax, [di+1B25h]
}

bool v2_vm_collision_155d6_f(V2VM& vm, uint8_t filter);
static bool v2_vm_collision_check_155d6(V2VM& vm) {
    uint8_t filter = vm.read_u8(); // ALL paths consume 1 byte
    return v2_vm_collision_155d6_f(vm, filter);
}
bool v2_vm_collision_155d6_f(V2VM& vm, uint8_t filter) {
    int16_t state = (int16_t)vm.global_r(DS_COLL_PHASE);

    uint16_t di = vm.global_r(DS_CUR_OBJ);
    ObjRef self{vm, di};

    if (state == 0) {
        vm.di_track = di;   // orig 0x566B: MOV di,ds:42h
        // loc_1566a: check if collision bit was previously set
        uint16_t si_38e = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si_38e - LUT_BIT_MASK));
        if (self.coll_bits() & mask) {
            // sub_16243: read collided object from table
            // di_idx = di * 16 + ds:0x38E; ax = ds:[di_idx + 0x1B25]
            self.partner(v2_vm_partner_fetch_16243(vm, di));        // 567D call sub_16243 / 5680 mov [di+1995h], ax
            return true;  // STC → collision (caller does call-jump which saves 0x137D)
        }
        return false;  // CLC → no collision
    }

    if (state > 0) {
        // loc_15667: INC bx already done, CLC
        return false;
    }

    // state < 0 (loc_155e5): bounding box collision check
    vm.di_track = di;   // orig 0x55ED: MOV di,ds:42h (state>0 path leaves DI)
    // Read bounding box of current object → write to DS scratch [34]-[3A]
    uint16_t x_left  = self.bbox_x0();
    vm.ds_write(DS_SCRATCH_34, x_left);                     // MOV ds:34h, ax
    uint16_t x_right = self.bbox_x1();
    vm.ds_write(DS_SCRATCH_36, x_right);                    // MOV ds:36h, ax
    uint16_t y_top   = self.bbox_y0();
    vm.ds_write(DS_SCRATCH_38, y_top);                      // MOV ds:38h, ax
    uint16_t y_bot   = self.bbox_y1();
    vm.ds_write(DS_SCRATCH_3A, y_bot);                      // MOV ds:3Ah, ax

    uint16_t table_end = vm.global_r(DS_OBJ_COUNT);
    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        ObjRef cand{vm, si};
        if (cand.code_seg() == 0) continue;                        // inactive
        if (cand.state_idx() != filter) continue;           // wrong type
        if (si == di) continue;                                    // self
        // Bounding box overlap check (signed comparisons, exact original order)
        if ((int16_t)x_right < (int16_t)cand.bbox_x0()) continue;
        if ((int16_t)cand.bbox_x1() < (int16_t)x_left) continue;
        if ((int16_t)y_bot < (int16_t)cand.bbox_y0()) continue;
        if ((int16_t)cand.bbox_y1() < (int16_t)y_top) continue;

        // Collision found! Set bit in [di+0x13F5]
        uint16_t si_38e = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si_38e - LUT_BIT_MASK));
        self.coll_bits(self.coll_bits() | mask);
        // sub_16235: store collided object in table
        // di_idx = di * 16 + ds:0x38E; ds:[di_idx + 0x1B25] = si
        v2_vm_partner_stash_16235(vm, si, di);                          // 5657 call sub_16235
        return false;  // CLC — collision only recorded via bit
    }
    return false;  // CLC — no collision found
}

// sub_156c0: Full collision check. ALL paths consume 2 bytes.
// Same 2-phase system as sub_155d6 but:
// - Filter is a 2-byte word (not 1 byte)
// - Filter check: TEST [si+0x1625], dx (bit test, not equality)
bool v2_vm_collision_156c0_f(V2VM& vm, uint16_t dx_filter);
static bool v2_vm_collision_check_156c0(V2VM& vm) {
    // stream wrapper: every phase branch consumes exactly 2 bytes
    uint16_t dx_filter = vm.read_u16();
    return v2_vm_collision_156c0_f(vm, dx_filter);
}
bool v2_vm_collision_156c0_f(V2VM& vm, uint16_t dx_filter) {
    int16_t state = (int16_t)vm.global_r(DS_COLL_PHASE);
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    ObjRef self{vm, di};

    if (state == 0) {
        // loc_15754: ADD bx,2 (consumed by the wrapper); check bit in [di+0x13F5]
        vm.di_track = di;   // orig 0x5757: MOV di,ds:42h
        uint16_t si_38e = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si_38e - LUT_BIT_MASK));
        if (self.coll_bits() & mask) {
            // sub_16243: read stored partner from ds:[(di<<4) + ds:38E + 0x1B25],
            // write to ds:[di+0x1995]. Orig eips 0x5769..0x576C.
            self.partner(v2_vm_partner_fetch_16243(vm, di));
            return true;  // STC
        }
        return false;  // CLC
    }

    if (state > 0) {
        // loc_1574f: ADD bx,2 (consumed by the wrapper); CLC
        return false;
    }

    // state < 0 (loc_156cf): full bounding box check, 2-byte filter
    vm.di_track = di;   // orig 0x56D5: MOV di,ds:42h (state>0 path leaves DI)
    uint16_t x_left  = self.bbox_x0();
    uint16_t x_right = self.bbox_x1();
    uint16_t y_top   = self.bbox_y0();
    uint16_t y_bot   = self.bbox_y1();
    // Orig eips 0x56DD/0x56E4/0x56EB/0x56F2: stash bbox into scratch ds:0x34/36/38/3A.
    vm.ds_write(DS_SCRATCH_34, x_left);
    vm.ds_write(DS_SCRATCH_36, x_right);
    vm.ds_write(DS_SCRATCH_38, y_top);
    vm.ds_write(DS_SCRATCH_3A, y_bot);

    uint16_t table_end = vm.global_r(DS_OBJ_COUNT);
    for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        ObjRef cand{vm, si};
        if (cand.code_seg() == 0) continue;
        if (!(cand.class_bits() & dx_filter)) continue;     // TEST, not CMP
        if (si == di) continue;
        if ((int16_t)x_right < (int16_t)cand.bbox_x0()) continue;
        if ((int16_t)cand.bbox_x1() < (int16_t)x_left) continue;
        if ((int16_t)y_bot < (int16_t)cand.bbox_y0()) continue;
        if ((int16_t)cand.bbox_y1() < (int16_t)y_top) continue;

        // Collision: set bit + CLC
        uint16_t si_38e = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si_38e - LUT_BIT_MASK));
        self.coll_bits(self.coll_bits() | mask);
        // sub_16235: stash collided partner at ds:[(di<<4) + ds:38E + 0x1B25].
        // (orig eips 0x573F → 0x6235..0x6242). Missed in original v2 port.
        v2_vm_partner_stash_16235(vm, si, di);
        return false;  // CLC
    }
    return false;  // CLC
}

// sub_15cef / sub_15cf5 (seg000 eips 0x5CEF..0x5D3B): X bbox probe with
// Y-velocity adjustment — the bbox check of the sub_15c37 X-vel search.
// Entry ax = self.X_start (sub_15cef) or self.X_end (sub_15cf5); shared tail
// loc_15cf9. DS write: ds:0x32 = Y-adj scratch, written ONLY after both X
// gates pass (orig eips 0x5D0E / 0x5D27). Returns CF (STC = overlap).
static bool v2_x_bbox_vel_15cef(V2VM& vm, uint16_t si, uint16_t di, bool use_x1) {
    ObjRef self{vm, di};
    ObjMem cand{vm.g, si};
    // 0x5CEF: MOV ax,[di+1535] / 0x5CF5: MOV ax,[di+155D]
    uint16_t ax_x = use_x1 ? self.bbox_x1() : self.bbox_x0();
    // loc_15cf9: CMP ax,[si+1535]; JL → CLC (signed compare of operands)
    if ((int16_t)ax_x < (int16_t)cand.bbox_x0()) return false;
    // 0x5CFF: DEC ax (16-bit wrap); CMP ax,[si+155D]; JGE → CLC
    if ((int16_t)(uint16_t)(ax_x - 1) >= (int16_t)cand.bbox_x1()) return false;
    // 0x5D06..0x5D0E: ax = [si+14E5]-[si+196D]; ds:32 = ax
    int16_t partner_ys_adj = (int16_t)((int16_t)cand.bbox_y0() - (int16_t)cand.vel_y());
    vm.ds_write(DS_MODE_WORD, (uint16_t)partner_ys_adj);
    // 0x5D11..0x5D1D: ax = [di+150D]-[di+196D]; CMP ax,ds:32; JL → CLC
    // (both operands are wrapped int16 results — signed compare is exact)
    int16_t self_ye_adj = (int16_t)((int16_t)self.bbox_y1() - (int16_t)self.vel_y());
    if (self_ye_adj < partner_ys_adj) return false;
    // 0x5D1F..0x5D27: ax = [di+14E5]-[di+196D]; ds:32 = ax
    int16_t self_ys_adj = (int16_t)((int16_t)self.bbox_y0() - (int16_t)self.vel_y());
    vm.ds_write(DS_MODE_WORD, (uint16_t)self_ys_adj);
    // 0x5D2A..0x5D36: ax = [si+150D]-[si+196D]; CMP ax,ds:32; JL → CLC
    int16_t partner_ye_adj = (int16_t)((int16_t)cand.bbox_y1() - (int16_t)cand.vel_y());
    if (partner_ye_adj < self_ys_adj) return false;
    // 0x5D38: STC
    return true;
}

// sub_15c37 (seg000 0x5c37-0x5c92): X-velocity object search. si=filter, di=self.
// Scans the object table for a type match, then branches on the X velocity
// difference; sub_15cef/sub_15cf5 + loc_15cf9 do the bbox check. Returns CF;
// out_dir = AX at the STC return (1 = sub_15cef path/moved left, 0 = sub_15cf5
// path/moved right); out_partner = SI at the STC return (= ds:0x38, matched slot).
// DS writes: 0x3A (filter), 0x38 (slot cursor), 0x32 (Y-adj scratch on deep paths).
static bool v2_vm_xvel_obj_search_15c37(V2VM& vm, uint16_t filter_si, uint16_t di,
                            int16_t& out_dir, uint16_t& out_partner) {
    ObjRef self{vm, di};
    uint16_t table_end = vm.g.obj_count();
    vm.ds_write(DS_SCRATCH_3A, filter_si);
    for (uint16_t si2 = 0; si2 == 0 || (int16_t)si2 < (int16_t)table_end; si2 += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
        ObjMem cand{vm.g, si2};
        if (cand.code_seg() == 0) continue;
        if (si2 == vm.g.cur_obj()) continue;
        vm.ds_write(DS_SCRATCH_38, si2);
        uint8_t obj_type = (uint8_t)cand.type_id();
        uint16_t f = filter_si;
        bool match = false;
        while (true) {
            uint8_t fv = vm.g.byte((uint16_t)(f - LUT_SCAN_FILTER));
            if (obj_type < fv) break;
            if (obj_type == fv) { match = true; break; }
            f++;
        }
        if (!match) continue;
        // Type matches. Compare X velocities.
        // Orig sub_15c37 0x5c6a: SUB ax,[si+1945]; JZ skip; JG →sub_15cf5 / else →sub_15cef —
        // JG tests the TRUE difference (SF^OF of the SUB), not the truncated int16.
        int32_t vel_diff = (int32_t)(int16_t)self.vel_x() - (int32_t)(int16_t)cand.vel_x();
        if (vel_diff == 0) continue;

        // sub_15cef (vel_diff < 0, snap dir 1 = moved left): ax = self.X_start
        // sub_15cf5 (vel_diff > 0, snap dir 0 = moved right): ax = self.X_end
        bool use_x1 = (vel_diff > 0);
        if (!v2_x_bbox_vel_15cef(vm, si2, di, use_x1)) continue;

        // Collision found (orig MOV ax,dir; RETN with STC from loc_15cf9's carry path).
        out_dir = use_x1 ? 0 : 1;
        out_partner = si2;
        return true;
    }
    return false;
}

// sub_15788: Full collision check. ALL paths consume 1 byte.
// Same 2-phase system. Filter via 1-byte index.
// state > 0: calls sub_158f5 (search) + sub_15c37 (directional check). Complex.
// Phase 1 (state==0) and phase-skip (state<0) fully implemented.
// Phase 2 (state>0): full search + directional check → always returns CLC with collision bit setting.
bool v2_vm_collision_15788_f(V2VM& vm, uint8_t filter);
static bool v2_vm_collision_check_15788(V2VM& vm) {
    // stream wrapper: every phase branch consumes exactly 1 byte
    uint8_t filter = vm.read_u8();
    return v2_vm_collision_15788_f(vm, filter);
}
bool v2_vm_collision_15788_f(V2VM& vm, uint8_t filter) {
    int16_t state = (int16_t)vm.global_r(DS_COLL_PHASE);
    uint16_t di = vm.global_r(DS_CUR_OBJ);

    ObjRef self{vm, di};
    if (state == 0) {
        // loc_157c0: INC bx (consumed by the wrapper) + check bit
        vm.di_track = di;   // orig 0x57C1: MOV di,ds:42h
        uint16_t si_38e = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si_38e - LUT_BIT_MASK));
        if (self.coll_bits() & mask) {
            return true;  // STC
        }
        return false;  // CLC
    }

    if (state < 0) {
        // loc_157bd: INC bx (consumed by the wrapper) + CLC — DI untouched
        return false;
    }

    // state > 0: read filter, call sub_158f5/sub_15c37, set collision bit.
    // This path ALWAYS returns CLC (false). Collision is recorded via [di+13F5] bits.
    di = vm.global_r(DS_CUR_OBJ);
    vm.di_track = di;   // orig 0x5799: MOV di,ds:42h; scans preserve DI
    // (the OR [di+13F5h] tail uses it — verified by units 0-3/27-30)
    uint16_t filter_si = (uint16_t)filter; // si from bytecode
    bool found = false;

    // sub_158f5 (CF + ax=dir) → JC → sub_1592d (X snap by dir).
    {
        int16_t x_dir = 0;
        if (v2_vm_xdir_tile_check_158f5(vm, filter_si, di, x_dir)) {
            v2_vm_xsnap_1592d(vm, di, (uint16_t)x_dir);
            found = true;
        }
    }

    if (!found) {
        // sub_15c37: X-velocity object search (extracted; caller loc_157a7:
        // CALL sub_15c37; JNC loc_157bb; CALL sub_15d6b — X position snap).
        int16_t snap_dir = 0;
        uint16_t partner = 0;
        if (v2_vm_xvel_obj_search_15c37(vm, filter_si, di, snap_dir, partner)) {
            v2_vm_x_snap_obj_15d6b(vm, snap_dir, partner, di);
            found = true;
        }
    }

    if (found) {
        // loc_157af: set collision bit
        uint16_t si_38e = vm.global_r(DS_COLL_BIT_IDX);
        uint16_t mask = vm.g.word((uint16_t)(si_38e - LUT_BIT_MASK));
        self.coll_bits(self.coll_bits() | mask);
    }
    return false; // ALWAYS CLC — collision recorded via bits only
}

// 0x32 (sub_15772): collision_15788 + ds:0x38E += 2 (always) + skip/call-jump
void v2_vm_op_32_call_15788_coll(V2VM& vm) {
    bool collision = v2_vm_collision_check_15788(vm);
    vm.ds_write(DS_COLL_BIT_IDX, vm.ds_read(DS_COLL_BIT_IDX) + 2); // ALWAYS increment
    if (collision) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x33 (sub_157d5): collision_157eb (sub_1584e) + ds:0x38E += 2 (always) + skip/call-jump
void v2_vm_op_33_call_157eb_coll_up(V2VM& vm) {
    // Orig: sub_157eb (UPward collision) — NOT sub_1584e (downward).
    bool collision = v2_vm_collision_check_157eb(vm);
    vm.ds_write(DS_COLL_BIT_IDX, vm.ds_read(DS_COLL_BIT_IDX) + 2); // ALWAYS increment
    if (collision) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x1A (sub_1559c): PUSH ds:0x372, set 6, collision_155d6, POP, branch
// helper consumes 1 byte; on no collision: skip 2 more; on collision: call-jump
void v2_vm_op_1A_call_155d6_coll_vik(V2VM& vm) {
    // orig sub_1559c (eip 0x559c): PUSH ds:0x372; MOV ds:0x372, 6 — temporarily
    // limit the collision_155d6 AABB scan to the 3 viking objects (si < 6); POP
    // ds:0x372 after. Without this, v2 scanned the full object table and found
    // spurious overlaps with non-viking objects (obj 0x14 bounce got an
    // extra 0x13F5 bit at f2622, flipping its velocity reversal at f2623).
    uint16_t saved_372 = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    bool collision = v2_vm_collision_check_155d6(vm);
    vm.ds_write(DS_OBJ_COUNT, saved_372);
    vm.ds_write(DS_COLL_BIT_IDX, vm.ds_read(DS_COLL_BIT_IDX) + 2); // ALWAYS increment
    if (collision) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x1D (sub_15686): collision_156c0 + ds:0x38E += 2
void v2_vm_op_1D_call_156c0_coll_vik(V2VM& vm) {
    // orig sub_15686 (eip 0x5686): PUSH ds:0x372; MOV ds:0x372, 6 — same
    // viking-only scan limit as op_1A (sub_1559c); POP ds:0x372 after.
    // (op_38/sub_156aa calls collision_156c0 WITHOUT this limit — see v2_vm_op_38_call_156c0_coll.)
    uint16_t saved_372 = vm.ds_read(DS_OBJ_COUNT);
    vm.ds_write(DS_OBJ_COUNT, 6);
    bool collision = v2_vm_collision_check_156c0(vm);
    vm.ds_write(DS_OBJ_COUNT, saved_372);
    vm.ds_write(DS_COLL_BIT_IDX, vm.ds_read(DS_COLL_BIT_IDX) + 2); // ALWAYS increment
    if (collision) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x38 (sub_156aa): collision_156c0 + ds:0x38E += 2
void v2_vm_op_38_call_156c0_coll(V2VM& vm) {
    bool collision = v2_vm_collision_check_156c0(vm);
    vm.ds_write(DS_COLL_BIT_IDX, vm.ds_read(DS_COLL_BIT_IDX) + 2); // ALWAYS increment
    if (collision) { v2_vm_do_call_jump(vm); } else { vm.pc += 2;
    }
}

// 0x49 (sub_14fc4): Read X/Y values + animation load + off_30C8E[0] dispatch.
// 1. Read mode byte, dispatch (mode & 7) → ds:0x6C, dispatch ((mode >> 3) & 7) → ds:0x6E
// 2. Read anim byte
// 3. Call sub_1589B (animation load at 6C/6E position)
// 4. Dispatch off_30C8E[0]
void v2_vm_op_49_j_probe_at(V2VM& vm) {
    // Read mode byte (1 byte consumed)
    uint16_t word = ld16u(vm.es + vm.pc);
    vm.pc += 1;
    uint8_t mode = (uint8_t)(word & 0xFF);

    // First dispatch: (mode & 7) → X value → ds:0x6C
    // (loc_14fca sites shared by op_49/op_4A; the phase argument PUSH 0/2
    // sits UNDER the mode-word push, so BOTH sites' ch6/7 RETN onto data.)
    bool ch_intr = false;
    uint16_t x_val = v2_vm_dispatch_30c98(vm, mode, 0x4FCF, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op49/X@0x4FCF: RETN onto PUSHed mode word"); return; }
    vm.ds_write(DS_TEXT_COL, x_val);

    // Second dispatch: ((mode >> 3) & 7) → Y value → ds:0x6E
    uint16_t y_val = v2_vm_dispatch_30c98(vm, mode >> 3, 0x4FD6, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op49/Y@0x4FD6: RETN onto PUSHed phase const 0"); return; }
    vm.ds_write(DS_TEXT_ROW, y_val);

    // Read animation index (1 byte consumed)
    uint8_t anim_idx = vm.read_u8();

    // sub_1589B: tile search at (6C,6E) + object search at (6C,6E)
    v2_vm_probe_at_pos_1589b(vm, anim_idx);

    // orig sub_14fc4: PUSH 0 → JMP off_30C8E[si] — honest table dispatch.
    // Stock table word[0] = 0x44E9: no carry → skip 2, carry → jump.
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(0);
    if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 0);
    }
}

// 0x4A (sub_14fc8): Same as 0x49 but PUSH 2 → off_30C8E[2] dispatch.
void v2_vm_op_4A_j_probe_at2(V2VM& vm) {
    uint16_t word = ld16u(vm.es + vm.pc);
    vm.pc += 1;
    uint8_t mode = (uint8_t)(word & 0xFF);
    bool ch_intr = false;
    uint16_t x_val = v2_vm_dispatch_30c98(vm, mode, 0x4FCF, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op4A/X@0x4FCF: RETN onto PUSHed mode word"); return; }
    vm.ds_write(DS_TEXT_COL, x_val);
    uint16_t y_val = v2_vm_dispatch_30c98(vm, mode >> 3, 0x4FD6, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op4A/Y@0x4FD6: RETN onto PUSHed phase const 2"); return; }
    vm.ds_write(DS_TEXT_ROW, y_val);
    uint8_t anim_idx = vm.read_u8();
    // sub_1589B: tile search at (6C,6E) + object search at (6C,6E)
    v2_vm_probe_at_pos_1589b(vm, anim_idx);
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(1); // si=2 → byte offset 2
    if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 1);   // orig: JMP off_30C8E[si], si=2 BYTE offset = word[1]
    }
}

// 0x30 (sub_144cf): push 0, sub_158e6 (flip-aware X tile search), off_30C8E[0].
// 1 byte param (filter index) + 2 byte jump target. Carry → jump, no carry → skip 2.
void v2_vm_op_30_j_probe_front(V2VM& vm) {
    uint8_t filter = vm.read_u8();
    uint16_t obj_di = vm.global_r(DS_CUR_OBJ);
    v2_vm_probe_front_158e6(vm, filter, obj_di);
    // orig sub_144cf: PUSH 0 → JMP off_30C8E[si] — honest table dispatch.
    // Stock table word[0] = 0x44E9: no carry → skip 2, carry → jump.
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(0);
    if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x44F3) {
        if (vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 0);
    }
}

// 0x4F (sub_14501): push 2, sub_163ac (tile check), off_30C8E[2].
// 0 byte params + 2 byte jump target. Same as 0x4E but dispatch index 2.
void v2_vm_op_4F_j_not_platform(V2VM& vm) {
    vm.carry = v2_vm_platform_check_163ac(vm);
    // orig sub_14501: PUSH 2 → JMP off_30C8E[si] — honest table dispatch.
    // Stock table word[1] = 0x44F3: JC → carry = skip 2, no carry = jump
    // (opposite of off_30C8E[0] which is JNC → no carry = skip, carry = jump)
    uint16_t cs_addr = vm.g.vm_subdispatch_tbl(1);
    if (cs_addr == 0x44F3) {
        if (!vm.carry) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
    } else if (cs_addr == 0x44E9) {
        if (!vm.carry) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
    } else if (cs_addr == 0x42CF) {
        v2_vm_do_jump(vm);
    } else {
        v2_vm_runtime_dispatch(vm, 0x87AE, 1);   // si=2 byte offset = word[1]
    }
}
// (The watch list — the addresses scanned for changes around every opcode dispatch, for the write ring a divergence
// dumps — is test mode's listener's: verify/watch.cpp, v2_watch_coll_step_begin / _end.)

// sub_15569: collision detection VM — runs from [si+0x132D] using off_30CAC table.
// Stops when opcode 0x01 is encountered (checked before dispatch, unlike main VM).
static void v2_run_collision_vm(GameState& g, uint16_t obj_si) {
    g.cur_obj(obj_si);
    V2CoopExecGuard _coop_exec(g.eng.coop, obj_si);     // co-op (v2_coop.h): the collision handler runs as this object
    g.coll_bit_idx(0);
    uint16_t code_seg = g.obj_at(obj_si).code_seg();
    uint16_t pc = g.obj_at(obj_si).pc();

    V2VM vm{g};
    vm.es = v2_resolve_segment(code_seg, g);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr; // seg000 CS base
    if (!vm.es) return;
    vm.obj = obj_si; vm.slot = obj_si / 2;
    vm.running = true; vm.carry = false;
    vm.pc = pc;
    vm.di_track = g.eng.vm_di_track;   // collision loops (1555c/15569) are di-clean;
                                    // the 8086 register carries through

    // The loop of sub_15569 counts nothing: it ends at opcode 01h or when a handler ends it (a count of 5000
    // instructions stood here and ended the pass silently).
    while (vm.running) {
        uint16_t pc_before = vm.pc;
        uint8_t opcode = vm.es[vm.pc];
        vm.pc++;
        opcode &= 0xFF;
        if (opcode == 0x01) break; // collision VM yield
        if (opcode > 0xD7) {
            if (v2_fntest_vm_soft) { v2_fntest_vm_soft = 2; return; }
            fprintf(stderr, "FATAL: collision VM opcode 0x%02X > 0xD7 at pc=%04X obj=%d\n", opcode, vm.pc-1, obj_si);
            need_quit = true; SDL_Delay(50); _exit(1);
        }
        if (!v2_vm_optable[opcode]) {
            if (v2_fntest_vm_soft) { v2_fntest_vm_soft = 2; return; }
            fprintf(stderr, "FATAL: unimplemented collision VM opcode 0x%02X at pc=%04X obj=%d\n", opcode, vm.pc-1, obj_si);
            need_quit = true; SDL_Delay(50); _exit(1);
        }
        v2_op_main_count[opcode]++;  // B5 coverage
        // The instruction's two ends are reported (engine/watch.h): test mode keeps the watched words from before
        // it and, after it, records the collision opcode for the index-by-index compare against orig
        // (v2_vm_coll_trace_compare) and the changed words for its write ring. The probe of object 0's Y
        // (debug/probes_vm.cpp) stands on both sides of them, as its lines did.
        const uint16_t probe_y = v2_probe_coll_step_begin(g, obj_si);
        const V2WatchCollStep step_watch = v2_watch_coll_step_begin(g);
        v2_vm_optable[opcode](vm);
        v2_watch_coll_step_end(step_watch, g, obj_si, opcode, pc_before, vm.pc);
        v2_probe_coll_step_end(probe_y, g, obj_si, opcode, pc_before);
    }
    g.eng.vm_di_track = vm.di_track;   // persist exit di
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/vm_collision.inc"
#endif
