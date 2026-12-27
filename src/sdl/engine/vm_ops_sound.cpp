// vm_ops_sound.cpp — the script VM's sound opcodes.
#include <cstdint>
#include <cstdio>
#include "engine/vm_ops_sound.h"
#include "app/log.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/sound.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "v2_ail.h"
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_snes_sound.h"   // UX stage 10: the SNES DE sound option (hooks below)

// ============================================================================
// Sound opcodes (no rendering effect)
// ============================================================================

// 0x02 (sub_177b2): Play sound sequence. 2 bytes consumed.
// Original SDL inline (vikings.exe_seg000.cpp:15904-15909) does just three things:
//   printf debug; play_xmidi_external(raddr(ds:0x2E6D, 0), chunk_sizes[ds:0x2E6D<<4], ax); RETN
// The slot-allocation logic below RETN is dead code in SDL build (was AIL bookkeeping).
// We still keep the slot writes for shadow-DS bookkeeping (excluded from verify).
void v2_vm_sfx_core(V2VM& vm, uint16_t seq);
void v2_vm_op_02_sfx(V2VM& vm) {
    uint16_t seq = vm.read_u16();
    v2_snes_sfx_vol_hint = seq >> 8;                     // UX stage 10: op 2 on the console = play SFX (id, volume)
    v2_vm_sfx_core(vm, seq);
    v2_snes_sfx_vol_hint = -1;
}
void v2_vm_sfx_core(V2VM& vm, uint16_t seq) {
    seq &= 0xFF; // AND ax, 0FFh
    // the engine's game_frame: engine/engine.h
    uint16_t cur_obj = vm.global_r(DS_CUR_OBJ);
    if (vm.ds_read(DS_SFX_MUTE) != 0) {
        v2_log(Log::Ail, "V2-SFX-REQ[f%d lv=%04X obj=%02X]: seq=%u SKIP (304 muted)\n",
                vm.g.eng.game_frame, vm.g.eng.current_level, cur_obj, seq);
        return; // sound disabled
    }
    // Route through fx:: — audit log + sfx play + slot bookkeeping (inside
    // v2_sfx_play_177bb_v2). Slot writes live in the production helper so both this
    // VM opcode and anim cmd 0x77B2 inherit symmetric slot bookkeeping.
    int handle = fx::play_sfx(vm.g, seq, cur_obj);
    v2_log(Log::Ail, "V2-SFX-REQ[f%d lv=%04X obj=%02X]: seq=%u det_handle=%04X 2E6D=%04X\n",
        vm.g.eng.game_frame, vm.g.eng.current_level, cur_obj, seq, (uint16_t)handle,
        vm.g.seg_sound2());
}

// 0x04 (sub_1782a): Stop sound. 1 byte consumed.
// Original: reads channel number, checks ds:0x304, finds matching slot,
// calls AIL stop sequence.
void v2_vm_sfx_stop_core(V2VM& vm, uint8_t param);
void v2_vm_op_04_sfx_stop(V2VM& vm) {
    uint8_t param = vm.read_u8();
    v2_vm_sfx_stop_core(vm, param);
}
void v2_vm_sfx_stop_core(V2VM& vm, uint8_t param) {
    param &= 0xFF;
    // the engine's game_frame: engine/engine.h
    uint16_t cur_obj = vm.global_r(DS_CUR_OBJ);
    bool muted = vm.ds_read(DS_SFX_MUTE) != 0;
    v2_log(Log::Ail, "V2-OP-04[f%d obj=%02X]: stop_seq=%u muted_304=%d\n",
            vm.g.eng.game_frame, cur_obj, param, muted ? 1 : 0);
    if (muted) return; // sound disabled
    if (v2_snes_lane(vm.g)) { int m = v2_snes_sfx_map(param & 0xFF); if (m) v2_snes_snd_stop_sfx((uint8_t)m); }   // UX stage 10: $C2F6 — function 4 (id, FFFF); the PC number mapped like the play
    // Native AIL: the orig slot scan calls fnAB stop + fn98 release per
    // matching slot and clears the DS words — no SDL fallback semantics.
    if (v2_ail_native_on() && v2_ail_booted(vm.g)) {
        v2_ail_sfx_stop_seq(vm.g, param);
        return;
    }
    // Iterate slots, find ones matching seq=param. For each, selectively stop the
    // adlmidi player by stored handle (set by v2_vm_op_02_sfx), then mark slot free.
    // Falls back to v2_sfx_stop_all_1782a_v2 (stop-all) if no matching slot has a valid handle.
    bool stopped_any = false;
    for (int16_t si = 8; si > 0; si -= 2) {
        if (vm.ds_read((uint16_t)(si - 0x66EA)) == param) {
            // not-booted path (unit world / pre-boot): DS bookkeeping only —
            // the orig loop's fnAB/fn98 CALLFs are deaf there too.
            vm.ds_write((uint16_t)(si - 0x66F4), 0xFFFF);
            vm.ds_write((uint16_t)(si - 0x66EA), 0xFFFF);
        }
    }
    (void)stopped_any;
}

// 0xD5 (sub_178d6): Sound play via sub_176bd. 1 byte consumed.
// Original (vikings.exe_seg000.cpp:16062): INC bx (1 byte); if ds:0x302==0:
// sub_176bd(si=0, ax=0, bx=ds:0x2E6B) → play music. v2 mirrors via v2_music_start_178d6_v2.
void v2_vm_op_D5_music_start(V2VM& vm) {
    uint8_t snes_id = vm.es[vm.pc];                      // UX stage 10: $C314 — function 3 (id, FFFF, 0x30) when music is on
    vm.pc += 1;
    if (v2_snes_lane(vm.g)) v2_snes_snd_play_music(snes_id);
    v2_music_start_178d6_v2(vm.g);
}

// 0xD6 (sub_178f1): The music fades out. 0 bytes consumed.
// Original: test ds:0x302, if 0: pushf, cli, push args, call sub_1c7bd (fnB1: the sequence volume to 0 over
// 1000 ms), popf.
void v2_vm_op_D6_music_fade_out(V2VM& vm) {
    // sub_178f1 (eip 0x78F1): TEST word_287E2, 0xFFFFh; JNZ ret. If music
    // enabled: fnB1(drv, [990C], 0, 0x3E8) via CALLF sub_1C7BD — the driver
    // ramps the sequence volume to 0 over 1000 ms. (This VM channel had
    // NO native branch and still called the SDL pool fade — divergence fixed.)
    if (vm.ds_read(DS_MUSIC_MUTE) != 0) return;  // music muted/off
    if (v2_snes_lane(vm.g)) v2_snes_snd_fade_music();   // UX stage 10: $C330 — function 4 (the song, 0080h); no script of the game has this opcode
    if (v2_ail_booted(vm.g)) v2_ail_music_fade(vm.g);
    // not-booted (unit world): the orig fnB1 CALLF is deaf — nothing to mirror
}

// 0xD7 (sub_1787f): Sound sequence check + clear slot. 3 bytes consumed.
// Original sub_1787f (vikings.exe_seg000.cpp:16020-16061): reads 1 byte (seq),
// ADD bx,3 — over the word behind it, which is the console's: its sub at $C302
// hands the word to the driver's function 4, the step a tick by which the
// effect fades out (FFFFh stops it). If ds:0x304 != 0 → skip. Searches ds:[si-0x66EA] for matching seq.
// If found: AIL stop+release (sub_1C79F + sub_1C769) — orig SDL port LEFT THESE
// AS AIL stubs (no SDL replacement). Then clears slots.
// V2 uses adlmidi via stored handle (v2_vm_op_02_sfx stored player num).
void v2_vm_sfx_stopslots_core(V2VM& vm, uint8_t seq, uint16_t console_step);
void v2_vm_op_D7_sfx_stop_slots(V2VM& vm) {
    uint8_t seq = vm.es[vm.pc] & 0xFF;
    uint16_t console_step = vm.es.word(vm.pc + 1);
    vm.pc += 3;
    v2_vm_sfx_stopslots_core(vm, seq, console_step);
}
void v2_vm_sfx_stopslots_core(V2VM& vm, uint8_t seq, uint16_t console_step) {
    // the engine's game_frame: engine/engine.h
    uint16_t cur_obj = vm.global_r(DS_CUR_OBJ);
    bool muted = vm.ds_read(DS_SFX_MUTE) != 0;
    int matched = 0;
    uint16_t hs[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    if (!muted && v2_snes_lane(vm.g)) { int m = v2_snes_sfx_map(seq); if (m) v2_snes_snd_sfx_param((uint8_t)m, console_step); }   // UX stage 10: $C302
    // Native AIL: same shared slot-scan body as sub_1782a.
    if (!muted && v2_ail_native_on() && v2_ail_booted(vm.g)) {
        v2_ail_sfx_stop_seq(vm.g, seq);
        v2_log(Log::Ail, "V2-OP-D7[f%d obj=%02X]: stop_seq=%u native\n",
                vm.g.eng.game_frame, cur_obj, seq);
        return;
    }
    if (!muted) {
        for (int16_t si = 8; si > 0; si -= 2) {
            if (vm.ds_read((uint16_t)(si - 0x66EA)) == seq) {
                uint16_t handle = vm.ds_read((uint16_t)(si - 0x66F4));
                hs[matched++] = handle;
                // Pool stop gone — not-booted path is DS bookkeeping only
                vm.ds_write((uint16_t)(si - 0x66F4), 0xFFFF);
                vm.ds_write((uint16_t)(si - 0x66EA), 0xFFFF);
            }
        }
    }
    v2_log(Log::Ail, "V2-OP-D7[f%d obj=%02X]: stop_seq=%u muted_304=%d matched=%d h0=%04X h1=%04X h2=%04X h3=%04X\n",
            vm.g.eng.game_frame, cur_obj, seq, muted ? 1 : 0, matched,
            hs[0], hs[1], hs[2], hs[3]);
}
