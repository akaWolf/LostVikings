// vm_ops_logic.cpp — the script VM's opcodes that act: the accumulator and field arithmetic, flips, velocity and
// position, spawn and despawn, tiles, palette, the password pair.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include "engine/vm_ops_logic.h"
#include "app/lvx.h"
#include "debug/probes.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/level.h"
#include "engine/loop.h"
#include "engine/objects.h"
#include "engine/startup.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/vm_ops.h"
#include "engine/tile_words.h"
#include "engine/words.h"
#include "engine/x86.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_ds_layout.h"
#include "v2_fn_test.h"
#include "v2_gamestate.h"
#include "v2_lvx.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"

// ============================================================================
// Full logic opcodes — exact replicas of original
// ============================================================================

// sub_15505: the damage of the object at di goes off the health of the one at si: [si+0x15AD] -= [di+0x15D5].
// 550D jb: only a difference below zero is stored as it is, any other becomes 0. (The scripts of the game count
// their hits themselves, in OBJ_EVENT and OBJ_EVENT_ARG; opcode 12h stands in two places, 11h and 3Ah in none.)
void v2_vm_damage_15505(V2VM& vm, uint16_t si, uint16_t di) {
    uint16_t a = vm.obj_at(si).health();
    uint16_t b = vm.obj_at(di).damage();
    vm.obj_at(si).health((a < b) ? (uint16_t)(a - b) : 0);
}

// 0x11 (sub_14334): the partner's damage off its own health: si=ds:0x42, di=[si+0x1995] → sub_15505. 0 bytes.
void v2_vm_op_11_take_damage(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint16_t di = vm.obj_at(si).partner();
    vm.si_track = si; vm.di_track = di;   // orig regs at RETN (15505 is di-clean)
    v2_vm_damage_15505(vm, si, di);
}

// 0x3A (sub_14340): its own damage off the partner's health: di=ds:0x42, si=[di+0x1995] → sub_15505. 0 bytes.
// Note: si/di SWAPPED vs 0x11.
void v2_vm_op_3A_deal_damage(V2VM& vm) {
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    uint16_t si = vm.obj_at(di).partner();
    vm.si_track = si; vm.di_track = di;   // orig regs at RETN (15505 is di-clean)
    v2_vm_damage_15505(vm, si, di);
}

void v2_vm_vflip_body_13757(V2VM& vm, uint16_t si);  // vertical-flip body (defined below)

// 0x09 (sub_13743): Conditional vflip — if flag 0x80 NOT set → call sub_13757. 0 bytes.
void v2_vm_op_09_vflip_if_clear(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (!(vm.obj_at(si).flags() & OBJF_VFLIP)) v2_vm_vflip_body_13757(vm, si);
}

// 0x0A (sub_13733): Conditional vflip — if flag 0x80 set → call sub_13757. 0 bytes.
void v2_vm_op_0A_vflip_if_set(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (vm.obj_at(si).flags() & OBJF_VFLIP) v2_vm_vflip_body_13757(vm, si);
}

// 0xD4 (sub_1531c): velocity direction from position delta. Exact replica.
// Reads: 1 mode byte (off_30C98 X+Y dispatch, may consume 0-4 more bytes) + 1 threshold byte.
// Writes: [si+0x164D] = X velocity, [si+0x1675] = Y velocity.
void v2_vm_op_D4_aim(V2VM& vm) {
    vm.ds_write(DS_AIM_SIGN_X, 0);
    vm.ds_write(DS_AIM_SIGN_Y, 0);
    // Orig sub_1531c eips 0x5328-0x532C: MOV ax, es:[bx] (word read), INC bx (1 byte),
    // MOV ds:34h, ax (full word). High byte is lookahead consumed by next opcode/dispatch.
    uint16_t mode_word = vm.es.word(vm.pc);
    vm.pc += 1;
    uint8_t mode = (uint8_t)mode_word;
    vm.ds_write(DS_SCRATCH_34, mode_word);
    bool ch_intr = false;
    uint16_t target_x = v2_vm_dispatch_30c98(vm, mode & 7, 0x532F, &ch_intr);
    if (ch_intr) return;   // ch6/7: RETN lands on the dispatcher's return word — opcode exits
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    int16_t delta_x = (int16_t)(target_x - vm.obj_at(si).world_x());
    if (delta_x < 0) { delta_x = -delta_x; vm.ds_write(DS_AIM_SIGN_X, 1); }
    vm.ds_write(DS_TEXT_COL, (uint16_t)delta_x);
    // Y target: dispatch off_30C98 with (mode >> 3) & 7
    uint16_t target_y = v2_vm_dispatch_30c98(vm, (vm.ds_read(DS_SCRATCH_34) >> 3) & 7, 0x5348, &ch_intr);
    if (ch_intr) return;   // clean exit (no pushes live at loc_15342's site)
    si = vm.global_r(DS_CUR_OBJ);
    int16_t delta_y = (int16_t)(target_y - vm.obj_at(si).world_y());
    if (delta_y < 0) { delta_y = -delta_y; vm.ds_write(DS_AIM_SIGN_Y, 1); }
    vm.ds_write(DS_TEXT_ROW, (uint16_t)delta_y);
    // max: orig 0x535E: ax=dy; CMP ax,[6Ch]; JGE keep → SIGNED compare of the
    // operands, tie keeps dy. (|delta| can be 0x8000 after NEG — unsigned max
    // picks the wrong side there.)
    uint16_t max_d = ((int16_t)delta_y >= (int16_t)delta_x) ? (uint16_t)delta_y
                                                            : (uint16_t)delta_x;
    // Read threshold byte
    uint8_t threshold = vm.read_u8();
    vm.ds_write(DS_MODE_WORD, threshold);
    // Halving loop with fractional parts (RCR)
    // Original modifies ds:[34], ds:[36], ds:[6C], ds:[6E] in place during loop.
    vm.ds_write(DS_SCRATCH_34, 0);  // MOV word ds:34h, 0
    vm.ds_write(DS_SCRATCH_36, 0);  // MOV word ds:36h, 0
    vm.ds_write(DS_MODE_WORD, threshold); // MOV ds:32h, ax
    while ((int16_t)max_d > (int16_t)threshold) {
        uint16_t carry;
        max_d >>= 1;
        uint16_t v6c = vm.ds_read(DS_TEXT_COL);
        carry = v6c & 1; vm.ds_write(DS_TEXT_COL, v6c >> 1);       // SHR [6C], 1
        uint16_t v34 = vm.ds_read(DS_SCRATCH_34);
        vm.ds_write(DS_SCRATCH_34, rcr1(v34, carry));                // RCR [34], 1
        uint16_t v6e = vm.ds_read(DS_TEXT_ROW);
        carry = v6e & 1; vm.ds_write(DS_TEXT_ROW, v6e >> 1);       // SHR [6E], 1
        uint16_t v36 = vm.ds_read(DS_SCRATCH_36);
        vm.ds_write(DS_SCRATCH_36, rcr1(v36, carry));                // RCR [36], 1
    }
    // Flip flag adjustments
    si = vm.global_r(DS_CUR_OBJ);
    if (vm.obj_at(si).flags() & OBJF_HFLIP) vm.ds_write(DS_AIM_SIGN_X, vm.ds_read(DS_AIM_SIGN_X) ^ 1);
    if (vm.obj_at(si).flags() & OBJF_VFLIP) vm.ds_write(DS_AIM_SIGN_Y, vm.ds_read(DS_AIM_SIGN_Y) ^ 1);
    // Combine: orig 0x53B7: ax=(ds:34h & FF00h); OR ax, ds:6Ch — the OR takes
    // the FULL word at 0x6C (it exceeds a byte when the halving loop didn't
    // run), NOT just its low byte. Then XCHG ah,al.
    uint16_t xr = (uint16_t)((vm.ds_read(DS_SCRATCH_34) & 0xFF00) | vm.ds_read(DS_TEXT_COL));
    xr = xchg_bytes(xr); // XCHG ah, al
    if (vm.ds_read(DS_AIM_SIGN_X) != 0) xr = neg16(xr);
    vm.obj_at(si).anim_dx(xr);
    uint16_t yr = (uint16_t)((vm.ds_read(DS_SCRATCH_36) & 0xFF00) | vm.ds_read(DS_TEXT_ROW));
    yr = xchg_bytes(yr);
    if (vm.ds_read(DS_AIM_SIGN_Y) != 0) yr = neg16(yr);
    vm.obj_at(si).anim_dy(yr);
}

// 0x1B (sub_143fe): object 0 (Erik) is carried by this one at the offset of 2 signed bytes. 2 bytes.
void v2_vm_op_1B_vel_obj0(V2VM& vm) {
    uint16_t si = 0;
    vm.ds_write(OBJ_MOVED_BY, vm.global_r(DS_CUR_OBJ)); // obj0.moved_by = self
    // loc_14415: 2 signed bytes → velocity
    int8_t vx = (int8_t)vm.read_u8();
    vm.obj_at(si).vel_x((uint16_t)sext8(vx)); // CBW
    int8_t vy = (int8_t)vm.read_u8();
    vm.obj_at(si).vel_y((uint16_t)sext8(vy)); // CBW
}

// 0x61 (sub_147cb): AND [field_A + 0x14E5], acc. 1 byte.
void v2_vm_op_61_and_partner(V2VM& vm) { uint16_t a = (uint16_t)(v2_field_addr_A(vm) + OBJ_FIELD_BASE); vm.ds_write(a, vm.ds_read(a) & vm.acc); }
// 0x65 (sub_14827): XOR [field_B + 0x14E5], acc. 1 byte.
void v2_vm_op_65_xor_self(V2VM& vm) { uint16_t a = (uint16_t)(v2_field_addr_B(vm) + OBJ_FIELD_BASE); vm.ds_write(a, vm.ds_read(a) ^ vm.acc); }

// 0x15 (sub_150fc): Relative position to active viking → 2 sub_154bf writes. 1 byte.
void v2_vm_op_15_delta_active_vik(V2VM& vm) {
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    uint16_t si = vm.ds_read(DS_ACTIVE_VIKING); // active viking
    // X: direction-aware delta
    int16_t rel_x;
    if (vm.obj_at(di).flags() & OBJF_HFLIP) {
        rel_x = (int16_t)(vm.obj_at(di).world_x() - vm.obj_at(si).world_x());
    } else {
        rel_x = (int16_t)(vm.obj_at(si).world_x() - vm.obj_at(di).world_x());
    }
    vm.ds_write(DS_TEXT_COL, (uint16_t)rel_x);
    // Y: direction-aware delta
    int16_t rel_y;
    if (vm.obj_at(di).flags() & OBJF_VFLIP) {
        rel_y = (int16_t)(vm.obj_at(di).world_y() - vm.obj_at(si).world_y());
    } else {
        rel_y = (int16_t)(vm.obj_at(si).world_y() - vm.obj_at(di).world_y());
    }
    vm.ds_write(DS_TEXT_ROW, (uint16_t)rel_y);
    // Read mode byte, dispatch twice
    uint8_t mode = vm.read_u8();
    uint16_t saved_si = (uint16_t)rel_x;
    v2_vm_setter_154bf(vm, saved_si, mode & 7);
    v2_vm_setter_154bf(vm, (uint16_t)rel_y, (mode >> 3) & 7);
    vm.di_track = di;   // orig: di=[0x42] from entry; setters leave DI alone
}

// 0x0C (sub_13753): Vertical flip — toggle vflip, mirror Y bounds, update sub-sprites. 0 bytes.
// sub_136a0 (seg000 eip 0x36A0-0x36FB): horizontal-flip body, shared by VM
// ops 07 (sub_1368c), 08 (sub_1367c) and 0B (sub_1369c). XOR flag 0x40,
// mirror X bounds around 2*[si+173Dh], then the sub-sprite loop — which in
// the orig is a DO-WHILE (body first, CMP di,cx / JL at the end): it runs
// at least once whenever [si+1AD5h] != 0, even if [si+1A85h] >= [si+1AADh].
void v2_vm_hflip_body_136a0(V2VM& vm, uint16_t si) {
    ObjRef self{vm, si};
    self.flags(self.flags() ^ OBJF_HFLIP);                    // XOR [si+1585h], 40h
    uint16_t ax = (uint16_t)((uint16_t)(self.world_x() << 1)
                             - self.bbox_x1() - 1);                // ax = [173D]*2-[155D]-1
    uint16_t dx = (uint16_t)((uint16_t)(self.world_x() << 1)
                             - self.bbox_x0() - 1);                // dx = [173D]*2-[1535]-1
    self.bbox_x1(dx);                                            // [si+155Dh] = dx
    self.bbox_x0(ax);                                           // [si+1535h] = ax
    if (self.sub_count() != 0) {                                  // CMP [si+1AD5h],0 / JZ
        uint16_t dx2 = (uint16_t)(self.world_x() << 1);           // orig re-reads [si+173Dh]
        uint16_t cx = self.sub_end();
        uint16_t di = self.sub_slot();
        do {                                                          // loc_136D9
            ObjRef sub{vm, di};
            sub.spr_x(
                    (uint16_t)(dx2 - sub.spr_x() - sub.spr_strips()));
            sub.spr_flags(sub.spr_flags() ^ SPRF_HFLIP);  // XOR [di+44Dh], 200h
            sub.spr_dirty(0x202);                                // [di+114Dh] = 202h
            di += 2;
        } while ((int16_t)di < (int16_t)cx);                          // CMP di,cx / JL
        vm.di_track = di;   // loop exit register; gate path leaves DI
    }
}

// sub_13757 (seg000 eip 0x3757-0x37B7): vertical-flip body, shared by VM
// ops 09 (sub_13743), 0A (sub_13733) and 0C (sub_13753). Same shape as
// sub_136a0 on the Y axis: flag 0x80, bounds [si+150Dh]/[si+14E5h] around
// 2*[si+1765h], sub-sprite loop is a DO-WHILE (runs at least once when
// [si+1AD5h] != 0).
void v2_vm_vflip_body_13757(V2VM& vm, uint16_t si) {
    ObjRef self{vm, si};
    self.flags(self.flags() ^ OBJF_VFLIP);                    // XOR [si+1585h], 80h
    uint16_t ax = (uint16_t)((uint16_t)(self.world_y()
                             + self.world_y())
                             - self.bbox_y1() - 1);                // ax = [1765]*2-[150D]-1
    uint16_t dx = (uint16_t)((uint16_t)(self.world_y()
                             + self.world_y())
                             - self.bbox_y0() - 1);                // dx = [1765]*2-[14E5]-1
    self.bbox_y1(dx);                                            // [si+150Dh] = dx
    self.bbox_y0(ax);                                           // [si+14E5h] = ax
    if (self.sub_count() != 0) {                                  // CMP [si+1AD5h],0 / JZ
        uint16_t dx2 = (uint16_t)(self.world_y() << 1);           // orig re-reads [si+1765h]
        uint16_t cx = self.sub_end();
        uint16_t di = self.sub_slot();
        do {                                                          // loc_13795
            ObjRef sub{vm, di};
            sub.spr_y(
                        (uint16_t)(dx2 - sub.spr_y()
                                       - sub.spr_strips()));
            sub.spr_flags(sub.spr_flags() ^ SPRF_VFLIP);  // XOR [di+44Dh], 400h
            sub.spr_dirty(0x202);                                // [di+114Dh] = 202h
            di += 2;
        } while ((int16_t)di < (int16_t)cx);                          // CMP di,cx / JL
        vm.di_track = di;   // loop exit register; gate path leaves DI
    }
}

// Bridge for the shadow-side sub_13916 mirror (defined before V2VM exists):
// flag-XOR-directed calls of the do-while flip bodies (divergence #32).
void v2_flip_pair_for_resolve(GameState& g, uint16_t si, uint16_t flags_xor) {
    V2VM fvm{g};
    fvm.obj = si;
    if (flags_xor & 0x40) v2_vm_hflip_body_136a0(fvm, si);
    if (flags_xor & 0x80) v2_vm_vflip_body_13757(fvm, si);
}

void v2_vm_op_0C_vflip(V2VM& vm) {
    // sub_13753: MOV si, ds:42h; falls through to sub_13757.
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    v2_vm_vflip_body_13757(vm, si);
}

// 0x0D (sub_142dc): its entry of the spawn table makes objects again: clear the bit in ds:[byte+0x356]. 0 bytes.
void v2_vm_op_0D_spawn_on(V2VM& vm) {
    vm.si_track = vm.global_r(DS_CUR_OBJ);            // MOV si, ds:42h
    int16_t val = (int16_t)vm.self().spawn_idx();
    vm.di_track = (uint16_t)val;                // MOV di, [si+16C5h]
    if (val < 0) return;                        // JS: di exits negative
    uint16_t bit = val & 7;
    vm.di_track = bit;                          // AND di, 7
    uint16_t byte_off = val >> 3;
    vm.si_track = byte_off;                     // MOV si,[16C5]; SHR si,3
    uint8_t mask = vm.g.byte((uint16_t)(bit - LUT_BYTE_AND));
    uint16_t addr = byte_off + 0x356;
    vm.g.byte(addr, (uint8_t)(vm.g.byte(addr) & mask));   // a uint16_t address is always inside the 64K shadow
}

// 0x0E (sub_142fc): its entry of the spawn table makes no object any more: set the bit in ds:[byte+0x356]. 0 bytes.
void v2_vm_op_0E_spawn_off(V2VM& vm) {
    vm.si_track = vm.global_r(DS_CUR_OBJ);            // MOV si, ds:42h
    int16_t val = (int16_t)vm.self().spawn_idx();
    vm.di_track = (uint16_t)val;                // MOV di, [si+16C5h]
    if (val < 0) return;                        // JS: di exits negative
    uint16_t bit = val & 7;
    vm.di_track = bit;                          // AND di, 7
    uint16_t byte_off = val >> 3;
    vm.si_track = byte_off;                     // SHR si, 3
    uint8_t mask = vm.g.byte((uint16_t)(bit - LUT_BYTE_OR));
    uint16_t addr = byte_off + 0x356;
    vm.g.byte(addr, (uint8_t)(vm.g.byte(addr) | mask));
}

// 0x9C (sub_14b71): Conditional acc load + AND/OR indexed field. 2 bytes.
// Exact original logic:
// 1. si = es:[bx] & 0xFF; bx++
// 2. if ds:0x8A != 0: ds:0x8A = ds:[si - 0x6C34]
// 3. dx = ds:[si - 0x6C14]
// 4. si = es:[bx] & 0xFF; bx++
// 5. si = ds:[si - 0x6CBA]; si += ds:0x42
// 6. ds:[si + 0x14E5] &= dx
// 7. ds:[si + 0x14E5] |= ds:0x8A
void v2_vm_op_9C_setbit_self(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0)
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    uint16_t dx = vm.g.word((uint16_t)(idx1 - LUT_BIT_CLEAR));
    uint8_t idx2 = vm.read_u8();
    uint16_t si = vm.g.word((uint16_t)(idx2 - LUT_FIELD_OFF));
    si += vm.global_r(DS_CUR_OBJ);
    uint16_t addr = (uint16_t)(si + OBJ_FIELD_BASE);
    vm.ds_write(addr, (vm.ds_read(addr) & dx) | vm.acc);
}

// 0x12 (sub_14340, as 0x3A): its own damage off the partner's health. 0 bytes.
// di=ds:0x42; si=ds:[di+0x1995]; calls sub_15505
void v2_vm_op_12_deal_damage(V2VM& vm) {
    // sub_14340: di=ds:0x42; si=[di+0x1995]; CALL sub_15505
    // sub_15505: [si+15AD] -= [di+15D5]; if no borrow → 0
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    uint16_t si = vm.obj_at(di).partner();
    vm.si_track = si; vm.di_track = di;   // orig regs at RETN (15505 is di-clean)
    v2_vm_damage_15505(vm, si, di);
}

// 0x14 (sub_14f59): Object creation. Full implementation.
// Reads 3 mode bytes + dispatches, then calls sub_13809 to create a new object.
void v2_vm_op_14_spawn(V2VM& vm) {
    // Step 1: Read mode1 byte → dual dispatch → X position (ds:0x6C), Y position (ds:0x6E)
    uint16_t word1 = vm.es.word(vm.pc);
    vm.pc += 1;
    uint8_t mode1 = (uint8_t)(word1 & 0xFF);
    bool ch_intr = false;
    uint16_t x_pos = v2_vm_dispatch_30c98(vm, mode1, 0x4F5E, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op14/X@0x4F5E: RETN onto PUSHed mode word"); return; }
    vm.ds_write(DS_TEXT_COL, x_pos);
    uint16_t y_pos = v2_vm_dispatch_30c98(vm, mode1 >> 3, 0x4F65, &ch_intr);
    if (ch_intr) return;   // clean: RETN onto the opcode's own return word
    vm.ds_write(DS_TEXT_ROW, y_pos);

    // Step 2: Read mode2 byte → dual dispatch → ds:0x374 and ds:0x32 (flags)
    uint16_t word2 = vm.es.word(vm.pc);
    vm.pc += 1;
    uint8_t mode2 = (uint8_t)(word2 & 0xFF);
    uint16_t val374 = v2_vm_dispatch_30c98(vm, mode2, 0x4F70, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op14/X2@0x4F70: RETN onto PUSHed mode word"); return; }
    vm.ds_write(DS_SPAWN_POOL_SEL, val374);
    uint16_t flags_raw = v2_vm_dispatch_30c98(vm, mode2 >> 3, 0x4F77, &ch_intr);
    if (ch_intr) return;   // clean
    vm.ds_write(DS_MODE_WORD, flags_raw & (OBJF_ALWAYS | OBJF_LARGE));

    // Step 3: Compute flags (si) = (current_obj.flags & 0xFE) | ds:0x32
    uint16_t cur_obj = vm.global_r(DS_CUR_OBJ);
    uint16_t si_flags = (vm.obj_at(cur_obj).flags() & 0xFE) | vm.ds_read(DS_MODE_WORD);

    // Step 4: Read animation type byte (1 byte)
    uint8_t anim_type = vm.read_u8();

    // Step 5: sub_13809 — create object
    // Inputs: ax = anim_type, di = 0xFFFF, si = flags
    vm.ds_write(DS_SPAWN_TBL_LO, 0xFFFF);

    // sub_13809 (extracted, unit 125): prologue scratch trio (0x34/36/38),
    // 13d30 gate (di=0xFFFF -> only the transition word can deny), 13d52 slot
    // probe, 13e52 template init (incl. 12f82 sprite lookup), optional
    // 13d68/13dd6/13e15 sub-sprite chain, ds:372 bump. This used to be the
    // second inline copy (drifted); it writes the same shadow bytes
    // vm.ds_write would touch (no watched addresses in the write set).
    int32_t slot = v2_spawn_object_13809(vm.g, anim_type, 0xFFFF, si_flags);
    if (slot < 0) {
        vm.di_track = 0;   // orig loc_13866: MOV di,0
        return;
    }

    uint16_t di_new = (uint16_t)slot;
    vm.di_track = di_new;   // orig loc_1385C: MOV di,si (new slot)

    // Back in sub_14f59: ds:[obj+0x182D] = di (link to child)
    uint16_t obj = vm.global_r(DS_CUR_OBJ);
    vm.obj_at(obj).child(di_new);

    // If di < ds:0x42: ds:[ds:0x376 + 0x378] = di; ds:0x376++
    if ((int16_t)di_new < (int16_t)vm.global_r(DS_CUR_OBJ)) {
        uint16_t idx376 = vm.ds_read(DS_PRIO_COUNT);
        v2_probe_prio_append(vm, idx376, di_new);   // the first 200 appends
        vm.ds_write(idx376 + DS_PRIO_QUEUE, di_new);
        vm.ds_write(DS_PRIO_COUNT, idx376 + 1);
    } else {
        v2_probe_prio_skip(vm, di_new);             // the first 200 spawns that append nothing
    }
}

// 0x08 (sub_1367c): Horizontal flip if flag 0x40 set. 0 bytes.
// Like 0x0C but for horizontal direction. Calls sub_136a0 if flag set.
void v2_vm_op_08_hflip_if_set(V2VM& vm) {
    // sub_1367c: TEST [si+1585h], 40h / JZ ret → call sub_136a0 when set
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (!(vm.obj_at(si).flags() & OBJF_HFLIP)) return;
    v2_vm_hflip_body_136a0(vm, si);
}

// 0x5D (sub_14771): Subtract acc from value at address. 2 bytes.
// si=es:[bx]; bx+=2; ds:[si] -= ds:0x8A
void v2_vm_op_5D_sub_glob(V2VM& vm) {
    uint16_t addr = vm.read_u16();
    vm.ds_write(addr, vm.ds_read(addr) - vm.acc);
}

// 0x10 (sub_14327): Destroy object via sub_13c93 + exit VM. 0 bytes consumed.
// sub_14327: di = ds:0x42; call sub_13c93; si = ds:0x42; POP ax; RETN
// POP ax + RETN = exit opcode loop (skip caller's return address)
// sub_13c93 (seg000 eips 0x3C93..0x3D2F): despawn object — clear sub-sprite
// slots (DO-WHILE), unlink 0x1805/0x182D pair, kill code_seg/anim PC, shrink
// ds:0x372 by the JS-terminated backward scan, then the 0x16C5+flag-0x100
// re-spawn tail (sub_139ef viewport bounds + sub_13ae0 table probe).
void v2_despawn_13c93(V2VM& vm, uint16_t di) {
    // === sub_13c93 logic ===
    // 1. Clear all sub-sprites if 0x1AD5 != 0. Orig loop loc_13CA2 is a
    // DO-WHILE (body first, CMP si,ax / JL at end) — at least one iteration.
    if (vm.obj_at(di).sub_count() != 0) {
        uint16_t ax = vm.obj_at(di).sub_end();
        uint16_t si = vm.obj_at(di).sub_slot();
        do {
            ObjRef sub{vm, si};                          // sub-sprite slot (cursor)
            sub.spr_flags(0);       // clear flags
            sub.spr_dirty(0x400);  // set dirty = 0x400
            si += 2;
        } while ((int16_t)si < (int16_t)ax);              // CMP si,ax / JL
    }

    // 2. Unlink from linked list (0x1805 = prev, 0x182D = next)
    uint16_t prev = vm.obj_at(di).parent();
    if (prev != 0xFFFF) {
        vm.obj_at(prev).child(0xFFFF);
    }
    uint16_t next = vm.obj_at(di).child();
    if (next != 0xFFFF) {
        vm.obj_at(next).parent(0xFFFF);
    }

    // 3. Clear object: code_seg=0, anim_data=0xFFFF
    vm.obj_at(di).code_seg(0);
    vm.obj_at(di).anim_pc(0xFFFF);

    // 4. Adjust ds:0x372 (max active object index)
    // if di+2 == ds:0x372, scan backwards to find new max
    uint16_t di_plus2 = di + 2;
    if (vm.ds_read(DS_OBJ_COUNT) == di_plus2) {
        uint16_t scan = di_plus2;
        while (true) {
            scan -= 2;
            if ((int16_t)scan < 0) break;
            if (vm.obj_at(scan).code_seg() != 0) break;
        }
        vm.ds_write(DS_OBJ_COUNT, scan + 2);
    }

    // 5. Respawn tail (orig eips 0x3cfd..0x3d2e): [16C5]==FFFF -> ret;
    // TEST [1585],0x100 -> ret; else full viewport bounds (sub_139EF), then
    // sub_13AE0 for THIS spawn index (di = idx*0x0E) under [42]=FFFF.
    if (vm.obj_at(di).spawn_idx() != 0xFFFF) {              // 0x3cfd
        if (vm.obj_at(di).flags() & OBJF_AT_ONCE) {               // 0x3d04 TEST
            v2_viewport_bounds_139ef(vm.g);                        // 0x3d0d CALL sub_139EF
            uint16_t spawn_idx = vm.obj_at(di).spawn_idx(); // 0x3d10 si=[16C5]
            uint16_t di_off = (uint16_t)(spawn_idx * 0x0E);        // 0x3d14 MUL 0Eh
            uint16_t save_42 = vm.g.cur_obj();                     // 0x3d1d PUSH [42]
            vm.g.cur_obj(0xFFFF);                                  // 0x3d21
            v2_spawn_visible_entry_13ae0(vm.g, spawn_idx, di_off);  // 0x3d27 CALL sub_13AE0
            vm.g.cur_obj(save_42);                                 // 0x3d2a POP [42]
        }
    }
}

void v2_vm_op_10_despawn(V2VM& vm) {
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    // orig exit regs: di=[0x42] (sub_13c93 is PUSH/POP di-balanced),
    // si=[0x42] re-read after the call (0x432F) — register tracking.
    vm.di_track = di;
    vm.si_track = di;

    v2_despawn_13c93(vm, di);
    // Exit VM: POP ax + RETN in original skips the opcode loop return
    vm.running = false;
}

// 0x3F (sub_145e5): OR 0x4000 on all sub-sprites + set dirty. 0 bytes.
// Loop from [obj+0x1A85] to [obj+0x1AAD], OR flags with 0x4000,
// OR byte [si+0x114E] with 2 (equivalent to OR word 0x114D with 0x0200).
// Orig loop is a DO-WHILE with NO [0x1AD5] gate (loc_145F1: body first,
// CMP si,cx / JL at end) — the body runs at least once unconditionally.
void v2_vm_op_3F_sprites_hide(V2VM& vm) {
    ObjRef self{vm, vm.global_r(DS_CUR_OBJ)};
    uint16_t cx = self.sub_end();
    uint16_t si = self.sub_slot();
    do {
        ObjRef sub{vm, si};                              // sub-sprite slot (cursor)
        sub.spr_flags(sub.spr_flags() | SPRF_HIDDEN);
        // OR byte at [si+0x114E] with 2 — high byte of word at 0x114D
        sub.spr_dirty(sub.spr_dirty() | 0x0200);
        si += 2;
    } while ((int16_t)si < (int16_t)cx);                 // CMP si,cx / JL
}

// 0x40 (sub_14604): Clear bits 13-14 on all sub-sprites. 0 bytes.
// Same DO-WHILE shape as sub_145e5 (loc_14610) — at least one iteration.
void v2_vm_op_40_sprites_show(V2VM& vm) {
    ObjRef self{vm, vm.global_r(DS_CUR_OBJ)};
    uint16_t cx = self.sub_end();
    uint16_t si = self.sub_slot();
    do {
        ObjRef sub{vm, si};                              // sub-sprite slot (cursor)
        sub.spr_flags(sub.spr_flags() & (uint16_t)~SPRF_UNSEEN);
        sub.spr_dirty(2);
        si += 2;
    } while ((int16_t)si < (int16_t)cx);                 // CMP si,cx / JL
}

// 0x5C (sub_1474b): Subtract acc from indexed field. 1 byte.
void v2_vm_op_5C_sub_self(V2VM& vm) {
    uint16_t idx = vm.read_u8();
    uint16_t lookup = (uint16_t)(idx - LUT_FIELD_OFF);
    uint16_t si = vm.g.word(lookup);
    si += vm.global_r(DS_CUR_OBJ);
    uint16_t addr = (uint16_t)(si + OBJ_BBOX_Y0);
    vm.ds_write(addr, vm.ds_read(addr) - vm.acc);
}

// 0x91 (sub_146f6): Conditional add/subtract accumulator to/from ds:[addr].
// If NOT hflip (flag 0x40 clear) → ds:[addr] += acc (sub_14704)
// If hflip (flag 0x40 set) → ds:[addr] -= acc (sub_14771)
// Consumes 2 bytes (word address from bytecode).
void v2_vm_op_91_addflip_glob(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint16_t addr = vm.read_u16();
    if (!(vm.obj_at(si).flags() & OBJF_HFLIP)) {
        // sub_14704: ds:[addr] += acc
        vm.ds_write(addr, vm.ds_read(addr) + vm.acc);
    } else {
        // sub_14771: ds:[addr] -= acc
        vm.ds_write(addr, vm.ds_read(addr) - vm.acc);
    }
}

// 0x98 (sub_14b52): Load accumulator from sub_15403 (indexed field bit test, 2 bytes).
// sub_15403: byte idx1 (mask), byte idx2 (field) → pattern B (ds:0x42-relative).
// si = ds:[idx2 - 0x6CBA] + ds:0x42; ax = ds:[si + 0x14E5] & ds:[idx1 - 0x6C34]; acc = 0 or 1.
void v2_vm_op_98_load_bit_self(V2VM& vm) {
    vm.acc = v2_vm_bittest_15403(vm);
}

// 0x94 (sub_14763): Conditional add/sub acc to addr — OPPOSITE of 0x91.
// NOT hflip → subtract (sub_14771), hflip → add (sub_14704). 2 bytes.
void v2_vm_op_94_subflip_glob(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint16_t addr = vm.read_u16();
    if (!(vm.obj_at(si).flags() & OBJF_HFLIP)) {
        // sub_14771: ds:[addr] -= acc
        vm.ds_write(addr, vm.ds_read(addr) - vm.acc);
    } else {
        // sub_14704: ds:[addr] += acc
        vm.ds_write(addr, vm.ds_read(addr) + vm.acc);
    }
}

// 0x0B (sub_1369c): Unconditional hflip. 0 bytes. Always flips.
// sub_1369c: MOV si, ds:42h; falls through to sub_136a0 (full hflip with sub-sprites).
void v2_vm_op_0B_hflip(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    v2_vm_hflip_body_136a0(vm, si);
}

// 0x17 (sub_143f2): carried by object 0 (Erik) at the offset of 2 signed bytes: [obj+141D]=0, X/Y velocity = the bytes. 2 bytes.
void v2_vm_op_17_vel(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    vm.obj_at(si).moved_by(0);
    // loc_14415: read signed byte → X velocity, read signed byte → Y velocity
    int8_t vx = (int8_t)vm.es[vm.pc]; vm.pc++;
    vm.obj_at(si).vel_x((uint16_t)sext8(vx)); // CBW: sign-extend
    int8_t vy = (int8_t)vm.es[vm.pc]; vm.pc++;
    vm.obj_at(si).vel_y((uint16_t)sext8(vy));
}

void v2_vm_pal_correct_10e99(V2VM& vm); // forward decl

// 0x3E (sub_14590): Clear palette base. 0 bytes.
// Clears ds:0x342-0x344, AND ds:0x7EFD & 0xFE, conditional ds:0x7F00, then sub_10e99.
void v2_vm_op_3E_pal_shade_off(V2VM& vm) {
    v2_cc_v2_hit(CC_14590);   // M1 wave-2 — VM-op copy of sub_14590
    vm.ds_write_b(DS_PAL_SHADE_R, 0);
    vm.ds_write_b(DS_PAL_SHADE_G, 0);
    vm.ds_write_b(DS_PAL_SHADE_B, 0);
    uint8_t flags = vm.g.pal_flags_b() & (uint8_t)~PALF_SHADE;
    vm.ds_write_b(DS_PAL_FLAGS, flags);
    if (flags == 0) {
        vm.ds_write(DS_PAL_SRC_PTR, DS_PAL_SRC);
    }
    vm.ds_write(DS_PAL_REQ, 4);
    v2_vm_pal_correct_10e99(vm);
}

// 0x29 (sub_15017): Write tile to map + mark dirty. 2 mode bytes + 3 dispatches.
// mode1: bits 0-2 = X dispatch, bits 3-5 = Y dispatch
// mode2: bits 0-2 = tile value dispatch
// Calls sub_141e0 (tile map write) + sub_13fc2 (mark tile dirty, update tracking)
void v2_vm_op_29_tile_set(V2VM& vm) {
    // Mode byte 1: X/Y via dual dispatch
    uint16_t word1 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode1 = (uint8_t)(word1 & 0xFF);
    bool ch_intr = false;
    uint16_t si = v2_vm_dispatch_30c98(vm, mode1, 0x501C, &ch_intr);       // X coord (tile units)
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op29/X@0x501C: RETN onto PUSHed mode word"); return; }
    uint16_t di = v2_vm_dispatch_30c98(vm, mode1 >> 3, 0x5022, &ch_intr);  // Y coord (tile units)
    if (ch_intr) return;   // clean

    // Mode byte 2: tile value
    uint16_t word2 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode2 = (uint8_t)(word2 & 0xFF);
    uint16_t tile_val = v2_vm_dispatch_30c98(vm, mode2, 0x502B, &ch_intr);
    if (ch_intr) return;   // clean (no live pushes at the 3rd site)
    // №40: Y lives in DX (MOV dx,ax @0x5025) across the tile fetch; a ch4
    // Path1 fetch destroys DX via MUL edx, and MOV di,dx @0x5030 then loads
    // the multiply's high half as the Y coordinate — replicate that.
    if (vm.ch4_mul_clobber) di = vm.ch4_mul_dx;

    v2_vm_tile_write_141e0(vm, si, di, tile_val);
    v2_vm_tile_dirty_13fc2(vm, si, di, tile_val);   // sets si/di_track (di*4, w3)
}

// 0x48 (sub_14fec): Position delta from dispatched coords. 1 mode byte + dispatch reads.
// Verified with seg000 lines 11685-11698.
// Reads mode byte, sub_15473(mode) → X target, sub_15470(mode) → Y target.
// DS writes: [obj+1945]=X_delta, [obj+196D]=Y_delta, [obj+141D]=0x100.
void v2_vm_op_48_vel_to(V2VM& vm) {
    // MOV ax, es:[bx]; INC bx — read mode byte
    uint16_t word = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode = (uint8_t)(word & 0xFF);
    // PUSH ax; CALL sub_15473 — dispatch X
    bool ch_intr = false;
    uint16_t x_pos = v2_vm_dispatch_30c98(vm, mode, 0x4FF1, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op48/X@0x4FF1: RETN onto PUSHed mode word"); return; }
    // MOV si, ds:42h; SUB ax, [si+173Dh]; MOV [si+1945h], ax
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    vm.obj_at(si).vel_x(x_pos - vm.obj_at(si).world_x());
    // POP ax; CALL sub_15470 — dispatch Y (SHR ax,3 then dispatch)
    uint16_t y_pos = v2_vm_dispatch_30c98(vm, mode >> 3, 0x5001, &ch_intr);
    if (ch_intr) return;   // clean
    // MOV si, ds:42h; SUB ax, [si+1765h]; MOV [si+196Dh], ax
    vm.obj_at(si).vel_y(y_pos - vm.obj_at(si).world_y());
    // MOV [si+141Dh], 100h
    vm.obj_at(si).moved_by(0x100);
}

// sub_10e99: Palette color correction. Copies ds:0x7F02 → ds:0x8202 (256×3 bytes)
// with per-channel subtraction and clamping to [0, 0x3F].
// Color offsets: R = ds:0x342 | ds:0x345, G = ds:0x343 | ds:0x346, B = ds:0x344 | ds:0x347.
// First 3 bytes get color correction, then 45 bytes copied raw, then 240×3 bytes corrected.
void v2_vm_pal_correct_10e99(V2VM& vm) {
    uint8_t r_off = vm.g.pal_shade_r_b() | vm.g.pal_shade_r2_b();
    uint8_t g_off = vm.g.pal_shade_g_b() | vm.g.pal_shade_g2_b();
    uint8_t b_off = vm.g.pal_shade_b_b() | vm.g.pal_shade_b2_b();

    // (A note stood here that the m2c translation of sub_10e99 did not update the palette buffer and this
    // form was "more correct". It is not so: the unit of sub_10e99 runs this form too, since 2026-12, and
    // the two agree on the whole image, palette included — as the raw-shadow form of palette.cpp does.)

    uint16_t si = DS_PAL_SRC; // source
    uint16_t di = DS_PAL_OUT; // destination

    // First iteration: 3 corrected bytes + 45 raw bytes
    // R
    int8_t v = (int8_t)(vm.g.byte(si++) - r_off);
    vm.g.byte(di++, (v < 0) ? 0 : ((v & 0x40) ? 0x3F : (uint8_t)v));
    // G
    v = (int8_t)(vm.g.byte(si++) - g_off);
    vm.g.byte(di++, (v < 0) ? 0 : ((v & 0x40) ? 0x3F : (uint8_t)v));
    // B
    v = (int8_t)(vm.g.byte(si++) - b_off);
    vm.g.byte(di++, (v < 0) ? 0 : ((v & 0x40) ? 0x3F : (uint8_t)v));
    // 45 raw bytes
    for (int k = 0; k < 0x2D; k++) vm.g.byte(di++, vm.g.byte(si++));

    // Remaining 239 iterations: 3 corrected bytes each (colors 16-254)
    // Original: MOV cx, 0F0h (240); LOOP DEC-before-check → 239 iterations. Color 255 NOT processed.
    for (int i = 0; i < 239; i++) {
        v = (int8_t)(vm.g.byte(si++) - r_off);
        vm.g.byte(di++, (v < 0) ? 0 : ((v & 0x40) ? 0x3F : (uint8_t)v));
        v = (int8_t)(vm.g.byte(si++) - g_off);
        vm.g.byte(di++, (v < 0) ? 0 : ((v & 0x40) ? 0x3F : (uint8_t)v));
        v = (int8_t)(vm.g.byte(si++) - b_off);
        vm.g.byte(di++, (v < 0) ? 0 : ((v & 0x40) ? 0x3F : (uint8_t)v));
    }
}

// 0x5B (sub_14721): ADD acc to indexed+1995 field. 1 byte.
void v2_vm_op_5B_add_partner(V2VM& vm) {
    uint16_t addr = v2_vm_indexed_1995_target(vm);
    vm.ds_write(addr, vm.ds_read(addr) + vm.acc);
}

// 0x5E (sub_1478b): SUB acc from indexed+1995 field. 1 byte.
void v2_vm_op_5E_sub_partner(V2VM& vm) {
    uint16_t addr = v2_vm_indexed_1995_target(vm);
    vm.ds_write(addr, vm.ds_read(addr) - vm.acc);
}

// 0x64 (sub_1480b): OR acc into indexed+1995 field. 1 byte.
void v2_vm_op_64_or_partner(V2VM& vm) {
    uint16_t addr = v2_vm_indexed_1995_target(vm);
    vm.ds_write(addr, vm.ds_read(addr) | vm.acc);
}

// 0x66 (sub_1483f): XOR acc with ds:[addr]. 2 bytes (direct address).
// si = es:[bx]; bx += 2; ds:[si] ^= acc
void v2_vm_op_66_xor_glob(V2VM& vm) {
    uint16_t addr = vm.read_u16();
    vm.ds_write(addr, vm.ds_read(addr) ^ vm.acc);
}

// sub_146de: indexed field ADD (pattern B). 1 byte.
static void v2_vm_field_add_146de(V2VM& vm) {
    uint16_t addr = v2_vm_indexed_field_b_target(vm);
    vm.ds_write(addr, vm.ds_read(addr) + vm.acc);
}

// sub_1474b: indexed field SUB (pattern B). 1 byte.
static void v2_vm_field_sub_1474b(V2VM& vm) {
    uint16_t addr = v2_vm_indexed_field_b_target(vm);
    vm.ds_write(addr, vm.ds_read(addr) - vm.acc);
}

// 0x90 (sub_146d0): conditional ADD/SUB based on bit 0x40 flag. 1 byte.
// If bit 0x40 clear → ADD (sub_146de). If set → SUB (sub_1474b).
void v2_vm_op_90_addflip_self(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (vm.obj_at(si).flags() & OBJF_HFLIP)
        v2_vm_field_sub_1474b(vm);
    else
        v2_vm_field_add_146de(vm);
}

// 0x93 (sub_1473d): conditional SUB/ADD — opposite of 0x90. 1 byte.
// If bit 0x40 clear → SUB (sub_1474b). If set → ADD (sub_146de).
void v2_vm_op_93_subflip_self(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (vm.obj_at(si).flags() & OBJF_HFLIP)
        v2_vm_field_add_146de(vm);
    else
        v2_vm_field_sub_1474b(vm);
}

// 0x92 (sub_14713): hflip conditional ADD/SUB indexed+1995. 1 byte.
// Verified with seg000 lines 9772-9775.
// bit 0x40 clear → ADD (v2_vm_op_5B_add_partner), bit 0x40 set → SUB (v2_vm_op_5E_sub_partner)
void v2_vm_op_92_addflip_partner(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (vm.obj_at(si).flags() & OBJF_HFLIP)
        v2_vm_op_5E_sub_partner(vm); // SUB indexed+1995
    else
        v2_vm_op_5B_add_partner(vm); // ADD indexed+1995
}

// 0x95 (sub_1477d): hflip conditional SUB/ADD indexed+1995. 1 byte. Opposite of 0x92.
// Verified with seg000 lines 9854-9857.
void v2_vm_op_95_subflip_partner(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (vm.obj_at(si).flags() & OBJF_HFLIP)
        v2_vm_op_5B_add_partner(vm); // ADD indexed+1995
    else
        v2_vm_op_5E_sub_partner(vm); // SUB indexed+1995
}

// 0x4C (sub_14561): Set color shading. 3 bytes (RGB offsets).
// Reads 3 bytes, SHL each by 1, stores to ds:0x345-347.
// Sets ds:0x7EFD |= 2, ds:0x7EFE = 4, ds:0x7F00 = 0x8202.
// Then calls sub_10e99 (palette color correction).
void v2_vm_op_4C_pal_shade2(V2VM& vm) {
    uint8_t r = vm.read_u8();
    vm.ds_write_b(DS_PAL_SHADE_R2, (uint8_t)(r << 1));
    uint8_t g = vm.read_u8();
    vm.ds_write_b(DS_PAL_SHADE_G2, (uint8_t)(g << 1));
    uint8_t b = vm.read_u8();
    vm.ds_write_b(DS_PAL_SHADE_B2, (uint8_t)(b << 1));
    uint8_t flags = vm.g.pal_flags_b();
    vm.ds_write_b(DS_PAL_FLAGS, flags | PALF_SHADE2);
    vm.ds_write(DS_PAL_REQ, 4);
    vm.ds_write(DS_PAL_SRC_PTR, DS_PAL_OUT);
    v2_vm_pal_correct_10e99(vm);
}

// 0x4D (sub_145b5): Clear color shading. 0 bytes.
// Clears ds:0x345-347 to 0, AND ds:0x7EFD with 0xFD.
// If result is 0: ds:0x7F00 = 0x7F02. ds:0x7EFE = 4.
// Then calls sub_10e99 (palette color correction).
void v2_vm_op_4D_pal_shade2_off(V2VM& vm) {
    vm.ds_write_b(DS_PAL_SHADE_R2, 0);
    vm.ds_write_b(DS_PAL_SHADE_G2, 0);
    vm.ds_write_b(DS_PAL_SHADE_B2, 0);
    uint8_t flags = vm.g.pal_flags_b() & (uint8_t)~PALF_SHADE2;
    vm.ds_write_b(DS_PAL_FLAGS, flags);
    if (flags == 0) {
        vm.ds_write(DS_PAL_SRC_PTR, DS_PAL_SRC);
    }
    vm.ds_write(DS_PAL_REQ, 4);
    v2_vm_pal_correct_10e99(vm);
}

// 0x3B (sub_1524a): The screen shake along y. 2 bytes.
// ds:0x39C = ax & 0xFF; ds:0x3A0 = 0; ds:0x3A4 = (ax >> 6) & 0x3FC
void v2_vm_op_3B_shake_y(V2VM& vm) {
    uint16_t ax = vm.read_u16();
    vm.ds_write(DS_SHAKE_SRC_Y, ax & 0xFF);
    vm.ds_write(DS_SHAKE_Y, 0);
    vm.ds_write(DS_SHAKE_GATE_Y, (ax >> 6) & 0x3FC);
}

// 0x2A (sub_15078): Tilemap modification — set lower bits. 2 mode bytes + 3 dispatches.
// Reads X/Y position + tile index. Reads current tile, keeps upper 6 bits, ORs new lower 10 bits.
// Calls sub_141e0 (write) + sub_13fc2 (mark dirty).
void v2_vm_op_2A_tile_set_lo10(V2VM& vm) {
    // Mode byte 1: X/Y position via dual dispatch
    uint16_t word1 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode1 = (uint8_t)(word1 & 0xFF);
    bool ch_intr = false;
    uint16_t x_pos = v2_vm_dispatch_30c98(vm, mode1, 0x507D, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op2A/X@0x507D: RETN onto PUSHed mode word"); return; }
    vm.ds_write(DS_TEXT_COL, x_pos);
    uint16_t y_pos = v2_vm_dispatch_30c98(vm, mode1 >> 3, 0x5084, &ch_intr);
    if (ch_intr) return;   // clean
    vm.ds_write(DS_TEXT_ROW, y_pos);
    // Mode byte 2: tile index via single dispatch
    uint16_t word2 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode2 = (uint8_t)(word2 & 0xFF);
    uint16_t tile_val = v2_vm_dispatch_30c98(vm, mode2, 0x508E, &ch_intr);
    if (ch_intr) return;   // clean
    vm.ds_write(DS_SCRATCH_34, tile_val);
    // sub_141ba: read the cell, AND FC00 (keep its class), OR with tile_val
    uint16_t si = x_pos, di = y_pos;
    uint16_t current = v2_vm_tile_read_141ba(vm, si, di);
    uint16_t merged = (current & MapCell::CLASS) | tile_val;
    // sub_141e0: write merged tile back
    v2_vm_tile_write_141e0(vm, si, di, merged);
    // sub_13fc2: mark tile dirty
    v2_vm_tile_dirty_13fc2(vm, si, di, merged);
}

// 0x2B (sub_15039): Set a cell's class. 2 mode bytes + 3 dispatches.
// Dispatches X, Y, tile_val. Transforms tile_val (xchg ah,al; shl 2; and FC00) to upper 6 bits.
// Reads the cell's tile number via sub_141b3 (the lower 10 bits), ORs the new class in.
// Writes back via sub_141e0. No sub_13fc2 call.
void v2_vm_op_2B_tile_set_hi6(V2VM& vm) {
    // Mode byte 1: X/Y via dual dispatch
    uint16_t word1 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode1 = (uint8_t)(word1 & 0xFF);
    bool ch_intr = false;
    uint16_t x_pos = v2_vm_dispatch_30c98(vm, mode1, 0x503E, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op2B/X@0x503E: RETN onto PUSHed mode word"); return; }
    vm.ds_write(DS_TEXT_COL, x_pos);
    uint16_t y_pos = v2_vm_dispatch_30c98(vm, mode1 >> 3, 0x5045, &ch_intr);
    if (ch_intr) return;   // clean
    vm.ds_write(DS_TEXT_ROW, y_pos);
    // Mode byte 2: tile flags value
    uint16_t word2 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode2 = (uint8_t)(word2 & 0xFF);
    uint16_t tile_raw = v2_vm_dispatch_30c98(vm, mode2, 0x504F, &ch_intr);
    if (ch_intr) return;   // clean
    // Transform: xchg ah,al → shl ax,2 → and ax,0xFC00
    uint16_t swapped = xchg_bytes(tile_raw);
    uint16_t transformed = (swapped << 2) & MapCell::CLASS;
    vm.ds_write(DS_SCRATCH_34, transformed);
    // sub_141b3: read the cell's tile number (the lower 10 bits)
    uint16_t si = x_pos, di = y_pos;
    uint16_t current_low = v2_vm_tile_low_141b3(vm, si, di);
    uint16_t merged = current_low | transformed;
    // sub_141e0: write merged tile back
    v2_vm_tile_write_141e0(vm, si, di, merged);
    // No sub_13fc2 call in sub_15039
    // orig re-reads si=[0x6C] (0x506C) / di=[0x6E] (0x5070) before the
    // PUSH/POP-clean sub_141e0 — those are the exit registers.
    vm.si_track = vm.ds_read(DS_TEXT_COL);
    vm.di_track = vm.ds_read(DS_TEXT_ROW);
}

// 0x28 (sub_14f27): Tile-aligned position write. 2 mode bytes + 4 dispatches.
// Mode1: read X/Y from off_30C98, align to 16px grid (& 0xFFF0 | 8)
// Mode2: write via sub_154bf (X), loc_154bc (Y)
void v2_vm_op_28_cell8(V2VM& vm) {
    // Read mode1 byte
    uint16_t word1 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode1 = (uint8_t)(word1 & 0xFF);
    bool ch_intr = false;
    // Dispatch X: (mode1 & 7) → align to tile
    uint16_t cx_val = (v2_vm_dispatch_30c98(vm, mode1, 0x4F2F, &ch_intr) & 0xFFF0) | 8;
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op28/X@0x4F2F: RETN onto PUSHed mode word"); return; }
    // Dispatch Y: ((mode1 >> 3) & 7) → align to tile
    uint16_t dx_val = (v2_vm_dispatch_30c98(vm, mode1 >> 3, 0x4F3B, &ch_intr) & 0xFFF0) | 8;
    if (ch_intr) return;   // clean
    // Read mode2 byte
    uint8_t mode2 = vm.read_u8();
    // sub_154bf(cx_val, mode2) — X write
    v2_vm_setter_154bf(vm, cx_val, mode2);
    // loc_154bc: SHR mode2,3 → sub_154bf(dx_val, mode2>>3) — Y write
    v2_vm_setter_154bf(vm, dx_val, mode2 >> 3);
}

// 0x13 (sub_1434c): Level/palette command. 3 bytes consumed (always ADD bx,3).
// al byte determines action: 0xD9 = palette copy, 0x11 = the HUD picture copied into the viewport and the HUD
// cleared, 0x01 = the quit to DOS (JMP loc_10E35).
// All paths end with ADD bx,3.
void v2_vm_op_13_palette_hud_quit(V2VM& vm) {
    uint16_t word = vm.es.word(vm.pc);
    uint8_t al = (uint8_t)(word & 0xFF);

    if (al == 0xD9) {
        // Palette copy: es:[bx+1] is a POINTER (offset in bytecode) to 48 bytes of palette data.
        // Original: MOV si, es:[bx+1]; swap ds/es; REP MOVSD from ds:si to es:8142 (48 bytes)
        uint16_t src_ptr = vm.es.word((uint16_t)(vm.pc + 1)); // read pointer value
        // UX stage 9 (console finale): the SNES DE writes this dialogue
        // palette to CGRAM row 224 only — Mesen CGRAM at finale frame 4000:
        // row 192 = the head's chunk 0x9A (the crowd's blues 13-15) intact,
        // row 224 = the text palette — while the PC duplicates the block into
        // rows 192 and 224 (its crowd, bank 00F0 on colours 205-207, never
        // spawns). The variant keeps row 192 for the crowd.
        if (!vm.g.eng.console_variant) {
            for (int i = 0; i < 48; i++) {
                vm.ds_write_b(DS_PAL_SRC_C192 + i, vm.es[(uint16_t)(src_ptr + i)]);
            }
        }
        for (int i = 0; i < 48; i++) {
            vm.ds_write_b(DS_PAL_SRC_C224 + i, vm.es[(uint16_t)(src_ptr + i)]);
        }
        // sub_10e99: palette color correction (copies 7F02 → 8202 with shading)
        v2_vm_pal_correct_10e99(vm);
        vm.ds_write(DS_PAL_REQ, 4);
        vm.ds_write(DS_PAL_SRC_PTR, DS_PAL_OUT);
    } else if (al == 0x11) {
        // Orig sub_1434c loc_14396 — exact semantic translation to v2 bifurcated buffers.
        //
        // Orig VGA layout: HUD at VGA[0..~0x1580] (64 rows × 86-byte pitch), viewport
        // page areas at higher offsets (0x2ADC = page-0 start). HUD displayed via CRTC
        // line compare at row 176; viewport via CRTC start address (default 0x2ADC).
        //
        // Orig sequence:
        //   1. MOVSB src=0,    dst=0x2ADC, cnt=0x1600  ; copy HUD VGA bytes → viewport page-0 start
        //   2. MOVSB src=0,    dst=0x70BC, cnt=0x1600  ; copy HUD → another viewport page area
        //   3. STOSB di=0,     cnt=0x2ADC, val=0       ; clear HUD area + buffer
        //   4. STOSB di=0x40DC, cnt=0x2FE0, val=0      ; clear viewport page-1 area
        //   5. STOSB di=0x86BC, cnt=0x7000, val=0      ; clear viewport page-2 area
        //
        // Net visual effect: HUD picture COPIED to top of viewport, HUD cleared.
        // = "picture moves from HUD area UP to viewport top".
        //
        // V2 architecture: the engine's frame.hud_buf (320×64) holds HUD; the engine's frame.render_buf (320×176) holds
        // viewport. Translate orig's intermixed VGA ops to per-buffer ops:
        //   - Copy the engine's frame.hud_buf → the engine's frame.render_buf top 64 rows (viewport top gets HUD picture)
        //   - Clear the engine's frame.hud_buf (HUD area emptied)
        //   - Clear the engine's frame.render_buf rows 64..176 (rest of viewport cleared)
        // Clear HUD area (= orig STOSB di=0..0x2ADC head part)
        memset(vm.g.eng.frame.hud_buf, 0, 320 * 64);
        // shadow-VGA: replay the orig 5-op VGA sequence into the shadow VGA verbatim.
        {
            v2_vga_copy_span(0x2ADC, 0x0000, 0x1600);
            v2_vga_copy_span(0x70BC, 0x0000, 0x1600);
            v2_vga_fill_span(0x0000, 0x2ADC, 0);
            v2_vga_fill_span(0x40DC, 0x2FE0, 0);
            v2_vga_fill_span(0x86BC, 0x7000, 0);
        }
    } else if (al == 0x01) {
        // Orig sub_1434c loc_143eb → JMP loc_10E35: GAME EXIT — the quit to DOS (sub_16546, sub_1754c,
        // six INT 21h/49 for the DOS memory blocks, INT 21h/3E for the archive, sub_1686F, sub_1292F,
        // INT 21h/4C; the chain is listed at v2_quit_to_dos_10e35). Used when the user selects "Quit"
        // from the menu.
        // fn-test: the oracle's INT 21h/4C escapes the isolator (UB-skip), so
        // a unit case never reaches the comparison — guard instead of the exit.
        if (v2_fntest_vm_soft) { v2_fntest_vm_soft = 3; return; }
        v2_quit_to_dos_10e35(vm.g);
    }

    // All paths: ADD bx, 3
    vm.pc += 3;
}

// 0xD3 (sub_12829): Password verify. 0 bytes. Searches password table, sets level.
void v2_vm_op_D3_find_password(V2VM& vm) {
    // Search table at ds:[(uint16_t)(si - 0x7A5B)] for 4-byte match
    // with word_287F0..287F6 (at ds:0x0310..0x0316, offset = 0x287F0 - 0x284E0)
    uint16_t pw0 = vm.ds_read(DS_PW_CHAR0);
    uint16_t pw1 = vm.ds_read(DS_PW_CHAR1);
    uint16_t pw2 = vm.ds_read(DS_PW_CHAR2);
    uint16_t pw3 = vm.ds_read(DS_PW_CHAR3);
    v2_probe_pw_verify(pw0, pw1, pw2, pw3);     // V2_PW_TRACE: the four characters under verification

    // LVX passwords first (they are NOT in the ds:0x85A5 table —
    // that table is exactly 0x94/4 = 37 entries and the loop below is
    // bounded by the original's CMP si,94h).
    for (int i = 0; i < v2_lvx_count; i++) {
        const V2LvxEntry& lx = v2_lvx[i];
        // UX stage 7: an LVX_ALT record is a variant of a canonical slot, not a
        // slot — its password IS the canonical one and lives in the ds:0x85A5
        // table below (same DS_LEVEL_LOAD/DS_CMD_ACTIVE writes either way)
        if (lx.flags & (LVX_ALT | LVX_CONSOLE)) continue;
        if ((lx.pw[0] & 0x7F) == (pw0 & 0xFF) && (lx.pw[1] & 0x7F) == (pw1 & 0xFF) &&
            (lx.pw[2] & 0x7F) == (pw2 & 0xFF) && (lx.pw[3] & 0x7F) == (pw3 & 0xFF)) {
            vm.ds_write(DS_LEVEL_LOAD, lx.level);
            vm.ds_write_b(DS_CMD_ACTIVE, 0);
            return;
        }
    }
    for (uint16_t si = 0; (int16_t)si < 0x94; si += 4) {
        uint16_t addr_base = (uint16_t)(si - 0x7A5B);
        uint8_t c0 = vm.g.byte(addr_base) & 0x7F;
        uint8_t c1 = vm.g.byte((uint16_t)(addr_base + 1)) & 0x7F;
        uint8_t c2 = vm.g.byte((uint16_t)(addr_base + 2)) & 0x7F;
        uint8_t c3 = vm.g.byte((uint16_t)(addr_base + 3)) & 0x7F;

        if (c0 == (pw0 & 0xFF) && c1 == (pw1 & 0xFF) &&
            c2 == (pw2 & 0xFF) && c3 == (pw3 & 0xFF)) {
            // Found: level = si / 4
            uint16_t level = si >> 2;
            // word_2AAA9 at ds:0x25C9
            vm.ds_write(DS_LEVEL_LOAD, level);
            // byte_287E8 at ds:0x0308
            vm.ds_write_b(DS_CMD_ACTIVE, 0);
            return;
        }
    }
    // Not found: byte_287E8 at ds:0x0308
    vm.ds_write_b(DS_CMD_ACTIVE, 1);
}

// ============================================================================
// Conditional mask + field write opcodes (0x9F-0xAC).
// Pattern: read byte1 (mask idx), if acc!=0: acc=[byte1-6C34];
//          then read target, apply operation (AND/OR/XOR/ADD) with acc.
// ============================================================================

// 0x9F (sub_14c09): cond_mask + AND indexed. 2 bytes (byte1+byte2).
// Verified: seg000 lines 10946-10962.
void v2_vm_op_9F_andmask_self(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0) {
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    }
    uint8_t idx2 = vm.read_u8();
    uint16_t si = vm.g.word((uint16_t)(idx2 - LUT_FIELD_OFF));
    si += vm.global_r(DS_CUR_OBJ);
    uint16_t addr = (uint16_t)(si + OBJ_BBOX_Y0);
    vm.ds_write(addr, vm.ds_read(addr) & vm.acc);
}

// 0xA0 (sub_14c37): cond_mask + AND direct addr. 3 bytes (byte1+word2).
// Verified: seg000 lines 10971-10984.
void v2_vm_op_A0_andmask_glob(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0) {
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    }
    uint16_t addr = vm.read_u16();
    vm.ds_write(addr, vm.ds_read(addr) & vm.acc);
}

// 0xA1 (sub_14c59): cond_mask + ADD indexed+1995. 2 bytes (byte1+byte2).
// Verified: seg000 lines 10993-11011.
// NOTE: byte2 is consumed but discarded. si=ax (mask value) used as field index.
void v2_vm_op_A1_addmask_partner(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    uint16_t ax_val = vm.acc; // save for ax tracking
    if (vm.acc != 0) {
        ax_val = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
        vm.acc = ax_val;
    }
    vm.read_u8(); // byte2 consumed but discarded (MOV si,ax overwrites)
    // si = ax (mask value), then field lookup
    uint16_t di = vm.g.word((uint16_t)(ax_val - LUT_FIELD_OFF));
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    di += vm.obj_at(si).partner();
    vm.si_track = si;   // orig: MOV si,ds:42h
    vm.di_track = di;   // orig: slot address in DI
    uint16_t addr = (uint16_t)(di + OBJ_BBOX_Y0);
    vm.ds_write(addr, vm.ds_read(addr) + vm.acc);
}

// 0xA2 (sub_14d0f): cond_mask + OR indexed. 2 bytes.
// Verified: seg000 lines 11093-11109.
void v2_vm_op_A2_ormask_self(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0)
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    uint8_t idx2 = vm.read_u8();
    uint16_t si = vm.g.word((uint16_t)(idx2 - LUT_FIELD_OFF));
    si += vm.global_r(DS_CUR_OBJ);
    uint16_t addr = (uint16_t)(si + OBJ_BBOX_Y0);
    vm.ds_write(addr, vm.ds_read(addr) | vm.acc);
}

// 0xA4 (sub_14d5f): cond_mask + OR indexed+1995. 2 bytes.
// Verified: seg000 lines 11140-11157.
void v2_vm_op_A4_ormask_partner(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0)
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    uint8_t idx2 = vm.read_u8();
    uint16_t di = vm.g.word((uint16_t)(idx2 - LUT_FIELD_OFF));
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    di += vm.obj_at(si).partner();
    vm.si_track = si;   // orig: MOV si,ds:42h
    vm.di_track = di;   // orig: slot address in DI
    uint16_t addr = (uint16_t)(di + OBJ_FIELD_BASE);
    vm.ds_write(addr, vm.ds_read(addr) | vm.acc);
}

// 0xA5 (sub_14c8d): cond_mask + XOR indexed. 2 bytes.
// Verified: seg000 lines 11020-11036.
void v2_vm_op_A5_xormask_self(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0)
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    uint8_t idx2 = vm.read_u8();
    uint16_t si = vm.g.word((uint16_t)(idx2 - LUT_FIELD_OFF));
    si += vm.global_r(DS_CUR_OBJ);
    uint16_t addr = (uint16_t)(si + OBJ_BBOX_Y0);
    vm.ds_write(addr, vm.ds_read(addr) ^ vm.acc);
}

// 0xA6 (sub_14cbb): cond_mask + XOR direct addr. 3 bytes (1+2).
// Verified: seg000 lines 11045-11058.
void v2_vm_op_A6_xormask_glob(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0)
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    uint16_t addr = vm.read_u16();
    vm.ds_write(addr, vm.ds_read(addr) ^ vm.acc);
}

// 0xA7 (sub_14cdd): cond_mask + XOR indexed+1995. 2 bytes.
// Verified: seg000 lines 11067-11084.
void v2_vm_op_A7_xormask_partner(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0)
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    uint8_t idx2 = vm.read_u8();
    uint16_t di = vm.g.word((uint16_t)(idx2 - LUT_FIELD_OFF));
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    di += vm.obj_at(si).partner();
    vm.si_track = si;   // orig: MOV si,ds:42h
    vm.di_track = di;   // orig: slot address in DI
    uint16_t addr = (uint16_t)(di + OBJ_FIELD_BASE);
    vm.ds_write(addr, vm.ds_read(addr) ^ vm.acc);
}

// 0x9B (sub_14b67): acc = random & 1. 0 bytes.
// Verified: seg000 lines 10855-10858. call sub_12312; AND ax,1; MOV ds:8Ah,ax; RETN.
void v2_vm_op_9B_load_bit_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    vm.acc = val & 1;
}

// 0xC8 (sub_1527b): write acc to state[idx*14+2]. 0 bytes.
void v2_vm_op_C8_spawn_rec_2(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint16_t idx = vm.obj_at(si).spawn_idx();
    if (idx & 0x8000) return;
    vm.ds_write(idx * 0x0E + 2 + DS_SPAWN_TABLE, vm.acc);
}

// 0xCA (sub_152b3): write acc to state[idx*14+0xC]. 0 bytes.
void v2_vm_op_CA_spawn_rec_c(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint16_t idx = vm.obj_at(si).spawn_idx();
    if (idx & 0x8000) return;
    vm.ds_write(idx * 0x0E + 0x0C + DS_SPAWN_TABLE, vm.acc);
}

// 0x55 (sub_1466e): acc = sub_12312 (random). 0 bytes consumed.
// sub_12312: if word_288AC != 0 → alternate XOR path. Else LCG.
// All state in DS — XOR seed at 0x0352 (word_28832), LCG seed at 0x8639
// (dword_30B19 — m2c name encodes linear addr 0x30B19, actual DS offset 0x8639).
// Both paths read/write SHADOW DS to mirror orig's reads/writes on real DS.
// Note: 0x8639 is in v2_ds_hash_skip (PRNG seed range 0x8638..0x863C), so
// shadow can drift from real silently — divergence only catches when acc
// (LCG result) differs at op_55 boundary. Fix: keep shadow seed in sync by
// running same LCG on shadow as orig runs on real (started from same
// init value via ds_static.bin load).
void v2_vm_op_55_load_rand(V2VM& vm) {
    uint16_t check = vm.g.game_mode_ac(); // word_288AC
    if (check != 0) {
        // Alternate XOR random — orig: ax=word_28832; XCHG ah,al; word_28832=ax;
        //                              RCL ax,3; XOR word_28832, ax; acc=ax (rotated)
        uint16_t ax = vm.g.rng_timer();   // ax = word_28832
        ax = xchg_bytes(ax);                               // XCHG ah,al
        vm.g.rng_timer(ax);             // word_28832 = ax
        // RCL ax,3 — 17-bit rotate (CF=0 from dispatch SHL)
        ax = rcl(ax, 3, 0);
        vm.g.rng_timer((uint16_t)(vm.g.rng_timer() ^ ax));            // XOR word_28832, ax
        vm.acc = ax; // Original returns ax (rotated), NOT the XOR'd memory
    } else {
        // LCG: orig: eax=dword_30b19; edx=0x15A4E35; mul edx; add eax,1;
        //            dword_30b19=eax; ror eax,16; acc=ax (low half of rotated)
        // 32-bit LCG on shadow ds:0x8639 (mirrors orig real ds:0x8639).
        uint32_t seed = (uint32_t)vm.g.rng_seed_lo() | ((uint32_t)vm.g.startup_cx() /* LCG hi overlays the startup probe word @863B */ << 16);
        uint64_t tmp = (uint64_t)seed * 0x15A4E35;
        seed = (uint32_t)(tmp + 1);
        { vm.g.rng_seed_lo((uint16_t)seed); vm.g.startup_cx((uint16_t)(seed >> 16)); }   // the dword at 8639h: its hi word overlays startup_cx
        uint32_t result = ror32(seed, 16);                 // ROR 16 = swap halves
        vm.acc = (uint16_t)result;
    }
}

// 0xC9 (sub_1529a): AND acc 0xCDFF + write to state[idx*14+0xA]. 0 bytes.
void v2_vm_op_C9_spawn_rec_a(V2VM& vm) {
    vm.acc &= 0xCDFF;
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint16_t idx = vm.obj_at(si).spawn_idx();
    if (idx & 0x8000) return;
    vm.ds_write(idx * 0x0E + 0x0A + DS_SPAWN_TABLE, vm.acc);
}

// 0xBC (sub_14681): SHL acc<<8 + store to indexed field. 1 byte.
void v2_vm_op_BC_shl8_self(V2VM& vm) {
    vm.acc <<= 8;
    uint8_t idx = vm.read_u8();
    uint16_t si = vm.g.word((uint16_t)(idx - LUT_FIELD_OFF));
    si += vm.global_r(DS_CUR_OBJ);
    vm.ds_write((uint16_t)(si + OBJ_FIELD_BASE), vm.acc);
}

// 0xBE (sub_146af): SHL acc by 8 + store to indexed+1995 field. 1 byte.
// Verified with seg000 lines 9692, then falls through to sub_146B4 (=0x58 logic).
void v2_vm_op_BE_shl8_partner(V2VM& vm) {
    vm.acc <<= 8;                                         // SHL word ptr ds:8Ah, 8
    // Fall through to sub_146B4: store acc to indexed+1995
    uint16_t addr = v2_vm_indexed_1995_target(vm);
    vm.ds_write(addr, vm.acc);
}

// 0x07 (sub_1368c): Horizontal flip if NOT hflip. 0 bytes. Opposite of 0x08.
void v2_vm_op_07_hflip_if_clear(V2VM& vm) {
    // sub_1368c: TEST [si+1585h], 40h / JNZ ret → call sub_136a0 when clear
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (vm.obj_at(si).flags() & OBJF_HFLIP) return;
    v2_vm_hflip_body_136a0(vm, si);
}

// 0x26 (sub_14edd): Read 2 mode bytes, 4 dispatches (2×off_30C98 + 2×off_30CA2).
// Mode1: dispatch (mode1 & 7) → >> 4 → ds:0x6C, dispatch ((mode1 >> 3) & 7) → >> 4 → ds:0x6E
// Mode2: sub_154bf(ds:0x6C, mode2), sub_154bf(ds:0x6E, mode2 >> 3)
void v2_vm_op_26_quad(V2VM& vm) {
    // Read mode1 byte
    uint16_t word1 = vm.es.word(vm.pc);
    vm.pc += 1;
    uint8_t mode1 = (uint8_t)(word1 & 0xFF);

    // First dispatch: (mode1 & 7) → value >> 4 → ds:0x6C
    bool ch_intr = false;
    uint16_t val1 = v2_vm_dispatch_30c98(vm, mode1, 0x4EE2, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op26/X@0x4EE2: RETN onto PUSHed mode word"); return; }
    vm.ds_write(DS_TEXT_COL, val1 >> 4);

    // Second dispatch: ((mode1 >> 3) & 7) → value >> 4 → ds:0x6E
    uint16_t val2 = v2_vm_dispatch_30c98(vm, mode1 >> 3, 0x4EEC, &ch_intr);
    if (ch_intr) return;   // clean
    vm.ds_write(DS_TEXT_ROW, val2 >> 4);

    // Read mode2 byte
    uint8_t mode2 = vm.read_u8();

    // sub_154bf(ds:0x6C, mode2) → X axis write
    v2_vm_setter_154bf(vm, vm.ds_read(DS_TEXT_COL), mode2);

    // loc_154bc: SHR mode2,3 → sub_154bf(ds:0x6E, mode2 >> 3) → Y axis write
    v2_vm_setter_154bf(vm, vm.ds_read(DS_TEXT_ROW), mode2 >> 3);
}

// 0x63 (sub_147ff): OR acc with ds:[addr]. 2 bytes.
// si = es:[bx]; ADD bx,2; ax = ds:0x8A; OR ds:[si], ax
void v2_vm_op_63_or_glob(V2VM& vm) {
    uint16_t addr = vm.read_u16();
    vm.ds_write(addr, vm.ds_read(addr) | vm.acc);
}

// 0x9D (sub_14ba7): Conditional mask set + AND/OR field. 3 bytes total.
// 1. Read byte idx (1B). If acc != 0: acc = mask[idx-0x6C34].
// 2. dx = ds:[idx-0x6C14] (clear mask).
// 3. Read word addr (2B). AND ds:[addr], dx. OR ds:[addr], acc.
void v2_vm_op_9D_setbit_glob(V2VM& vm) {
    uint8_t idx = vm.read_u8();
    if (vm.acc != 0) {
        vm.acc = vm.g.word((uint16_t)(idx - LUT_BIT_MASK));
    }
    uint16_t clear_mask = vm.g.word((uint16_t)(idx - LUT_BIT_CLEAR));
    uint16_t addr = vm.read_u16();
    uint16_t val = vm.ds_read(addr);
    val &= clear_mask;
    val |= vm.acc;
    vm.ds_write(addr, val);
}

// 0x9E (sub_14bcf): Conditional mask set + AND/OR indexed+1995 field. 2 bytes.
// idx1 (mask), idx2 (field via indexed+1995 pattern A).
void v2_vm_op_9E_setbit_partner(V2VM& vm) {
    uint8_t idx1 = vm.read_u8();
    if (vm.acc != 0) {
        vm.acc = vm.g.word((uint16_t)(idx1 - LUT_BIT_MASK));
    }
    uint16_t clear_mask = vm.g.word((uint16_t)(idx1 - LUT_BIT_CLEAR));
    // idx2 → indexed+1995 field (pattern A)
    uint16_t addr = v2_vm_indexed_1995_target(vm); // reads 1 byte
    uint16_t val = vm.ds_read(addr);
    val &= clear_mask;
    val |= vm.acc;
    vm.ds_write(addr, val);
}

// 0x5F (sub_147a7): AND acc with indexed field. 1 byte.
// ds:[si+0x14E5] &= acc, where si = lookup[idx] + ds:0x42.
void v2_vm_op_5F_and_self(V2VM& vm) {
    uint8_t idx = vm.read_u8();
    uint16_t si = vm.g.word((uint16_t)(idx - LUT_FIELD_OFF));
    si += vm.global_r(DS_CUR_OBJ);
    uint16_t addr = (uint16_t)(si + OBJ_FIELD_BASE);
    vm.ds_write(addr, vm.ds_read(addr) & vm.acc);
}

// 0x27 (sub_14f09): Tile lookup + position write. 2 mode bytes + dispatches.
// Read mode1: dual off_30C98 dispatch → X/Y coords. Call sub_141a7 (tile type lookup).
// Read mode2: single sub_154bf dispatch with result.
void v2_vm_op_27_tile_type(V2VM& vm) {
    // sub_14f09: exact replica
    uint16_t word1 = vm.es.word(vm.pc);
    vm.pc += 1;
    uint8_t mode1 = (uint8_t)(word1 & 0xFF);
    bool ch_intr = false;
    uint16_t si_x = v2_vm_dispatch_30c98(vm, mode1, 0x4F0E, &ch_intr);       // dx = ax (X coord)
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op27/X@0x4F0E: RETN onto PUSHed mode word"); return; }
    uint16_t di_y = v2_vm_dispatch_30c98(vm, mode1 >> 3, 0x4F14, &ch_intr);  // di = ax (Y coord)
    if (ch_intr) return;   // clean
    // №40: X lives in DX (MOV dx,ax @0x4F11) across the Y fetch; a ch4 Path1
    // fetch destroys DX via MUL edx, and MOV si,dx @0x4F19 then feeds the
    // multiply's high half to the tile lookup — replicate that.
    if (vm.ch4_mul_clobber) si_x = vm.ch4_mul_dx;
    // sub_141a7: tile type lookup
    uint16_t tile_type = v2_vm_tile_type_141a7(vm, si_x, di_y);
    // si = tile_type; read mode2; JMP sub_154bf
    uint8_t mode2 = vm.read_u8();
    v2_vm_setter_154bf(vm, tile_type, mode2);
}

// 0x59 (sub_146de): Add acc to indexed field. 1 byte.
void v2_vm_op_59_add_self(V2VM& vm) {
    uint8_t idx = vm.read_u8();
    uint16_t lookup = (uint16_t)(idx - LUT_FIELD_OFF);
    uint16_t si = vm.g.word(lookup);
    si += vm.global_r(DS_CUR_OBJ);
    uint16_t addr = (uint16_t)(si + OBJ_FIELD_BASE);
    vm.ds_write(addr, vm.ds_read(addr) + vm.acc);
}

// 0xC2 (sub_15268): Write acc to animation state table. 0 bytes.
// ds:[obj+0x16C5] * 14 + 0x25F6 = target address; write acc there.
void v2_vm_op_C7_spawn_rec_0(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint16_t idx = vm.obj_at(si).spawn_idx();
    if (idx & 0x8000) return;
    uint16_t offset = idx * 0x0E;
    vm.ds_write(offset + DS_SPAWN_TABLE, vm.acc);
}

// 0xD2 (sub_1287a): Password system setup. 0 bytes. Reads level password from table.
void v2_vm_op_D2_pw_chars(V2VM& vm) {
    // si = word_2AA8D (current level index) = DS:0x25AD
    uint16_t si = vm.ds_read(DS_LEVEL);
    // LVX slots carry their password in the trailer (the ds:0x85A5
    // table has no row for them).
    if (const V2LvxEntry* lx = v2_lvx_find(si)) {
        vm.ds_write(DS_PW_CHAR0, lx->pw[0] & 0x7F);
        vm.ds_write(DS_PW_CHAR1, lx->pw[1] & 0x7F);
        vm.ds_write(DS_PW_CHAR2, lx->pw[2] & 0x7F);
        vm.ds_write(DS_PW_CHAR3, lx->pw[3] & 0x7F);
        return;
    }
    si <<= 2; // * 4 (4 bytes per password entry)
    // Read 4 password characters from table at ds:[(uint16_t)(si - 0x7A5B + N)]
    uint8_t c0 = vm.g.byte((uint16_t)(si - 0x7A5B)) & 0x7F;
    uint8_t c1 = vm.g.byte((uint16_t)(si - 0x7A5A)) & 0x7F;
    uint8_t c2 = vm.g.byte((uint16_t)(si - 0x7A59)) & 0x7F;
    uint8_t c3 = vm.g.byte((uint16_t)(si - 0x7A58)) & 0x7F;
    // Write to password display words: word_287F0..287F6 = DS:0x0310..0x0316
    vm.ds_write(DS_PW_CHAR0, c0);
    vm.ds_write(DS_PW_CHAR1, c1);
    vm.ds_write(DS_PW_CHAR2, c2);
    vm.ds_write(DS_PW_CHAR3, c3);
}

// 0x4B (sub_16252): OR flag 0x2000 on object. 0 bytes.
// si=ds:0x42; ds:[si+0x1585] |= 0x2000
void v2_vm_op_4B_set_flags_2000h(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    vm.obj_at(si).flags(vm.obj_at(si).flags() | OBJF_TO_GROUND);
}

// 0x19 (sub_14428): Set anim state. 2 bytes.
// ax=es:[bx]; bx+=2; ds:[obj+0x1A0D]=ax; ds:[obj+0x1A35]=1
void v2_vm_op_19_anim(V2VM& vm) {
    uint16_t val = vm.read_u16();
    vm.self().anim_pc(val);
    vm.self().anim_timer(1);
}

void v2_vm_op_2F_anim_step(V2VM& vm) {
    v2_vm_anim_interp_1303a(vm);
    v2_vm_anim_tail_135cf(vm);
}

// 0x96 (sub_14675): Store acc to obj field 0x1995. 0 bytes.
void v2_vm_op_96_set_partner(V2VM& vm) {
    vm.self().partner(vm.acc);
}

// 0x56 (sub_14686): Store acc to indexed field. 1 byte.
void v2_vm_op_56_store_self(V2VM& vm) {
    uint16_t idx = vm.read_u8();
    uint16_t lookup = (uint16_t)(idx - LUT_FIELD_OFF);
    uint16_t si = vm.g.word(lookup);
    si += vm.global_r(DS_CUR_OBJ);
    vm.ds_write((uint16_t)(si + OBJ_FIELD_BASE), vm.acc);
}

// 0x58 (sub_146b4): Store acc to indexed+0x1995 field. 1 byte.
void v2_vm_op_58_store_partner(V2VM& vm) {
    uint16_t idx = vm.read_u8();
    uint16_t lookup = (uint16_t)(idx - LUT_FIELD_OFF);
    uint16_t di = vm.g.word(lookup);
    di += vm.ds_read(vm.global_r(DS_CUR_OBJ) + OBJ_PARTNER);
    vm.ds_write((uint16_t)(di + OBJ_FIELD_BASE), vm.acc);
    vm.di_track = di;   // orig: slot address in DI
}

// 0x5A (sub_14704): Add acc to value at address. 2 bytes.
void v2_vm_op_5A_add_glob(V2VM& vm) {
    uint16_t addr = vm.read_u16();
    uint16_t val = vm.ds_read(addr);
    vm.ds_write(addr, val + vm.acc);
}

// 0x60 (sub_147bf): AND value at address with acc. 2 bytes.
void v2_vm_op_60_and_glob(V2VM& vm) {
    uint16_t addr = vm.read_u16();
    vm.ds_write(addr, vm.ds_read(addr) & vm.acc);
}

// 0x62 (sub_147e7): OR indexed field with acc. 1 byte.
void v2_vm_op_62_or_self(V2VM& vm) {
    uint16_t idx = vm.read_u8();
    uint16_t lookup = (uint16_t)(idx - LUT_FIELD_OFF);
    uint16_t si = vm.g.word(lookup);
    si += vm.global_r(DS_CUR_OBJ);
    uint16_t addr = (uint16_t)(si + OBJ_BBOX_Y0);
    vm.ds_write(addr, vm.ds_read(addr) | vm.acc);
}

// 0x67 (sub_1484b): XOR indexed+0x1995 field with acc. 1 byte.
// Original: XOR [di+14E5h], ax (NOT AND!)
void v2_vm_op_67_xor_partner(V2VM& vm) {
    uint16_t idx = vm.read_u8();
    uint16_t lookup = (uint16_t)(idx - LUT_FIELD_OFF);
    uint16_t di = vm.g.word(lookup);
    di += vm.ds_read(vm.global_r(DS_CUR_OBJ) + OBJ_PARTNER);
    uint16_t addr = (uint16_t)(di + OBJ_FIELD_BASE);
    vm.ds_write(addr, vm.ds_read(addr) ^ vm.acc);
    vm.di_track = di;   // orig: slot address in DI
}

// 0x18 (sub_14409): carried by its partner at the offset of 2 signed bytes. 2 bytes.
// ds:[obj+0x141D]=ds:[obj+0x1995]; vx=CBW(byte); ds:[obj+0x1945]=vx; vy=CBW(byte); ds:[obj+0x196D]=vy
void v2_vm_op_18_vel_tbl_partner(V2VM& vm) {
    vm.self().moved_by(vm.self().partner());
    int8_t vx = (int8_t)vm.read_u8();
    vm.self().vel_x((uint16_t)sext8(vx));
    int8_t vy = (int8_t)vm.read_u8();
    vm.self().vel_y((uint16_t)sext8(vy));
}

// 0x9A (sub_14b60→sub_15445): Bit test with indexed field + 0x1995. 2 bytes consumed. Sets acc.
// Reads: byte idx1 (bitmask), byte idx2 (field index)
// di = table[idx2] + ds:[obj+0x1995]; val = ds:[di+0x14E5]; mask = ds:[idx1-0x6C34]
// acc = (val & mask) ? 1 : 0
void v2_vm_op_9A_load_bit_partner(V2VM& vm) {
    vm.acc = v2_vm_bittest_15445(vm);
}

// 0x99 (sub_14b59→sub_1542a): Bit test. 3 bytes consumed (1+2). Sets acc to 0 or 1.
// Original: read byte idx, read word addr, val=ds:[addr], mask=ds:[(idx-0x6C34)], acc = (val&mask)?1:0
// sub_14b4b calls sub_153ea:
// ax = es:[bx]; INC bx; AND ax,0xFF → idx
// PUSH ax; ax = es:[bx]; ADD bx,2 → val (WORD from bytecode, NOT ds:[addr]!)
// POP si=idx; AND ax, ds:[si-0x6C34] → bit test of bytecode value
// JZ → ax=0; else ax=1; MOV ds:8A, ax
void v2_vm_op_97_load_bit_imm(V2VM& vm) {
    vm.acc = v2_vm_bittest_153ea(vm);
}

// 0x99 (sub_14b59→sub_1542a): bit test of ds:[addr]. 3 bytes.
// byte idx + word addr → val=ds:[addr], mask=ds:[idx-0x6C34], acc=(val&mask)?1:0
void v2_vm_op_99_load_bit_glob(V2VM& vm) {
    vm.acc = v2_vm_bittest_1542a(vm);
}

// 0x54 (sub_14652): Load accumulator from indexed field + ds:[obj+0x1995] offset. 1 byte.
// Like sub_15485 but adds ds:[obj+0x1995] to the table lookup result.
void v2_vm_op_54_load_partner(V2VM& vm) {
    uint16_t idx = vm.read_u8();
    uint16_t lookup_addr = (uint16_t)(idx - LUT_FIELD_OFF);
    uint16_t di = vm.g.word(lookup_addr);
    uint16_t obj = vm.global_r(DS_CUR_OBJ);
    di += vm.g.obj_at(obj).partner();
    vm.acc = vm.g.word((uint16_t)(di + OBJ_FIELD_BASE));
    vm.di_track = di;   // orig: slot address in DI
}

// 0x57 (sub_146a3): Store acc to address. 2 bytes.
// si=es:[bx]; bx+=2; ax=ds:0x8A; ds:[si]=ax
void v2_vm_op_57_store_glob(V2VM& vm) {
    uint16_t addr = vm.read_u16();
    v2_probe_op_57(vm, addr);               // the stores into the item slots (first 500) and into the mute words
    vm.ds_write(addr, vm.acc);
}

// 0xBD (sub_1469e): SHL acc << 8, then store (falls through to 0x57).
// SHL ds:0x8A, 8; then si=es:[bx]; bx+=2; ds:[si]=ds:0x8A
void v2_vm_op_BD_shl8_glob(V2VM& vm) {
    vm.acc <<= 8;
    uint16_t addr = vm.read_u16();
    vm.ds_write(addr, vm.acc);
}

// ============================================================================
// Load accumulator opcodes — exact replicas
// ============================================================================

// 0x51: load literal word to accumulator
void v2_vm_op_51_load_imm(V2VM& vm) {
    vm.acc = vm.read_u16();
}

// 0x52: load indexed field to accumulator
void v2_vm_op_52_load_self(V2VM& vm) {
    vm.acc = v2_vm_read_indexed_field(vm);
}

// 0x53: load indirect to accumulator
void v2_vm_op_53_load_glob(V2VM& vm) {
    vm.acc = v2_vm_read_indirect(vm);
}

// (old 0x9C stub removed — the full implementation is v2_vm_op_9C_setbit_self above)

// 0x3D (sub_14532): Palette set. 3 bytes. Writes RGB*2 to ds:0x342-0x344.
// Then OR ds:0x7EFD |= 1, ds:0x7EFE = 4, ds:0x7F00 = 0x8202, JMP sub_10e99.
void v2_vm_op_3D_pal_shade(V2VM& vm) {
    uint8_t r = vm.read_u8();
    uint8_t g = vm.read_u8();
    uint8_t b = vm.read_u8();
    vm.ds_write_b(DS_PAL_SHADE_R, (uint8_t)(r << 1));
    vm.ds_write_b(DS_PAL_SHADE_G, (uint8_t)(g << 1));
    vm.ds_write_b(DS_PAL_SHADE_B, (uint8_t)(b << 1));
    uint8_t flags = vm.g.pal_flags_b();
    vm.ds_write_b(DS_PAL_FLAGS, flags | PALF_SHADE);
    vm.ds_write(DS_PAL_REQ, 4);
    vm.ds_write(DS_PAL_SRC_PTR, DS_PAL_OUT);
    v2_vm_pal_correct_10e99(vm);
}

// 0x34 (sub_150b5): Find nearest player + position delta + dual sub_154bf dispatch.
// Iterates objects 0,2,4 (3 players), finds nearest by Manhattan distance.
// Then falls through to 0x16's logic (loc_1510E).
// Consumes same bytes as 0x16: 1 mode byte + N + M.
void v2_vm_op_34_delta_nearest_vik(V2VM& vm) {
    uint16_t di = vm.global_r(DS_CUR_OBJ); // current object
    // Exact replica of orig sub_150b5 (the mk_16 f950 divergence):
    //   50C1: the candidates are the living, CMP [si+15ADh],0 (OBJ_HEALTH);
    //   50EA: ds:3CA is written INSIDE the loop only on improvement — a
    //         scan where nobody qualifies leaves the PREVIOUS search's
    //         value in place (no unconditional post-loop store);
    //   50F6: the delta target si is re-read from ds:3CA afterwards.
    uint16_t best_dist = 0xFFFF;                         // 50B5 mov ax,FFFF / 50B8 dx=ax
    for (uint16_t si = 0; si < 6; si += 2) {             // 50BE..50F4
        if (vm.obj_at(si).health() == 0)     // 50C1 cmp [si+15AD],0
            continue;                                    // 50C6 jz
        int16_t dx_val = (int16_t)(vm.obj_at(di).world_x() - vm.obj_at(si).world_x());
        if (dx_val < 0) dx_val = -dx_val;                // 50D0/50D2 jns/neg
        int16_t dy_val = (int16_t)(vm.obj_at(di).world_y() - vm.obj_at(si).world_y());
        if (dy_val < 0) dy_val = -dy_val;                // 50DE/50E0
        uint16_t dist = (uint16_t)((uint16_t)dx_val + (uint16_t)dy_val); // 50E2 add ax,cx
        if (dist < best_dist) {                          // 50E4/50E6 cmp/jnb (unsigned)
            best_dist = dist;                            // 50E8 mov dx,ax
            vm.ds_write(DS_SEARCH_BEST, si);             // 50EA mov ds:3CA,si
        }
    }
    uint16_t si_sub = vm.ds_read(DS_SEARCH_BEST);        // 50F6 mov si,ds:3CA

    // loc_1510E: same as 0x16
    int16_t x_delta;
    if (vm.obj_at(di).flags() & OBJF_HFLIP) {
        x_delta = (int16_t)(vm.obj_at(di).world_x() - vm.obj_at(si_sub).world_x());
    } else {
        x_delta = (int16_t)(vm.obj_at(si_sub).world_x() - vm.obj_at(di).world_x());
    }
    vm.ds_write(DS_TEXT_COL, (uint16_t)x_delta);

    int16_t y_delta;
    if (vm.obj_at(di).flags() & OBJF_VFLIP) {
        y_delta = (int16_t)(vm.obj_at(di).world_y() - vm.obj_at(si_sub).world_y());
    } else {
        y_delta = (int16_t)(vm.obj_at(si_sub).world_y() - vm.obj_at(di).world_y());
    }
    vm.ds_write(DS_TEXT_ROW, (uint16_t)y_delta);

    // Read mode byte + dual dispatch
    uint8_t mode = vm.read_u8();
    v2_vm_setter_154bf(vm, (uint16_t)x_delta, mode);
    v2_vm_setter_154bf(vm, (uint16_t)y_delta, mode >> 3);
    vm.di_track = di;   // orig: di=[0x42] from entry; setters leave DI
}

// 0x16 (sub_15106): Position delta computation + dual sub_154bf dispatch.
// Reads 1 mode byte, then dispatches twice (X axis, Y axis) through off_30CA2.
// Total bytes consumed: 1 (mode) + N (X handler) + M (Y handler).
void v2_vm_op_16_delta_partner(V2VM& vm) {
    uint16_t di = vm.global_r(DS_CUR_OBJ);
    uint16_t si_sub = vm.obj_at(di).partner(); // sub-object index

    // Compute X delta based on hflip flag (bit 6 = 0x40) → write to DS:0x6C
    int16_t x_delta;
    if (vm.obj_at(di).flags() & OBJF_HFLIP) {
        x_delta = (int16_t)(vm.obj_at(di).world_x() - vm.obj_at(si_sub).world_x());
    } else {
        x_delta = (int16_t)(vm.obj_at(si_sub).world_x() - vm.obj_at(di).world_x());
    }
    vm.ds_write(DS_TEXT_COL, (uint16_t)x_delta); // MOV ds:6Ch, ax

    // Compute Y delta based on vflip flag (bit 7 = 0x80) → write to DS:0x6E
    int16_t y_delta;
    if (vm.obj_at(di).flags() & OBJF_VFLIP) {
        y_delta = (int16_t)(vm.obj_at(di).world_y() - vm.obj_at(si_sub).world_y());
    } else {
        y_delta = (int16_t)(vm.obj_at(si_sub).world_y() - vm.obj_at(di).world_y());
    }
    vm.ds_write(DS_TEXT_ROW, (uint16_t)y_delta); // MOV ds:6Eh, ax

    // Read mode byte
    uint8_t mode = vm.read_u8();

    // First dispatch: si = ds:0x6C, then sub_154bf
    v2_vm_setter_154bf(vm, vm.ds_read(DS_TEXT_COL), mode);

    // Second dispatch: si = ds:0x6E, then sub_154bf (mode >> 3)
    v2_vm_setter_154bf(vm, vm.ds_read(DS_TEXT_ROW), mode >> 3);
    vm.di_track = di;   // orig: di=[0x42] from entry; setters leave DI alone
}

// 0xA3 (sub_14d3d): conditional OR mask to DS address. 3 bytes (1 byte idx + 2 byte addr).
// If acc != 0: acc = ds:[idx - 0x6C34] (load mask from table).
// Then: ds:[addr] |= acc.
void v2_vm_op_A3_ormask_glob(V2VM& vm) {
    uint8_t idx = vm.read_u8();
    if (vm.acc != 0) {
        vm.acc = vm.g.word((uint16_t)(idx - LUT_BIT_MASK));
    }
    uint16_t addr = vm.read_u16();
    vm.ds_write(addr, vm.ds_read(addr) | vm.acc);
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/vm_ops_logic.inc"
#endif
