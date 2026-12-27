// vm_ops_text.cpp — the script VM's text opcodes: the dialogue boxes of op 41 / 44 / 45 and the command-queue
// writers.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "debug/probes.h"
#include "engine/fntest.h"
#include "engine/loop.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/vm_ops.h"
#include "engine/words.h"
#include "v2_ds_layout.h"
#include "v2_fn_test.h"
#include "v2_obj_view.h"
#include "v2_orig.h"
#include "v2_render_funcs.h"

static bool v2_vm_ch_dispatch_1250b(V2VM& vm, uint8_t& out_mode);

// sub_125fa: mode byte + X/Y dispatch pair → si=[6C], di=Y (plain RETN).
// A ch6/7 X-site escape is orig-UB (soft guard); a Y-site escape returns
// true with the stale 8086 registers in si/di_track.
// Returns 0 = clean, 1 = X-site ch6/7 escape (orig-UB; guard printed, caller
// must exit like the orig RETN-through), 2 = Y-site escape (stale si/di_track
// delivered — the orig continues through the caller's writes).
static int v2_vm_text_xy_125fa(V2VM& vm, uint16_t& si_out, uint16_t& di_out) {
    uint16_t word2 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode2 = (uint8_t)(word2 & 0xFF);
    bool ch_intr = false;
    uint16_t si_val = v2_vm_dispatch_30c98(vm, mode2, 0x25FF, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "125fa/X@0x25FF: RETN onto PUSHed mode word (orig-UB)"); return 1; }
    vm.ds_write(DS_TEXT_COL, si_val);   // word_2854C at DS:0x006C
    uint16_t di_val = v2_vm_dispatch_30c98(vm, mode2 >> 3, 0x2609, &ch_intr);
    if (ch_intr) { si_out = vm.si_track; di_out = vm.di_track; return 2; }
    vm.si_track = vm.ds_read(DS_TEXT_COL);   // orig 0x260C: MOV si,[0x6C]
    vm.di_track = di_val;                    // orig 0x2610: MOV di,ax
    si_out = vm.si_track; di_out = di_val;
    return 0;
}

// sub_12613: glyph coordinate clamps around the [34]/[36] scroll bias.
void v2_vm_glyph_clamp_12613(V2VM& vm, uint16_t& si_pos, uint16_t& di_pos) {
    uint16_t w14 = vm.ds_read(DS_SCRATCH_34);
    uint16_t w16 = vm.ds_read(DS_SCRATCH_36);
    si_pos = (uint16_t)(si_pos + w14);
    if ((int16_t)si_pos >= 0x27) si_pos = 0x26;
    si_pos = (uint16_t)(si_pos - w14);
    di_pos = (uint16_t)(di_pos + w16);
    if ((int16_t)di_pos >= 0x16) di_pos = 0x15;
    di_pos = (uint16_t)(di_pos - w16);
}

// 0x43 (sub_1267b): Command buffer write type=4. 0 bytes.
void v2_vm_op_43_cmdq_push4(V2VM& vm) {
    uint16_t bx_cmd = vm.ds_read(DS_CMD_WRITE);
    vm.ds_write(bx_cmd + DS_CMD_BUF, 4);
    v2_cmdq_log("v2", 4, bx_cmd, 2);
    vm.ds_write(DS_CMD_WRITE, bx_cmd + 2);
}

// 0x50 (sub_126a9): Text position cmd. 2 mode bytes + 3 off_30C98 dispatches.
// Writes results to ds:0x34 (word_28514), ds:0x6C (word_2854C), ds:0x6E (word_2854E).
// Then writes command buffer entry (type=8, X, Y, param) + advances buffer.
void v2_vm_op_50_cmdq_push8(V2VM& vm) {
    // Mode byte 1: dual dispatch
    uint16_t word1 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode1 = (uint8_t)(word1 & 0xFF);
    bool ch_intr = false;
    uint16_t val1 = v2_vm_dispatch_30c98(vm, mode1, 0x26AE, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op50/1st@0x26AE: RETN onto PUSHed mode word"); return; }
    vm.ds_write(DS_SCRATCH_34, val1);  // word_28514
    uint16_t val2 = v2_vm_dispatch_30c98(vm, mode1 >> 3, 0x26B8, &ch_intr);
    if (ch_intr) return;   // clean (POP ax at 0x26B4 emptied the frame)
    vm.ds_write(DS_TEXT_COL, val2);  // word_2854C
    // Mode byte 2: single dispatch
    uint16_t word2 = vm.es.word(vm.pc); vm.pc += 1;
    uint8_t mode2 = (uint8_t)(word2 & 0xFF);
    uint16_t val3 = v2_vm_dispatch_30c98(vm, mode2, 0x26C2, &ch_intr);
    if (ch_intr) return;   // clean
    vm.ds_write(DS_TEXT_ROW, val3);  // word_2854E
    // Command buffer entry: type=8 + 3 values + advance by 8
    uint16_t bx_cmd = vm.ds_read(DS_CMD_WRITE);
    vm.ds_write(bx_cmd + DS_CMD_BUF, 8);
    vm.ds_write(bx_cmd + DS_CMD_ENTRY_SI, val1);
    vm.ds_write(bx_cmd + DS_CMD_ENTRY_DI, val2);
    vm.ds_write(bx_cmd + DS_CMD_ENTRY_PARAM, val3);
    v2_cmdq_log("v2", 8, bx_cmd, 8);
    vm.ds_write(DS_CMD_WRITE, bx_cmd + 8);
}

// 0x45 (sub_12634): Text display variant. sub_1250b (1+N1) + sub_125fa (1+N2+N3).
// 0x45 (sub_12634): Text display + command buffer write type=0x0A.
// sub_1250b → first dispatch; sub_125fa → mode byte + 2 dispatches → si,di.
// Then writes to command buffer: type=0x0A, params=si,di,ds:0x002A. Advances cmd ptr by 8.
void v2_vm_op_45_cmdq_push_a(V2VM& vm) {
    // sub_1250b: read mode byte + dispatch (result unused by sub_12634)
    uint8_t mode1;
    v2_vm_ch_dispatch_1250b(vm, mode1);

    // sub_125fa: mode byte + 2 dispatches → si (word_2854C = ds:0x6C), di.
    // A live Y escape falls through into the buffer writes with
    // the stale registers (no sub_12613 in this opcode); an X escape is
    // orig-UB and exits via the soft guard inside the helper.
    uint16_t si_val = 0, di_val = 0;
    int esc45 = v2_vm_text_xy_125fa(vm, si_val, di_val);
    if (esc45 == 1) return;   // X-site escape: orig RETNs out of the opcode

    // Command buffer write: type=0x0A, si, di, ds:0x002A
    uint16_t bx_cmd = vm.ds_read(DS_CMD_WRITE);  // word_2A66F
    vm.ds_write(bx_cmd + DS_CMD_BUF, 0x0A);
    vm.ds_write(bx_cmd + DS_CMD_ENTRY_SI, si_val);
    vm.ds_write(bx_cmd + DS_CMD_ENTRY_DI, di_val);
    vm.ds_write(bx_cmd + DS_CMD_ENTRY_PARAM, vm.ds_read(DS_TEXT_IDX));  // word_2850A
    v2_cmdq_log("v2", 0x0A, bx_cmd, 8);
    vm.ds_write(DS_CMD_WRITE, bx_cmd + 8);
}

// 0x42 (sub_12669): Command buffer write type=2. 0 bytes.
void v2_vm_op_42_cmdq_push2(V2VM& vm) {
    uint16_t bx_cmd = vm.ds_read(DS_CMD_WRITE);
    vm.ds_write(bx_cmd + DS_CMD_BUF, 2);
    v2_cmdq_log("v2", 2, bx_cmd, 2);
    vm.ds_write(DS_CMD_WRITE, bx_cmd + 2);
}

// 0x46 (sub_1268d): Command buffer write type=6 with param. 2 bytes.
// word_2A66F is at DS:0x218F (NOT 0xA66F — that was the linear address).
void v2_vm_op_46_cmdq_push6(V2VM& vm) {
    uint16_t param = vm.read_u16();
    uint16_t bx_cmd = vm.ds_read(DS_CMD_WRITE);
    vm.ds_write(bx_cmd + DS_CMD_BUF, 6);
    vm.ds_write(bx_cmd + DS_CMD_ENTRY_SI, param);
    v2_cmdq_log("v2", 6, bx_cmd, 4);
    vm.ds_write(DS_CMD_WRITE, bx_cmd + 4);
}

// ============================================================================
// sub_1250b: read mode byte + first dispatch
// Reads 1 byte (mode), dispatches (mode & 7) through off_30C98.
// Saves mode to word_28512. Returns the dispatch result.
// The mode byte is also used later by sub_12543 for second dispatch.
// ============================================================================
// Returns true when a ch6/7 dispatch interrupted the wrapper: the orig RETN
// lands on sub_1250b's own return word (no live pushes at the 0x2512 site), so
// the CALLER OPCODE continues right after its `call sub_1250b`, with the
// sub_12515 tail (the ds:0x2A write) skipped and AX = the POP'd site ip.
static bool v2_vm_ch_dispatch_1250b(V2VM& vm, uint8_t& out_mode) {
    // ax = es:[bx]; INC bx
    uint16_t word = vm.es.word(vm.pc);
    vm.pc += 1;
    out_mode = (uint8_t)(word & 0xFF);
    // word_28512 (DS:0x0032) = mode word
    vm.ds_write(DS_MODE_WORD, word);
    // sub_15473: dispatch (word & 7)
    bool ch_intr = false;
    uint16_t result = v2_vm_dispatch_30c98(vm, out_mode, 0x2512, &ch_intr);
    if (ch_intr) return true;
    // sub_12515: ax = result * 2; read word from seg001:[ax] → word_2850A (DS:0x002A)
    uint16_t seg001_off = result * 2;
    uint16_t text_ptr = v2_text_ptr_of(v2_m2c_base + 0x9480, result);   // UX6: the language bank first
    vm.ds_write(DS_TEXT_IDX, text_ptr);
    v2_probe_text_ptr(out_mode, result, seg001_off, text_ptr);   // V2_CH_TRACE: the text pointer of the channel dispatch
    return false;
}

// ============================================================================
// Full opcode 0x41 (sub_1242e): Text/dialog display
// Reads: 1 byte mode + dispatch1 + dispatch2 + sub_125a3(1 byte + dispatch3 + dispatch4) + sub_12613(?)
// All bytecode reads are through off_30C98 dispatch.
// State changes: writes to command buffer at word_2A66F, text rendering globals.
// ============================================================================

// sub_125a3: reads 1 byte + 2 dispatches for X position
// sub_125a3: X/Y position from bytecode.
// Writes word_2854C (DS:0x006C). Returns si = word_2854C, di = Y result.
// Returns true when a ch6/7 dispatch escaped the routine: the caller opcode
// continues through its wrapper tail with the STALE si/di registers (carried
// in vm.si_track/vm.di_track). X-site escapes are orig-UB (the
// escape RETN lands on the PUSHed mode DATA word at 0x25A7 → jump into
// arbitrary code); they keep the soft guard and never reach the caller
// comparison (the oracle escapes the isolator on those inputs too).
static bool v2_vm_ch_escape_125a3(V2VM& vm, uint16_t& out_si, uint16_t& out_di) {
    uint16_t word = vm.es.word(vm.pc);
    vm.pc += 1;
    uint8_t mode = (uint8_t)(word & 0xFF);

    // X computation: dispatch → add obj X → sub viewport X → shr 3 → sub word_28518 → clamp
    bool ch_intr = false;
    uint16_t x_raw = v2_vm_dispatch_30c98(vm, mode, 0x25A8, &ch_intr);
    if (ch_intr) { v2_vm_ch67_ub_guard(vm, "125a3/X@0x25A8: RETN onto PUSHed mode word (orig-UB)"); return true; }
    uint16_t si_obj = vm.ds_read(DS_CUR_OBJ);  // word_28522 = ds:0x42 (current obj from sub_1250b context)
    vm.si_track = si_obj;                // orig 0x25AB: MOV si, word_28522
    int16_t ax = (int16_t)(x_raw + vm.obj_at(si_obj).world_x() - vm.ds_read(DS_VIEWPORT_X));
    if (ax < 0) { ax = 2; }
    else {
        ax = (uint16_t)ax >> 3;
        ax -= (int16_t)vm.ds_read(DS_SCRATCH_38); // word_28518
        if (ax < 0) ax = 2;
        else if (ax < 2) ax = 2;
    }
    vm.ds_write(DS_TEXT_COL, (uint16_t)ax); // word_2854C

    // Y computation: dispatch → add obj Y → sub viewport Y → shr 3 → sub word_2851A → clamp
    // ch6/7 here RETN cleanly onto the wrapper frame (the mode word was POPped
    // at 0x25CD): the wrapper continues with STALE registers — si from the
    // escape getter (vm.si_track), di untouched since entry (vm.di_track).
    uint16_t y_raw = v2_vm_dispatch_30c98(vm, mode >> 3, 0x25D1, &ch_intr);
    if (ch_intr) return true;            // live escape — caller stores si/di_track
    vm.si_track = si_obj;                // orig 0x25D4: MOV si, word_28522
    int16_t ay = (int16_t)(y_raw + vm.obj_at(si_obj).world_y() - vm.ds_read(DS_VIEWPORT_Y));
    if (ay < 0) { ay = 2; }
    else {
        ay = (uint16_t)ay >> 3;
        ay -= (int16_t)vm.ds_read(DS_SCRATCH_3A); // word_2851A
        if (ay < 0) ay = 2;
        else if (ay < 2) ay = 2;
    }
    out_si = vm.ds_read(DS_TEXT_COL); // word_2854C = X result  (orig 0x25F3: MOV si,[0x6C])
    out_di = (uint16_t)ay;      // di = Y result          (orig 0x25F7: MOV di,ax)
    vm.si_track = out_si;
    vm.di_track = out_di;
    return false;
}

// 0x41 (sub_1242e): Full text/dialog display opcode.
// Bytecode consumption: sub_1250b(1 + N1) + sub_12543(N2) + sub_125a3(1 + N3 + N4) = 2 + N1+N2+N3+N4
// Each Ni is determined by off_30C98 dispatch (0-2 bytes each).
// After all reads: writes to command buffer, text rendering. No further bytecode consumed.
void v2_vm_op_41_text(V2VM& vm) {
    // sub_1242e: exact replica

    // 1. sub_1250b: read mode byte + first value dispatch → text index, sets word_2850A (0x2A)
    uint8_t mode1;
    // ch6/7 inside cuts only the wrapper's sub_12515 tail (ds:0x2A stays stale);
    // the opcode continues either way — orig RETNs to 0x2431.
    v2_vm_ch_dispatch_1250b(vm, mode1);

    // 2. sub_12529: read text dimensions from seg001 → word_28514 (0x34), word_28516 (0x36)
    {
        uint16_t text_ptr = vm.ds_read(DS_TEXT_IDX); // word_2850A
        // seg001 base: 0x9480 from m2c_base
        uint8_t* seg001 = v2_m2c_base + 0x9480;
        uint16_t w = v2_text_byte(seg001, text_ptr);      // byte → word (ah=0)
        vm.ds_write(DS_SCRATCH_34, w);                // word_28514
        uint16_t h = v2_text_byte(seg001, (uint16_t)(text_ptr + 1));
        vm.ds_write(DS_SCRATCH_36, h);                // word_28516
        v2_probe_text_box(vm, text_ptr, w, h);   // V2_CMDQ_LOG=1: which text record a box shows
    }

    // 3. sub_12543: second dispatch — orig re-reads the FULL mode word from
    // ds:0x32 (word_28512), which a ch6 write may have retargeted; then JMP
    // sub_15470 (tail-jump: no own frame — a ch6/7 POP eats THIS call's return
    // word 0x243D and the RETN exits the whole opcode).
    bool ch_intr = false;
    uint16_t mode_w12543 = vm.ds_read(DS_MODE_WORD);
    uint16_t val2 = v2_vm_dispatch_30c98(vm, (uint8_t)(mode_w12543 >> 3), 0x243A, &ch_intr);
    if (ch_intr) return;   // clean opcode exit (PUSH bx/POP bx balanced before this site)

    // 4. sub_12549: position computation from val2 (ax on entry)
    {
        uint16_t w14 = vm.ds_read(DS_SCRATCH_34); // word_28514
        uint16_t w16 = vm.ds_read(DS_SCRATCH_36); // word_28516
        uint16_t w38, w3A;
        if (val2 == 5) { w38 = w14 - 2; w3A = 0; }
        else if (val2 == 4) { w38 = 1; w3A = 0; }
        else if (val2 == 1) { w38 = 1; w3A = w16 - 1; }
        else if (val2 == 2) { w38 = w14 - 2; w3A = w16 - 1; }
        else if (val2 == 0 || val2 == 6) { w38 = w14 >> 1; w3A = w16 - 1; }
        else { w38 = w14 >> 1; w3A = 0; } // default (3, 7, etc.)
        vm.ds_write(DS_SCRATCH_38, w38); // word_28518
        vm.ds_write(DS_SCRATCH_3A, w3A); // word_2851A
    }

    // 5. sub_125a3: X/Y position from bytecode. A Y-site ch6/7 escape returns
    // true with the STALE 8086 registers in vm.si_track/vm.di_track — the
    // orig wrapper then runs sub_12613 + the buffer writes on those values
    // (the shadow-register model). X-site escapes are orig-UB and left
    // the routine via the soft guard (fn-test skips them like the oracle).
    uint16_t si_pos = 0, di_pos = 0;
    bool escaped = v2_vm_ch_escape_125a3(vm, si_pos, di_pos);
    if (escaped) {
        if (v2_fntest_vm_soft == 3) return;   // X-site orig-UB guard fired
        si_pos = vm.si_track;                  // live Y escape: stale registers
        di_pos = vm.di_track;
    }

    // 6. sub_12613: text bounds clamping
    v2_vm_glyph_clamp_12613(vm, si_pos, di_pos);
    vm.si_track = si_pos;   // sub_12613 exits with the clamped values in si/di
    vm.di_track = di_pos;

    // 7. Command buffer write
    {
        uint16_t bx = vm.ds_read(DS_CMD_WRITE); // word_2A66F
        vm.ds_write((uint16_t)(bx + DS_CMD_BUF), 0);       // command type = 0
        vm.ds_write((uint16_t)(bx + DS_CMD_ENTRY_SI), si_pos);   // X
        vm.ds_write((uint16_t)(bx + DS_CMD_ENTRY_DI), di_pos);   // Y
        vm.ds_write((uint16_t)(bx + DS_CMD_ENTRY_PARAM), val2);     // text param (ax from sub_12549)
        vm.ds_write((uint16_t)(bx + 0x1DAF), vm.ds_read(DS_TEXT_IDX)); // word_2850A
        vm.ds_write(DS_CMD_WRITE, bx + 0xA);                  // word_2A66F += 0xA
    }
}

void v2_vm_op_44_text_menu(V2VM& vm) {
    // sub_1246d: exact replica — like 0x41 but uses sub_125fa instead of sub_125a3, no sub_12549

    // 1. sub_1250b
    uint8_t mode1;
    v2_vm_ch_dispatch_1250b(vm, mode1);   // ch6/7 inside cuts only the wrapper tail

    // 2. sub_12529
    {
        uint16_t text_ptr = vm.ds_read(DS_TEXT_IDX);
        uint8_t* seg001 = v2_m2c_base + 0x9480;
        vm.ds_write(DS_SCRATCH_34, (uint16_t)v2_text_byte(seg001, text_ptr));
        vm.ds_write(DS_SCRATCH_36, (uint16_t)v2_text_byte(seg001, (uint16_t)(text_ptr + 1)));
    }

    // 3. sub_12543: second dispatch — full mode word re-read from ds:0x32;
    // JMP-tail: ch6/7 eats this call's return word 0x247C and exits the opcode.
    bool ch_intr = false;
    uint16_t mode_w12543 = vm.ds_read(DS_MODE_WORD);
    uint16_t val2 = v2_vm_dispatch_30c98(vm, (uint8_t)(mode_w12543 >> 3), 0x2479, &ch_intr);
    if (ch_intr) return;   // clean opcode exit

    // 4. sub_125fa: simple position dispatch — writes word_2854C (0x6C).
    // Y-site ch6/7 escapes are LIVE (mode word POPped at 0x2605): the wrapper
    // continues into sub_12613 + the buffer writes with the stale registers
    // (si from the escape getter, di as carried). X-site escapes
    // are orig-UB (RETN onto the PUSHed data word at 0x25FE) — soft guard.
    uint16_t si_pos = 0, di_pos = 0;
    {
        uint16_t word = vm.es.word(vm.pc);
        vm.pc += 1;
        uint8_t mode = (uint8_t)(word & 0xFF);
        uint16_t x_val = v2_vm_dispatch_30c98(vm, mode, 0x25FF, &ch_intr);
        if (ch_intr) { v2_vm_ch67_ub_guard(vm, "op44/125fa-X@0x25FF: RETN onto PUSHed mode word (orig-UB)"); return; }
        vm.ds_write(DS_TEXT_COL, x_val); // word_2854C
        uint16_t y_val = v2_vm_dispatch_30c98(vm, mode >> 3, 0x2609, &ch_intr);
        if (ch_intr) {
            si_pos = vm.si_track;              // live escape: stale registers
            di_pos = vm.di_track;
        } else {
            vm.si_track = vm.ds_read(DS_TEXT_COL);    // orig 0x260C: MOV si,[0x6C]
            vm.di_track = y_val;               // orig 0x2610: MOV di,ax
            si_pos = vm.si_track;
            di_pos = y_val;
        }
    }

    // 5. sub_12613: text bounds clamping
    {
        uint16_t w14 = vm.ds_read(DS_SCRATCH_34);
        uint16_t w16 = vm.ds_read(DS_SCRATCH_36);
        si_pos += w14;
        if ((int16_t)si_pos >= 0x27) si_pos = 0x26;
        si_pos -= w14;
        di_pos += w16;
        if ((int16_t)di_pos >= 0x16) di_pos = 0x15;
        di_pos -= w16;
    }
    vm.si_track = si_pos;   // sub_12613 exits with the clamped values
    vm.di_track = di_pos;

    // 6. Command buffer write
    {
        uint16_t bx = vm.ds_read(DS_CMD_WRITE);
        vm.ds_write((uint16_t)(bx + DS_CMD_BUF), 0);
        vm.ds_write((uint16_t)(bx + DS_CMD_ENTRY_SI), si_pos);
        vm.ds_write((uint16_t)(bx + DS_CMD_ENTRY_DI), di_pos);
        vm.ds_write((uint16_t)(bx + DS_CMD_ENTRY_PARAM), val2);
        vm.ds_write((uint16_t)(bx + 0x1DAF), vm.ds_read(DS_TEXT_IDX));
        vm.ds_write(DS_CMD_WRITE, bx + 0xA);
    }
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/vm_ops_text.inc"
#endif
