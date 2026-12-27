// vm_ops_compare.cpp — the script VM's opcodes that test and branch: the accumulator against a value, the bit tests,
// the viewport checks.
#include <cstdint>
#include "engine/vm_ops_compare.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/vm_ops.h"
#include "engine/words.h"
#include "engine/x86.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"

// Viewport check helper (used by 0xCC, 0xCD, 0xCE)
static bool v2_vm_viewport_check(V2VM& vm, uint16_t si) {
    uint16_t obj_x = vm.obj_at(si).world_x();
    uint16_t obj_y = vm.obj_at(si).world_y();
    uint16_t vp_x = vm.ds_read(DS_VIEWPORT_X);
    uint16_t vp_y = vm.ds_read(DS_VIEWPORT_Y);
    int16_t ax = (int16_t)(vp_x + 0x1F);
    if (ax >= (int16_t)obj_x) return false;
    ax += (int16_t)(vm.g.eng.view_w - 0x3E);   // 0x102: the right bound vp + 0x121 = W - 0x1F
    if (ax < (int16_t)obj_x) return false;
    ax = (int16_t)(vp_y + 0x1F);
    if (ax >= (int16_t)obj_y) return false;
    ax += 0x72;
    if (ax < (int16_t)obj_y) return false;
    return true;
}

// 0xCC (sub_152de): viewport check (self). PUSH 0: within→off_30C92[0]=0x42CF (simple jump), outside→off_30C94[0]=0x5318 (skip2). 2 bytes.
void v2_vm_op_CC_j_in_viewport_self(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    if (v2_vm_viewport_check(vm, si)) { v2_vm_do_jump(vm); }
    else { vm.pc += 2; }
}

// 0xCD (sub_152ca): viewport check (linked obj). PUSH 0: within→off_30C92[0]=0x42CF (simple jump), outside→off_30C94[0]=0x5318 (skip2). 2 bytes.
void v2_vm_op_CD_j_in_viewport_partner(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    si = vm.obj_at(si).partner();
    if (v2_vm_viewport_check(vm, si)) { v2_vm_do_jump(vm); }
    else { vm.pc += 2; }
}

// 0x7C (sub_1491b): Signed >= literal (2B). acc >= val → JUMP. acc < val → skip 2.
void v2_vm_op_7C_jge_imm(V2VM& vm) {
    uint16_t val = v2_vm_read_literal(vm);
    if ((int16_t)vm.acc >= (int16_t)val) {
        v2_vm_do_jump(vm);
    } else {
        vm.pc += 2;
    }
}

// 0x7F (sub_14963): Signed >= indexed+1995 (1B). acc >= val → JUMP. Variant A.
void v2_vm_op_7F_jge_partner(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field_1995(vm);
    if ((int16_t)vm.acc >= (int16_t)val) {
        v2_vm_do_jump(vm);
    } else {
        vm.pc += 2;
    }
}

// 0x80 (sub_1497b): Signed >= random (0B). acc >= val → JUMP. Variant A.
void v2_vm_op_80_jge_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    if ((int16_t)vm.acc >= (int16_t)val) {
        v2_vm_do_jump(vm);
    } else {
        vm.pc += 2;
    }
}

// 0x85 (sub_149f3): Signed >= random (0B). acc >= val → SKIP 2. Variant B.
void v2_vm_op_85_jl_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    if ((int16_t)vm.acc >= (int16_t)val) {
        vm.pc += 2;
    } else {
        v2_vm_do_jump(vm);
    }
}

// 0x81 (sub_14993): Signed >= literal (2B). acc >= val → SKIP 2. acc < val → jump. Variant B.
void v2_vm_op_81_jl_imm(V2VM& vm) {
    uint16_t val = v2_vm_read_literal(vm);
    if ((int16_t)vm.acc >= (int16_t)val) {
        vm.pc += 2;
    } else {
        v2_vm_do_jump(vm);
    }
}

// 0x1C (sub_1443d): If ds:[obj+0x1A35] != 0 → skip 2, else jump. 0 bytes.
void v2_vm_op_1C_j_anim_timer_zero(V2VM& vm) {
    if (vm.self().anim_timer() != 0) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0xB2 (sub_14e37): sub_153ea (3 bytes bit test) + conditional.
// If ne → skip 2, eq → call-jump.
void v2_vm_op_B2_calle_bit_imm(V2VM& vm) {
    uint16_t result = v2_vm_bittest_153ea(vm);
    if (result != vm.acc) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}

// 0x7E (sub_1494b): Signed >= comparison with indirect value (2 bytes).
// acc >= val (signed) → jump, else skip 2.
void v2_vm_op_7E_jge_glob(V2VM& vm) {
    uint16_t val = v2_vm_read_indirect(vm);
    [[maybe_unused]] int16_t dx = (int16_t)vm.acc - (int16_t)val;
    if ((int16_t)vm.acc >= (int16_t)val) {
        v2_vm_do_jump(vm);
    } else {
        vm.pc += 2;
    }
}

// 0x83 (sub_149c3): Signed < comparison with indirect value (2 bytes).
// acc < val (signed) → jump, acc >= val → skip 2. Opposite of 0x7E.
void v2_vm_op_83_jl_glob(V2VM& vm) {
    uint16_t val = v2_vm_read_indirect(vm);
    if ((int16_t)vm.acc < (int16_t)val) {
        v2_vm_do_jump(vm);
    } else {
        vm.pc += 2;
    }
}

// 0xAD (sub_14de4): sub_153ea bit test (3 bytes) + if eq → skip 2, ne → jump.
// Opposite of 0xB2 (which does call-jump instead of jump).
void v2_vm_op_AD_jne_bit_imm(V2VM& vm) {
    uint16_t result = v2_vm_bittest_153ea(vm);
    if (result == vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0xCF (sub_152c6): Viewport bounds check on sub-object → outside viewport: jump, within: skip 2.
// Checks ds:[obj+0x1995] object's X/Y against viewport ds:0x44/0x46.
// PUSH 2 → if within: off_30C92[2] = skip 2, if outside: off_30C94[2] = jump
void v2_vm_op_CF_j_not_in_viewport_partner(V2VM& vm) {
    uint16_t si_obj = vm.global_r(DS_CUR_OBJ);
    uint16_t si = vm.obj_at(si_obj).partner(); // sub-object

    uint16_t vp_x = vm.ds_read(DS_VIEWPORT_X);
    uint16_t vp_y = vm.ds_read(DS_VIEWPORT_Y);
    uint16_t obj_x = vm.obj_at(si).world_x();
    uint16_t obj_y = vm.obj_at(si).world_y();

    bool within = true;
    // X bounds: vp_x + 0x1F <= obj_x AND vp_x + 0x1F + 0x102 >= obj_x (0x1F + 0x102 = W - 0x1F)
    if ((int16_t)(vp_x + 0x1F) >= (int16_t)obj_x) within = false;
    if ((int16_t)(vp_x + (vm.g.eng.view_w - 0x1F)) < (int16_t)obj_x) within = false;
    // Y bounds: vp_y + 0x1F <= obj_y AND vp_y + 0x1F + 0x72 >= obj_y
    if (within) {
        if ((int16_t)(vp_y + 0x1F) >= (int16_t)obj_y) within = false;
        if ((int16_t)(vp_y + 0x1F + 0x72) < (int16_t)obj_y) within = false;
    }

    // PUSH 2: off_30C92[2] = skip 2 (within), off_30C94[2] = jump (outside)
    if (within) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0x6A (sub_1488b): Unsigned >= comparison with INDIRECT value (2 bytes).
// CALL sub_1549a (read indirect, 2B) → acc >= val → jump, else skip 2.
void v2_vm_op_6A_jae_glob(V2VM& vm) {
    uint16_t val = v2_vm_read_indirect(vm); // sub_1549a: 2 bytes
    if (vm.acc >= val) {
        v2_vm_do_jump(vm);
    } else {
        vm.pc += 2;
    }
}

// 0xA8 (sub_14d91): sub_153ea bit test (3 bytes). If ne → skip 2, eq → jump.
// sub_153ea: byte idx + word VALUE (bytecode literal, NOT ds:[addr]!) → test
void v2_vm_op_A8_je_bit_imm(V2VM& vm) {
    uint16_t result = v2_vm_bittest_153ea(vm);
    if (result != vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0xB3 (sub_14e47): sub_15403 bit test (2B, pattern B). If ne → skip 2, eq → call-jump.
void v2_vm_op_B3_calle_bit_self(V2VM& vm) {
    uint16_t result = v2_vm_bittest_15403(vm);
    if (result != vm.acc) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}

// 0x6E (sub_148d3): indexed field (sub_15485, 1B), unsigned acc < val → jump, else skip 2.
void v2_vm_op_6E_jb_self(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field(vm);
    if (vm.acc < val)
        v2_vm_do_jump(vm);
    else
        vm.pc += 2;
}

// 0x70 (sub_148f7): indexed+1995 (sub_154a3, 1B), unsigned acc < val → jump, else skip 2.
void v2_vm_op_70_jb_partner(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field_1995(vm);
    if (vm.acc < val)
        v2_vm_do_jump(vm);
    else
        vm.pc += 2;
}

// 0x75 (sub_14a3b): indexed+1995 (sub_154a3, 1B), val != acc → skip 2, val == acc → jump.
void v2_vm_op_75_je_partner(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field_1995(vm);
    if (val != vm.acc)
        vm.pc += 2;
    else
        v2_vm_do_jump(vm);
}

// 0x7A (sub_14a8b): indexed+1995 (sub_154a3, 1B), val == acc → skip 2, val != acc → jump.
void v2_vm_op_7A_jne_partner(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field_1995(vm);
    if (val == vm.acc)
        vm.pc += 2;
    else
        v2_vm_do_jump(vm);
}

// 0x84 (sub_149db): indexed+1995 (sub_154a3, 1B), signed acc >= val → skip 2, else → jump.
void v2_vm_op_84_jl_partner(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field_1995(vm);
    if ((int16_t)vm.acc >= (int16_t)val)
        vm.pc += 2;
    else
        v2_vm_do_jump(vm);
}

// 0xCE (sub_152d6): Viewport visibility check. 2 bytes (jump target).
// Checks if object at ds:0x42 is within extended viewport bounds.
// In viewport → off_30C92[2] = skip 2. Not in viewport → off_30C94[2] = jump.
// Viewport check: (ds:0x44+0x1F < obj_X < ds:0x44+0x121) AND (ds:0x46+0x1F < obj_Y < ds:0x46+0x91)
void v2_vm_op_CE_j_not_in_viewport_self(V2VM& vm) {
    uint16_t si = vm.global_r(DS_CUR_OBJ);
    uint16_t obj_x = vm.obj_at(si).world_x();
    uint16_t obj_y = vm.obj_at(si).world_y();
    uint16_t vp_x = vm.ds_read(DS_VIEWPORT_X);
    uint16_t vp_y = vm.ds_read(DS_VIEWPORT_Y);

    // Check X: (vp_x + 0x1F) < obj_x AND obj_x < (vp_x + 0x121)
    // Check Y: (vp_y + 0x1F) < obj_y AND obj_y < (vp_y + 0x91)
    bool in_viewport = true;
    int16_t ax = (int16_t)(vp_x + 0x1F);
    if (ax >= (int16_t)obj_x) in_viewport = false;
    else {
        ax += (int16_t)(vm.g.eng.view_w - 0x3E);   // 0x102: the right bound vp + 0x121 = W - 0x1F
        if (ax < (int16_t)obj_x) in_viewport = false;
    }
    if (in_viewport) {
        ax = (int16_t)(vp_y + 0x1F);
        if (ax >= (int16_t)obj_y) in_viewport = false;
        else {
            ax += 0x72;
            if (ax < (int16_t)obj_y) in_viewport = false;
        }
    }

    if (in_viewport) {
        // off_30C92[2] = loc_15318 = skip 2
        vm.pc += 2;
    } else {
        // off_30C94[2] = sub_142cf = jump
        v2_vm_do_jump(vm);
    }
}

// 0x6D (sub_148c1): sub_1547e (literal, 2B). Unsigned acc < val → jump, acc >= val → skip 2.
void v2_vm_op_6D_jb_imm(V2VM& vm) {
    uint16_t val = v2_vm_read_literal(vm);
    if (vm.acc < val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// ============================================================================
// Missing compare+branch opcodes — all verified against seg000 original.
// Each follows pattern: read value via dispatch, compare with acc, branch.
// ============================================================================

// 0x6B (sub_1489d): indexed+1995, unsigned acc >= val → jump. 1B + 2B jump.
// Verified: seg000 lines 10075-10084.
void v2_vm_op_6B_jae_partner(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field_1995(vm);
    if (vm.acc >= val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0x6C (sub_148af): random, unsigned acc >= val → jump. 0B + 2B jump.
// Verified: seg000 lines 10093-10102.
void v2_vm_op_6C_jae_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    if (vm.acc >= val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0x6F (sub_148e5): indirect, unsigned acc < val → jump. 2B + 2B jump.
// Verified: seg000 lines 10147-10156.
void v2_vm_op_6F_jb_glob(V2VM& vm) {
    uint16_t val = v2_vm_read_indirect(vm);
    if (vm.acc < val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0x71 (sub_14909): random, unsigned acc < val → jump. 0B + 2B jump.
// Verified: seg000 lines 10183-10192.
void v2_vm_op_71_jb_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    if (vm.acc < val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0x76 (sub_14a4b): random, eq → jump, ne → skip 2. 0B + 2B jump.
// Verified: seg000 lines 10539-10547. CMP ax(val), ds:8Ah(acc); JNZ skip.
void v2_vm_op_76_je_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    if (vm.acc == val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0x7B (sub_14a9b): random, ne → jump, eq → skip 2. 0B + 2B jump.
// Verified: seg000 lines 10624+. CMP ax(val), ds:8Ah(acc); JZ skip.
void v2_vm_op_7B_jne_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    if (vm.acc != val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0x89 (sub_14adb): indexed+1995, ne → skip, eq → call-jump. 1B + 2B jump.
// Verified: seg000 lines ~10750. CMP ax(val), ds:8Ah(acc); JNZ skip; JMP sub_142C1.
void v2_vm_op_89_calle_partner(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field_1995(vm);
    if (vm.acc == val) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x8A (sub_14aeb): random, ne → skip, eq → call-jump. 0B + 2B jump.
// Verified: seg000 lines ~10768. CMP ax(val), ds:8Ah(acc); JNZ skip; JMP sub_142C1.
void v2_vm_op_8A_calle_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    if (vm.acc == val) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x8D (sub_14b1b): indirect, eq → skip, ne → call-jump. 2B + 2B jump.
// Verified: seg000 lines ~10804. CMP ax(val), ds:8Ah(acc); JZ skip; JMP sub_142C1.
void v2_vm_op_8D_callne_glob(V2VM& vm) {
    uint16_t val = v2_vm_read_indirect(vm);
    if (vm.acc != val) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x8E (sub_14b2b): indexed+1995, eq → skip, ne → call-jump. 1B + 2B jump.
// Verified: seg000 lines ~10822. CMP ax(val), ds:8Ah(acc); JZ skip; JMP sub_142C1.
void v2_vm_op_8E_callne_partner(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field_1995(vm);
    if (vm.acc != val) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0x8F (sub_14b3b): random, eq → skip, ne → call-jump. 0B + 2B jump.
// Verified: seg000 lines ~10840. CMP ax(val), ds:8Ah(acc); JZ skip; JMP sub_142C1.
void v2_vm_op_8F_callne_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm);
    if (vm.acc != val) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0xB1 (sub_14e24): random&1, ne → jump, eq → skip. 0B + 2B jump.
// Verified: seg000 lines 11320-11329. sub_12312; AND 1; CMP; JZ skip; JMP jump.
void v2_vm_op_B1_jne_bit_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm) & 1;
    if (val != vm.acc) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0xB4 (sub_14e57): sub_1542a addr bit, eq → call-jump, ne → skip.
// Verified: seg000 lines 11372-11380. sub_1542a: idx+addr → val=ds:[addr], mask=[idx-6C34], test.
void v2_vm_op_B4_calle_bit_glob(V2VM& vm) {
    uint8_t idx = vm.read_u8();
    uint16_t addr = vm.read_u16();
    uint16_t mask = vm.g.word((uint16_t)(idx - LUT_BIT_MASK));
    uint16_t result = (vm.ds_read(addr) & mask) ? 1 : 0;
    if (result == vm.acc) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0xB7 (sub_14e8a): sub_153ea literal bit, ne → call-jump, eq → skip.
// Verified: seg000 lines 11424-11432. sub_153ea: idx + literal → mask=[idx-6C34], test.
void v2_vm_op_B7_callne_bit_imm(V2VM& vm) {
    uint16_t result = v2_vm_bittest_153ea(vm);
    if (result != vm.acc) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0xB9 (sub_14eaa): sub_1542a addr bit, ne → call-jump, eq → skip.
// Verified: seg000 lines 11458-11466. sub_1542a: idx+addr → ds:[addr] & mask.
void v2_vm_op_B9_callne_bit_glob(V2VM& vm) {
    uint8_t idx = vm.read_u8();
    uint16_t addr = vm.read_u16();
    uint16_t mask = vm.g.word((uint16_t)(idx - LUT_BIT_MASK));
    uint16_t result = (vm.ds_read(addr) & mask) ? 1 : 0;
    if (result != vm.acc) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0xBA (sub_14eba): sub_15445 indexed+1995 bit, ne → call-jump, eq → skip.
// Verified: seg000 lines 11475-11483. sub_15445: 2 bytes → field_A + 14E5, mask, test.
void v2_vm_op_BA_callne_bit_partner(V2VM& vm) {
    uint16_t result = v2_vm_bittest_15445(vm);
    if (result != vm.acc) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0xBB (sub_14eca): random&1, ne → call-jump, eq → skip.
// Verified: seg000 lines 11492-11501. sub_12312; AND 1; CMP; JZ skip; JMP sub_142C1.
void v2_vm_op_BB_callne_bit_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm) & 1;
    if (val != vm.acc) { v2_vm_do_call_jump(vm); } else { vm.pc += 2; }
}

// 0xAC (sub_14dd1): random&1 eq → jump, ne → skip. 0B + 2B jump.
// Verified: seg000 lines 11234-11243. sub_12312; AND ax,1; CMP ax,acc; JNZ skip; JMP jump.
void v2_vm_op_AC_je_bit_rand(V2VM& vm) {
    uint16_t val = v2_vm_read_random(vm) & 1;
    if (val == vm.acc) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0x69 (sub_14879): sub_15485 (indexed field, 1B). Unsigned acc >= val → jump, else skip 2.
void v2_vm_op_69_jae_self(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field(vm);
    if (vm.acc >= val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// 0xB0 (sub_14e14): sub_15445 (indexed+1995 bit test, 2 bytes) + eq→skip, ne→jump.
void v2_vm_op_B0_jne_bit_partner(V2VM& vm) {
    // sub_15445: 2 bytes consumed
    uint16_t val = v2_vm_bittest_15445(vm);
    if (val == vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0x7D (sub_14933): Signed >= indexed field (1 byte). acc >= val → jump, else skip 2.
void v2_vm_op_7D_jge_self(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field(vm);
    if ((int16_t)vm.acc >= (int16_t)val) {
        v2_vm_do_jump(vm);
    } else {
        vm.pc += 2;
    }
}

// 0xB5 (sub_14e67): sub_15445 (indexed+1995 bit test, 2 bytes). If ne → skip 2, eq → call-jump.
void v2_vm_op_B5_calle_bit_partner(V2VM& vm) {
    uint16_t result = v2_vm_bittest_15445(vm);
    if (result != vm.acc) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}

// 0xAA (sub_14db1): sub_1542a (ds:[addr] bit test, 3 bytes). ne → skip 2, eq → jump.
void v2_vm_op_AA_je_bit_glob(V2VM& vm) {
    uint16_t result = v2_vm_bittest_1542a(vm);
    if (result != vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0xAE (sub_14df4): sub_15403 bit test (2B, pattern B). If eq → skip 2, ne → jump.
void v2_vm_op_AE_jne_bit_self(V2VM& vm) {
    uint16_t result = v2_vm_bittest_15403(vm);
    if (result == vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0x87 (sub_14abb): Indexed field (1 byte) conditional. ne → skip 2, eq → call-jump.
void v2_vm_op_87_calle_self(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field(vm); // sub_15485: 1 byte
    if (val != vm.acc) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}

// 0x82 (sub_149ab): Signed >= comparison with indexed field (1 byte).
// If acc >= val (signed) → skip 2, else → jump. (acc < val → jump)
void v2_vm_op_82_jl_self(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field(vm);
    if ((int16_t)vm.acc >= (int16_t)val) {
        vm.pc += 2;
    } else {
        v2_vm_do_jump(vm);
    }
}

// ============================================================================
// Conditional branch opcodes — CMP ax, accumulator
//
// Pattern A (JNZ + sub_142cf): if ax != acc → skip 2, else → jump
// Pattern B (JZ + sub_142cf):  if ax == acc → skip 2, else → jump
// Pattern C (JZ + sub_142c1):  if ax == acc → skip 2, else → call-jump
// ============================================================================

// --- Pattern A: if (val != acc) skip else jump ---
// 0x72: literal
void v2_vm_op_72_je_imm(V2VM& vm) {
    uint16_t val = v2_vm_read_literal(vm);
    if (val != vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}
// 0x73: indexed field
void v2_vm_op_73_je_self(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field(vm);
    if (val != vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}
// 0x74: indirect
void v2_vm_op_74_je_glob(V2VM& vm) {
    uint16_t val = v2_vm_read_indirect(vm);
    if (val != vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// --- 0x68: if (acc >= literal) jump, else skip 2 (JB = unsigned below) ---
void v2_vm_op_68_jae_imm(V2VM& vm) {
    uint16_t val = v2_vm_read_literal(vm);
    if (vm.acc >= val) { v2_vm_do_jump(vm); } else { vm.pc += 2; }
}

// --- Pattern B: if (val == acc) skip else jump ---
// 0x77: literal
void v2_vm_op_77_jne_imm(V2VM& vm) {
    uint16_t val = v2_vm_read_literal(vm);
    if (val == vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}
// 0x78: indexed field
void v2_vm_op_78_jne_self(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field(vm);
    if (val == vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// --- Pattern C: if (val == acc) skip else call-jump ---
// 0x8B: literal
void v2_vm_op_8B_callne_imm(V2VM& vm) {
    uint16_t val = v2_vm_read_literal(vm);
    if (val == vm.acc) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}
// 0x8C: indexed field
void v2_vm_op_8C_callne_self(V2VM& vm) {
    uint16_t val = v2_vm_read_indexed_field(vm);
    if (val == vm.acc) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}

// --- 0x79: indirect, if eq skip else jump ---
void v2_vm_op_79_jne_glob(V2VM& vm) {
    uint16_t val = v2_vm_read_indirect(vm);
    if (val == vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// --- 0x86: literal, if ne skip else call-jump ---
void v2_vm_op_86_calle_imm(V2VM& vm) {
    uint16_t val = v2_vm_read_literal(vm);
    if (val != vm.acc) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}

// --- 0x88: indirect, if ne skip else call-jump ---
void v2_vm_op_88_calle_glob(V2VM& vm) {
    uint16_t val = v2_vm_read_indirect(vm);
    if (val != vm.acc) { vm.pc += 2; } else { v2_vm_do_call_jump(vm); }
}

// --- 0xA9: sub_15403 (2B indexed), if ne skip else jump ---
void v2_vm_op_A9_je_bit_self(V2VM& vm) {
    uint16_t val = v2_vm_bittest_15403(vm);
    if (val != vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// --- 0xAB: sub_15445 (2B indexed+1995), if ne skip else jump ---
void v2_vm_op_AB_je_bit_partner(V2VM& vm) {
    uint16_t val = v2_vm_bittest_15445(vm);
    if (val != vm.acc) { vm.pc += 2; } else { v2_vm_do_jump(vm); }
}

// 0xAF (sub_14e04): sub_1542a bit test (3 bytes), compare with acc, eq → skip 2, ne → jump.
void v2_vm_op_AF_jne_bit_glob(V2VM& vm) {
    // sub_1542a: byte idx + word addr → val=ds:[addr], mask=ds:[idx-0x6C34]
    uint8_t idx = vm.read_u8();
    uint16_t addr = vm.read_u16();
    uint16_t val = vm.ds_read(addr);
    uint16_t mask = vm.g.word((uint16_t)(idx - LUT_BIT_MASK));
    uint16_t result = (val & mask) ? 1 : 0;
    // cmp result, acc: equal → skip 2, not equal → jump
    if (result == vm.acc) {
        vm.pc += 2; // skip jump target
    } else {
        v2_vm_do_jump(vm); // read 2-byte target and jump
    }
}

// 0xB6 (sub_14e77): sub_12312 (PRNG/timer, 0 bytes consumed) → AND ax,1.
// cmp ax, acc. ne → skip 2, eq → call (sub_142c1: save return + jump).
void v2_vm_op_B6_calle_bit_rand(V2VM& vm) {
    // sub_12312: exact replica
    uint16_t ax;
    if (vm.ds_read(DS_GAME_MODE_AC) == 0) {
        // PRNG path: dword at ds:0x8639 (dword_30B19)
        // mov eax, dword_30B19; mov edx, 15A4E35h; mul edx → edx:eax
        // add eax, 1; mov dword_30B19, eax; ror eax, 10h
        uint32_t val = (uint32_t)vm.g.rng_seed_lo() | ((uint32_t)vm.g.startup_cx() /* LCG hi overlays the startup probe word @863B */ << 16);
        uint64_t product = (uint64_t)val * 0x15A4E35ULL;
        val = (uint32_t)(product & 0xFFFFFFFF) + 1;
        { vm.g.rng_seed_lo((uint16_t)val); vm.g.startup_cx((uint16_t)(val >> 16)); }   // the dword at 8639h: its hi word overlays startup_cx
        // ror eax, 16 = swap high/low words; ax = high word of stored value
        ax = (uint16_t)(val >> 16);
    } else {
        // Timer path: ds:0x352 (word_28832)
        // xchg ah, al; mov word_28832, ax; rcl ax, 3; xor word_28832, ax
        uint16_t v = vm.ds_read(DS_RNG_TIMER);
        v = xchg_bytes(v); // xchg ah, al
        vm.ds_write(DS_RNG_TIMER, v);
        // rcl ax, 3: rotate left through carry, 3 times.
        // CF=0 at entry (from CMP word_288ac, 0 — non-zero minus 0 = no borrow)
        uint16_t r = rcl(v, 3, 0);
        // xor word_28832, ax — ax still holds rcl result
        vm.ds_write(DS_RNG_TIMER, vm.ds_read(DS_RNG_TIMER) ^ r);
        ax = r;
    }
    ax &= 1;
    if (ax != vm.acc) {
        vm.pc += 2;
    } else {
        // sub_142c1: save return address (bx+2) then jump
        uint16_t obj = vm.global_r(DS_CUR_OBJ);
        vm.obj_at(obj).alt_pc(vm.pc + 2);
        v2_vm_do_jump(vm);
    }
}

// 0xB8 (sub_14e9a): sub_15403 (indexed bit test, 2 bytes consumed).
// Reads 2 bytes: byte(mask_idx) + byte(field_idx).
// field_off = ds:[field_idx - 0x6CBA] + ds:0x42. val = ds:[field_off + 0x14E5].
// result = (val & mask_table[mask_idx]) ? 1 : 0.
// cmp result, acc. eq → skip 2, ne → call (sub_142c1: save return + jump).
void v2_vm_op_B8_callne_bit_self(V2VM& vm) {
    // sub_15403: 2 bytes
    uint8_t mask_idx = vm.read_u8();
    uint8_t field_idx = vm.read_u8();
    uint16_t field_off = vm.g.word((uint16_t)(field_idx - LUT_FIELD_OFF));
    field_off += vm.global_r(DS_CUR_OBJ);
    uint16_t val = vm.ds_read((uint16_t)(field_off + OBJ_FIELD_BASE));
    uint16_t mask = vm.g.word((uint16_t)(mask_idx - LUT_BIT_MASK));
    uint16_t ax = (val & mask) ? 1 : 0;
    if (ax == vm.acc) {
        vm.pc += 2; // skip
    } else {
        // sub_142c1: save return address, then jump
        uint16_t obj = vm.global_r(DS_CUR_OBJ);
        vm.obj_at(obj).alt_pc(vm.pc + 2);
        v2_vm_do_jump(vm);
    }
}
