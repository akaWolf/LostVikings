// objects.cpp — the objects: slots and sub-sprites, spawning and despawning, the per-frame movement, ground snap and
// collision resolution.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "engine/objects.h"
#include "debug/probes.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/video.h"
#include "engine/vm_collision.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/vm_ops_logic.h"
#include "engine/tile_words.h"
#include "engine/words.h"
#include "engine/x86.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"

// sub_13bbd (seg000 eips 0x3bbd..0x3c0b): spawn one permanent spawn-table entry.
// di = byte offset into the spawn table, si = spawn index.
// STC (true) on the 0xFFFF terminator; CLC otherwise (non-permanent = no-op).
static bool v2_spawn_permanent_entry_13bbd(GameState& g, uint16_t si, uint16_t di) {
    uint16_t spawn_x = g.word((uint16_t)(di + DS_SPAWN_TABLE));            // 0x3bbd ax=[di+25F6]
    if (spawn_x == 0xFFFF) return true;                                    // 0x3bc4 -> loc_13c0a STC
    if (!(g.word((uint16_t)(di + (DS_SPAWN_TABLE + 10))) & 0x800)) // 0x3bc6 TEST [di+2600],800h
        return false;                                                      // loc_13c08 CLC
    g.mode_word(si);                                                       // 0x3bd0 ds:32 = si
    g.text_col(g.word((uint16_t)(di + DS_SPAWN_TABLE)));                   // 0x3bd4
    g.text_row(g.word((uint16_t)(di + (DS_SPAWN_TABLE + 2))));             // 0x3bdb
    g.spawn_tbl_lo(g.word((uint16_t)(di + (DS_SPAWN_TABLE + 4)))); // 0x3be2
    g.spawn_tbl_hi(g.word((uint16_t)(di + (DS_SPAWN_TABLE + 6)))); // 0x3be9
    g.spawn_pool_sel(g.word((uint16_t)(di + (DS_SPAWN_TABLE + 12))));      // 0x3bf0
    uint16_t code_seg_idx = g.word((uint16_t)(di + (DS_SPAWN_TABLE + 8)));     // 0x3bf7 ax=[di+25FE]
    uint16_t anim_idx = g.word((uint16_t)(di + (DS_SPAWN_TABLE + 10)));    // 0x3bfb si=[di+2600]
    // 0x3bff: di = ds:32 (the saved spawn index) -> call sub_13809
    v2_spawn_object_13809(g, code_seg_idx, g.mode_word(), anim_idx);
    return false;                                                          // loc_13c08 CLC
}

// sub_13ba5 (seg000 eips 0x3ba5..0x3bbc): init permanent objects from the
// spawn table (flag 0x800 in ds:[di+0x2600]) regardless of viewport position.
void v2_spawn_table_13ba5(GameState& g) {
    g.cur_obj(0xFFFF);                                 // 0x3ba5 ds:42 = FFFF
    for (uint16_t si = 0, di = 0; ; si++, di += 0x0E) {                    // 0x3bab/0x3bae + 0x3bb6/0x3bb7
        if (v2_spawn_permanent_entry_13bbd(g, si, di)) break;              // loc_13bb1 CALL / JC
    }
}

// sub_13c0c: set viewport despawn bounds + mark out-of-bounds objects.
// Sets ds:0x34/0x36/0x38/0x3A = clamped viewport bounds.
// Iterates objects si=6..table_end, sets flag 0x200 for those outside bounds.
// Called from POST_FLIP2 pass and sub_115d2 init.
void v2_despawn_bounds_13c0c(GameState& g) {
    // FLAG-MODEL NOTE (found by FNSELFTEST, 33837 diverging synthetic cases):
    // JL/JGE are SF^OF — the signed comparison of the LAST SUB/CMP's two
    // OPERANDS — not "sign of the difference". Modelling them as
    // (int16_t)(a-b) < 0 breaks whenever the subtraction overflows (e.g.
    // 0x8000-0x10, or 0x7FFF-(negative bound)). Both former inline copies and
    // the old dead function had that wrong model; live replays never reach
    // the overflow region, which is why it stayed hidden. JNS is SF only, so
    // for it the sign-of-result model IS correct.
    //
    // X (orig eips 0x3C0F-0x3C22): SUB ax,10h; JGE == (int16)vp_x >= 0x10.
    // ds:0x34 = clamped-to-0, but ax itself stays UNCLAMPED (the negative
    // branch jumps past the store only) -> ds:0x36 = RAW ax + 0x160.
    uint16_t vpx = g.viewport_x();
    uint16_t ax_raw = (uint16_t)(vpx - 0x10);
    g.scratch_34(((int16_t)vpx >= (int16_t)0x10) ? ax_raw : 0);
    g.scratch_36((uint16_t)(ax_raw + (g.eng.view_w + 0x20))); // uses ORIGINAL ax; W + 0x20 = 0x160
    // Y (orig eips 0x3C25-0x3C36): SUB ax,10h; JNS (= bit15 of the RESULT);
    // MOV ax,0 — here ax IS clamped, so BOTH ds:0x38 and ds:0x3A derive from
    // the clamped value (the old dead function derived 0x3A from raw).
    ax_raw = (uint16_t)(g.viewport_y() - 0x10);
    if (ax_raw & 0x8000) ax_raw = 0;             // JNS taken = bit15 clear
    g.scratch_38(ax_raw);
    g.scratch_3a((uint16_t)(ax_raw + 0xD0));
    // Despawn loop (orig eips 0x3C3C-0x3C90), si=6..table_end. Each check is
    // ADD/SUB (16-bit wrap, flags discarded) then SUB bound + JL/JGE — i.e. a
    // SIGNED COMPARE of the wrapped sum against the bound read from memory.
    uint16_t te = g.obj_count();
    for (uint16_t si = 6; (int16_t)si < (int16_t)te; si += 2) {
        if (g.obj_at(si).code_seg() == 0) continue;        // dead slot
        if (g.obj_at(si).flags() & 0x800) continue;        // permanent object
        uint16_t x  = g.obj_at(si).world_x();
        uint16_t hw = g.obj_at(si).half_w();
        uint16_t y  = g.obj_at(si).world_y();
        uint16_t hh = g.obj_at(si).half_h();
        bool outside = false;
        if      ((int16_t)(uint16_t)(x + hw) <  (int16_t)g.scratch_34()) outside = true;
        else if ((int16_t)(uint16_t)(x - hw) >= (int16_t)g.scratch_36()) outside = true;
        else if ((int16_t)(uint16_t)(y + hh) <  (int16_t)g.scratch_38()) outside = true;
        else if ((int16_t)(uint16_t)(y - hh) >= (int16_t)g.scratch_3a()) outside = true;
        // UX stage 8 step 2 (co-op): the object stays while any other player's camera window holds it
        if (outside && g_v2_coop_players > 1 && !v2_coop_outside_all(g, si)) outside = false;
        if (outside) g.obj_at((uint16_t)(si)).flags((uint16_t)(g.obj_at((uint16_t)(si)).flags() | (0x200)));        // mark for despawn
    }
}

// sub_13ae0 (seg000 eips 0x3ae0..0x3ba4): spawn one visible spawn-table entry.
// si_idx = spawn index, di_off = byte offset of the entry. STC (true) on the
// 0xFFFF terminator; CLC otherwise (out-of-band / duplicate = no-op).
bool v2_spawn_visible_entry_13ae0(GameState& g, uint16_t si_idx, uint16_t di_off) {
    uint16_t sx = g.word((uint16_t)(di_off + DS_SPAWN_TABLE));             // 0x3ae0 ax=[di+25F6]
    if (sx == 0xFFFF) return true;                                         // 0x3ae7 -> loc_13ba3 STC
    uint16_t hw = g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 4)));
    // orig: ADD ax,hw (wraps); SUB ax,[34]; JGE — a SIGNED OPERAND compare
    // of the wrapped sum vs the bound (class #16: not the sign of the
    // truncated full difference).
    if ((int16_t)(uint16_t)(sx + hw) <  (int16_t)g.scratch_34()) return false; // 0x3af4
    if ((int16_t)(uint16_t)(sx - hw) >= (int16_t)g.scratch_36()) return false; // 0x3b05
    uint16_t sy = g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 2)));
    uint16_t hh = g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 6)));
    if ((int16_t)(uint16_t)(sy + hh) <  (int16_t)g.scratch_38()) return false; // 0x3b16
    if ((int16_t)(uint16_t)(sy - hh) >= (int16_t)g.scratch_3a()) return false; // 0x3b27
    // 0x3b2a: ds:32 = spawn index — written BEFORE the dedup scan.
    g.mode_word(si_idx);
    // Dedup scan from ds:33C: POST-test loop (orig loc_13b32 body first,
    // ADD si,2 / CMP si,[372] / JL at the bottom) — the START slot is tested
    // even when [33C] >= [372] (divergence #36: the old pre-test form skipped
    // the whole scan there).
    uint16_t si2 = g.obj_scan_start();
    do {
        ObjMem o{g, si2};                            // scanned object slot (cursor)
        if (o.code_seg() != 0 &&
            o.anim_sub() == g.mode_word())
            return false;                            // 0x3b41 -> loc_13ba0 CLC (already spawned)
        si2 += 2;                                    // loc_13b43
    } while ((int16_t)si2 < (int16_t)g.obj_count());
    // 0x3b4c: PUSH di + bounds; stage the entry fields; call sub_13809.
    uint16_t save_34 = g.scratch_34();
    uint16_t save_36 = g.scratch_36();
    uint16_t save_38 = g.scratch_38();
    uint16_t save_3A = g.scratch_3a();
    g.text_col(g.word((uint16_t)(di_off + DS_SPAWN_TABLE)));        // 0x3b5d
    g.text_row(g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 2))));  // 0x3b64
    g.spawn_tbl_lo(g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 4)))); // 0x3b6b
    g.spawn_tbl_hi(g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 6)))); // 0x3b72
    g.spawn_pool_sel(g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 12))));          // 0x3b79
    uint16_t code_seg_idx = g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 8)));     // 0x3b80
    uint16_t anim_idx = g.word((uint16_t)(di_off + (DS_SPAWN_TABLE + 10)));        // 0x3b84
    // 0x3b88: di = ds:32 -> call sub_13809
    v2_spawn_object_13809(g, code_seg_idx, g.mode_word(), anim_idx);
    g.scratch_3a(save_3A);       // 0x3b8f POP-restore
    g.scratch_38(save_38);
    g.scratch_36(save_36);
    g.scratch_34(save_34);
    return false;                                    // loc_13ba1 CLC
}

// loc_13a94: clamp bounds + spawn loop (per-entry body = sub_13ae0).
// Called from sub_13a14/sub_13a34/loc_13a54/loc_13a74 (scroll spawn) and sub_13a0e (init spawn).
// Bounds (ds:0x34/0x36/0x38/0x3A) must be set by caller before calling.
void v2_spawn_bounds_scan_13a94(GameState& g) {
    if ((int16_t)g.scratch_34() < 0) g.scratch_34(0);
    if ((int16_t)g.scratch_36() < 0) g.scratch_36(0);
    if ((int16_t)g.scratch_38() < 0) g.scratch_38(0);
    if ((int16_t)g.scratch_3a() < 0) g.scratch_3a(0);
    g.cur_obj(0xFFFF);
    for (uint16_t si_idx = 0, di_off = 0; ; si_idx++, di_off += 0x0E) {
        if (v2_spawn_visible_entry_13ae0(g, si_idx, di_off)) break;   // CALL / JC
    }
}

// sub_13a0e: initial viewport scan — called from sub_11080 level init.
// sub_139ef sets full viewport bounds, then loc_13a94 spawns all objects in view.
void v2_spawn_visible_13a0e(GameState& g) {
    v2_viewport_bounds_139ef(g);                            // 0x3a0e CALL sub_139EF
    v2_spawn_bounds_scan_13a94(g);                          // 0x3a11 JMP loc_13a94
}

// sub_11446: game mode init. NOT just sound — creates game objects based on mode.
// byte_2AA9A (ds:0x25BA) = mode. Mode 0 = normal gameplay.
// Does NOT consume di — reads from fixed DS addresses.
// sub_11569: creates 3 viking objects from position table at ds:[di_table].
// Table: 3 entries × (X word, Y word, anim_flags word) = 18 bytes.
// Code_seg indices: 1 (first), 0 (second), 2 (third).
void v2_spawn_vikings_11569(GameState& g, uint16_t di_table) {
    v2_cc_v2_hit(CC_11569);   // M1 wave-2
    // First viking (code_seg = 1)
    g.text_col(g.word(di_table));
    g.text_row(g.word((uint16_t)(di_table + 2)));
    uint16_t si_anim = g.word((uint16_t)(di_table + 4)) | g.spawn_anim();
    g.cur_obj(0xFFFF);
    v2_spawn_object_13809(g, 1, 0xFFFF, si_anim);
    // Second viking (code_seg = 0)
    g.text_col(g.word((uint16_t)(di_table + 6)));
    g.text_row(g.word((uint16_t)(di_table + 8)));
    si_anim = g.word((uint16_t)(di_table + 0xA)) | g.spawn_anim();
    g.cur_obj(0xFFFF);
    v2_spawn_object_13809(g, 0, 0xFFFF, si_anim);
    // Third viking (code_seg = 2) — tail call (jmp sub_13809)
    g.text_col(g.word((uint16_t)(di_table + 0xC)));
    g.text_row(g.word((uint16_t)(di_table + 0xE)));
    si_anim = g.word((uint16_t)(di_table + 0x10)) | g.spawn_anim();
    g.cur_obj(0xFFFF);
    v2_spawn_object_13809(g, 2, 0xFFFF, si_anim);
}

// sub_11383: find end of spawn table. Returns di = end index + 2.
uint16_t v2_spawn_table_end_11383(GameState& g) {
    uint16_t di = 0;
    while (g.word((uint16_t)(di + DS_SPAWN_TABLE)) != 0xFFFF) di += 0x0E;   // 16-bit wrap
    return di + 2;
}

// ============================================================================
// sub_13d68 / sub_13dd6 / sub_13e15 — sub-sprite slot allocation family.
// Extracted from the two divergent inline copies (v2_spawn_object_13809 and
// v2_vm_op_14_spawn) and rewritten line-by-line against the orig
// asm; both former inline sites now call these. Covered by FNSELFTEST
// (synthetic differential vs the isolated orig oracle).
// ============================================================================

// sub_13d68 (orig eips 0x3D68-0x3DD5): scan the sub-sprite pool for a
// contiguous run of [si+0x1AD5] free slots ((|[di+0x44D]|[di+0x114D]) == 0).
// Pool by ds:0x374: >=2 -> [0,0x30), 1 -> [0x30,0x50), 0 -> [0x48,0x100).
// Writes ds:0x32 = pool limit; ds:0x3A = candidate start and ds:0x38 =
// candidate end at EVERY loc_13daa entry (also on later-failed candidates).
// Returns CF: true = no space (STC). The caller copies ds:0x3A/0x38 into
// [si+0x1A85]/[si+0x1AAD] on success (orig sub_13809 eips 0x3839-0x3843).
static bool v2_slot_alloc_13d68(GameState& g, uint16_t si) {
    uint16_t di, lim;
    uint16_t ds374 = g.spawn_pool_sel();
    if (ds374 == 0)      { di = 0x48; lim = 0x100; }   // loc_13d8c
    else if (ds374 == 1) { di = 0x30; lim = 0x50;  }   // loc_13d81
    else                 { di = 0;    lim = 0x30;  }
    g.mode_word(lim);
    for (;;) {
        // loc_13d95: slot check runs BEFORE the limit compare (orig order:
        // test slot, advance, JL back) — the start slot is always tested.
        while ((g.obj_at(di).spr_flags() |
                g.obj_at(di).spr_dirty()) != 0) {
            di += 2;
            if ((int16_t)di >= (int16_t)lim) return true;   // loc_13da8: STC
        }
        // loc_13daa: record candidate start/end unconditionally.
        g.scratch_3a(di);
        uint16_t end = (uint16_t)(g.obj_at(si).sub_count() * 2 + di);
        g.scratch_38(end);
        // loc_13db9: verify the run is contiguous. Both exits compare for
        // EQUALITY (JZ), exactly like orig — not >=.
        for (;;) {
            di += 2;
            if (di == end) return false;                    // loc_13dd4: CLC
            if (di == g.mode_word()) return true;  // loc_13da8: STC
            if ((g.obj_at(di).spr_flags() |
                 g.obj_at(di).spr_dirty()) == 0) continue;
            break;   // occupied -> jmp loc_13d95 (restart full scan from here)
        }
    }
}

// sub_13dd6 (orig eips 0x3DD6-0x3E14): init the allocated slots
// [si+0x1A85 .. si+0x1AAD). do-while like orig (first write unconditional,
// signed JL bottom test). ds:0x2E73 and [si+0x1855] are re-read EVERY
// iteration exactly like orig — the loop's own writes can alias them at
// out-of-pool di values, so hoisting would diverge.
static void v2_slot_init_13dd6(GameState& g, uint16_t si) {
    ObjMem self{g, si};
    uint16_t ax = (uint16_t)(((self.flags() & 0xCE) << 3) | SPRF_ACTIVE);   // OBJF_HFLIP / OBJF_VFLIP and the colours, three places up
    uint16_t cx = self.sub_end();
    uint16_t di = self.sub_slot();
    do {
        ObjMem sub{g, di};                       // sub-sprite slot (cursor, re-created per iter)
        sub.spr_flags(ax);
        sub.spr_class(0);
        sub.spr_dirty(0x204);
        sub.spr_seg(g.seg_sprite());
        sub.spr_off(self.sprite_base());
        di += 2;
    } while ((int16_t)di < (int16_t)cx);
}

// sub_13e15 (orig eips 0x3E15-0x3E51): per-slot size/type init. bp = 2*(flags
// bit0), constant across the loop. do-while like orig (first slot always
// written, signed JL bottom test).
static void v2_slot_size_init_13e15(GameState& g, uint16_t si) {
    ObjMem self{g, si};
    uint16_t bp = (uint16_t)((self.flags() & 1) << 1);
    uint16_t cx = self.sub_end();
    uint16_t di = self.sub_slot();
    do {
        ObjMem sub{g, di};       // sub-sprite slot (cursor)
        if (bp != 0) {           // loc_13e26 taken path: 16x16
            sub.spr_strips(0x20);
            sub.spr_flags(sub.spr_flags() | 2);
        } else {                 // loc_13e3f: 8x8
            sub.spr_strips(8);
            sub.spr_flags(sub.spr_flags() | 1);
        }
        di += 2;
    } while ((int16_t)di < (int16_t)cx);
}

// sub_13809: shared object creation function.
// ax = code_seg_idx, di_spawn = spawn index (0xFFFF for non-spawn), si_anim = animation flags.
// sub_13d30 (seg000 eips 0x3D30..0x3D51): spawn-permission gate. STC when
// ds:0x32F (transition) is set, or when di != 0xFFFF and the kill-bit table
// byte ds:[di>>3 + 0x356] has bit LUT_BYTE_OR[di&7] set. CLC = allowed.
bool v2_spawn_gate_13d30(GameState& g, uint16_t di_spawn) {
    if (g.transition() != 0) return true;      // 0x3D30 JNZ → STC
    if (di_spawn == 0xFFFF) return false;                       // 0x3D37 JZ → CLC
    uint16_t bit = di_spawn & 7;
    uint16_t boff = di_spawn >> 3;
    if (g.byte((uint16_t)(boff + 0x356)) & g.byte((uint16_t)(bit - LUT_BYTE_OR))) return true;
    return false;
}
// sub_13d52 (seg000 eips 0x3D52..0x3D67): first free slot in 0..0x28.
// Returns si with CLC, or -1 for the STC full-table exit.
int32_t v2_spawn_slot_13d52(GameState& g) {
    for (uint16_t s2 = 0; s2 < 0x28; s2 += 2)
        if (g.obj_at(s2).code_seg() == 0) return (int32_t)s2;
    return -1;
}

// pos_x/pos_y = world position. Returns true if created, false if failed.
// sub_12f82 (seg000 eips 0x2f82..0x2fb2): sprite resource lookup by chunk id.
// 0xFFFF -> base 0, CLC. 0xFFFE -> INC ds:374, base 0, CLC. Else scan the
// 32-entry id table ds:[di+12AD]: hit -> base = ds:[di+12ED], CLC; miss -> STC
// (orig leaves AX = chunk_id on the miss path; callers only test CF).
static bool v2_sprite_res_lookup_12f82(GameState& g, uint16_t chunk_id, uint16_t* base_out) {
    if (chunk_id == 0xFFFF) { *base_out = 0; return false; }           // 0x2f85 -> loc_12fa5
    if (chunk_id == 0xFFFE) {                                          // 0x2f8a -> loc_12faa
        g.spawn_pool_sel((uint16_t)(g.spawn_pool_sel() + 1)); // INC ds:374
        *base_out = 0;
        return false;                                                  // CLC
    }
    for (uint16_t di = 0; (int16_t)di < 0x40; di += 2) {               // 0x2f98 CMP di,40h / JL
        if (g.word((uint16_t)(di + DS_SPRITE_RES_ID)) == chunk_id) {  // 0x2f8f
            *base_out = g.word((uint16_t)(di + DS_SPRITE_RES_BASE));  // loc_12f9f
            return false;                                              // CLC
        }
    }
    return true;                                                       // 0x2f9d STC
}

// sub_13e52 (seg000 eips 0x3e52..0x3fc0): object template init — fill a fresh
// object slot si from the 0x15-byte anim header at es:[bx] (es = ds:2E67) plus
// spawn scratch (ds:34/36/38/374/6C/6E/42/3E0/3E2). CF=1 when the sprite
// resource lookup (sub_12f82) fails; the caller (sub_13809) then frees the slot.
static bool v2_obj_template_init_13e52(GameState& g, uint16_t si, uint16_t bx) {
    // v2-only resolve guard: orig es=ds:2E67 is always mapped; outside verify
    // v2 needs the shadow animdata snapshot before templates can be read
    // (v2_resolve_segment maps the segment word onto it).
    if (!v2_replay_verify_active && !g.eng.mem.animdata_valid) return true;
    uint8_t* aes = v2_resolve_segment(g.seg_anim(), g); // 0x3e52 mov es, ds:2E67h
    ObjMem obj{g, si};   // spawned object slot view
    obj.anim_idx(g.scratch_34());            // 0x3e56 [si+16ED] = ds:34
    obj.anim_sub(g.scratch_36());            // 0x3e5d [si+16C5] = ds:36
    obj.flags(g.scratch_38());            // 0x3e64 [si+1585] = ds:38
    obj.spawn_pool(g.spawn_pool_sel());      // 0x3e6b [si+169D] = ds:374
    g.spawn_pool_sel(0);                              // 0x3e72 ds:374 = 0
    uint16_t sprite_base = 0;
    if (v2_sprite_res_lookup_12f82(g, ld16u(aes + bx), &sprite_base)) {
        // the level loads no such sprite bank: the object never spawns (sub_13809 frees the slot
        // on this CF) — reported for the content checks; ds:34/36 still hold the class and the
        // spawn index sub_13809 staged (v2_content_miss_report, debug/probes.cpp)
        v2_content_miss_report("V2-SPAWN-FAIL", g, g.scratch_34(), ld16u(aes + bx), g.scratch_36());
        return true;                                                   // 0x3e7e JC -> RETN (CF=1)
    }
    obj.sprite_base(sprite_base);                             // loc_13e81 [si+1855] = ax
    // 0x3e85: orig reads WORD es:[bx+2]; TEST ax,80h and AND ax,7Fh only see
    // the low byte, so a byte read is bit-identical.
    uint8_t ss_byte = aes[(uint16_t)(bx + 2)];
    if (ss_byte & 0x80) g.spawn_pool_sel((uint16_t)(g.spawn_pool_sel() + 2)); // 0x3e8e ds:374 += 2
    obj.sub_count((uint16_t)(ss_byte & 0x7F));                // loc_13e93 [si+1AD5]
    obj.pc((uint16_t)(ld16u(aes + (uint16_t)(bx + 3)) + 3)); // 0x3e9a [si+132D]
    obj.code_seg(g.seg_anim());                        // 0x3ea5 [si+1355] = ds:2E67
    obj.res_handle(ld16u(aes + (uint16_t)(bx + 7)));   // 0x3eac [si+15AD]
    obj.width((uint16_t)aes[(uint16_t)(bx + 9)]);            // 0x3eb4 ah=0; al=es:[bx+9]
    obj.height((uint16_t)aes[(uint16_t)(bx + 0xA)]);          // 0x3ebe (ah still 0)
    obj.res_cost(ld16u(aes + (uint16_t)(bx + 0xB))); // 0x3ec6 [si+15D5]
    obj.state_idx(ld16u(aes + (uint16_t)(bx + 0xD))); // 0x3ece [si+15FD]
    obj.class_bits(ld16u(aes + (uint16_t)(bx + 0xF))); // 0x3ed6 [si+1625]
    obj.vel_x_max(ld16u(aes + (uint16_t)(bx + 0x11)));// 0x3ede [si+178D]
    obj.vel_y_max(ld16u(aes + (uint16_t)(bx + 0x13)));// 0x3ee6 [si+17B5]
    uint16_t pos_x = g.text_col();                                     // 0x3eee ax = ds:6C
    obj.world_x(pos_x);                                       //        [si+173D] = ax
    obj.x_prev(pos_x);                                       //        [si+13A5] = ax
    uint16_t pos_y = g.text_row();                                     // 0x3ef9 ax = ds:6E
    obj.world_y(pos_y);                                       //        [si+1765] = ax
    obj.y_prev(pos_y);                                       //        [si+13CD] = ax
    obj.parent(g.cur_obj());                                  // 0x3f04 [si+1805] = ds:42
    obj.frac_x(0);                                            // 0x3f0b [si+19BD]
    obj.frac_y(0);                                            // 0x3f11 [si+19E5]
    obj.timer(0);                                             // 0x3f17 [si+1715]
    obj.anim_dx(0);                                           // 0x3f1d [si+164D]
    obj.anim_dy(0);                                           // 0x3f23 [si+1675]
    obj.vel_x(0);                                             // 0x3f29 [si+1945]
    obj.vel_y(0);                                             // 0x3f2f [si+196D]
    obj.type_id(0);                                           // 0x3f35 [si+17DD]
    obj.state_18a5(0);                                        // 0x3f3b [si+18A5]
    obj.state_18cd(0);                                        // 0x3f41 [si+18CD]
    obj.cur_sprite(0xFFFF);                               // 0x3f47 [si+191D]
    obj.state_187d(0);                                        // 0x3f4d [si+187D]
    obj.state_18f5(0);                                        // 0x3f53 [si+18F5]
    obj.child(0xFFFF);                                        // 0x3f59 [si+182D]
    obj.anim_pc(0xFFFF);                                      // 0x3f5f [si+1A0D]
    obj.anim_table(0xFFFF);                                   // 0x3f65 [si+141D]
    // 0x3f6b..0x3f99: bbox from the world pos and w/h fields just stored.
    {
        uint16_t ax = (uint16_t)(obj.width() >> 1);             // 0x3f6b/0x3f6f
        uint16_t dx = (uint16_t)(obj.world_x() - ax);           // 0x3f71/0x3f75
        obj.bbox_x0(dx);                                      // 0x3f77 [si+1535]
        dx = (uint16_t)(dx + obj.width() - 1);                  // 0x3f7b/0x3f7f
        obj.bbox_x1(dx);                                      // 0x3f80 [si+155D]
        ax = (uint16_t)(obj.height() >> 1);                     // 0x3f84/0x3f88
        dx = (uint16_t)(obj.world_y() - ax);                    // 0x3f8a/0x3f8e
        obj.bbox_y0(dx);                                      // 0x3f90 [si+14E5]
        dx = (uint16_t)(dx + obj.height() - 1);                 // 0x3f94/0x3f98
        obj.bbox_y1(dx);                                      // 0x3f99 [si+150D]
    }
    // 0x3f9d: ds:3E0 signed<0 -> derive half sizes from the h/w fields.
    uint16_t half_ax = g.spawn_tbl_lo();                               // 0x3f9d ax = ds:3E0
    if ((int16_t)half_ax < 0) {                                        // 0x3fa3 JGE loc_13fb4
        g.spawn_tbl_hi((uint16_t)(obj.height() >> 1));          // 0x3fa5..0x3fab ds:3E2
        half_ax = (uint16_t)(obj.width() >> 1);                 // 0x3fae/0x3fb2
    }
    obj.half_w(half_ax);                                      // loc_13fb4 [si+14BD]
    obj.half_h(g.spawn_tbl_hi());                             // 0x3fb8 [si+1495] = ds:3E2
    return false;                                                      // 0x3fbf CLC
}

// sub_13809 (seg000 eips 0x3809..0x386a): spawn object.
// Inputs (orig regs): ax = code_seg_idx, di = spawn table index (0xFFFF = none),
// si = anim flags; position pre-staged in ds:6C/6E by the caller.
// Returns the new slot (orig: DI, CLC) or -1 (orig: DI=0, STC).
int32_t v2_spawn_object_13809(GameState& g, uint16_t code_seg_idx, uint16_t di_spawn,
                          uint16_t si_anim) {
    v2_cc_v2_hit(CC_13809);   // M1 wave-2
    // V2_VIK_DBG=1 logs every spawn call with its args and outcome: the v2_probe_vik_spawn_* calls below
    // (debug/probes_vik.cpp).
    g.scratch_34(code_seg_idx);                    // 0x3809
    g.scratch_36(di_spawn);                        // 0x380c
    g.scratch_38(si_anim);                         // 0x3810
    // sub_13d30 gate + sub_13d52 slot probe (extracted, units 121-122).
    if (v2_spawn_gate_13d30(g, di_spawn)) {
        v2_probe_vik_spawn_denied(g, code_seg_idx, di_spawn, si_anim, "GATE-DENY");
        return -1;   // 0x3817 JC loc_13866 (denied)
    }
    int32_t slot = v2_spawn_slot_13d52(g);             // 0x3819
    if (slot < 0) {
        v2_probe_vik_spawn_denied(g, code_seg_idx, di_spawn, si_anim, "TABLE-FULL");
        return -1;                           // 0x381c JC loc_13866 (table full)
    }
    v2_probe_vik_spawn_slot(g, code_seg_idx, di_spawn, si_anim, (uint16_t)slot);
    uint16_t new_si = (uint16_t)slot;
    uint16_t bx = (uint16_t)(code_seg_idx * 0x15);     // 0x381e..0x3826 ax*15h -> bx
    if (v2_obj_template_init_13e52(g, new_si, bx)) {   // 0x3828 call sub_13E52
        // 0x382b JC loc_13860: free the slot, creation fails.
        v2_probe_vik_spawn_failed(code_seg_idx, "TEMPLATE-FAIL");
        g.obj_at((uint16_t)(new_si)).code_seg(0);       // [si+1355] = 0
        return -1;                                     // loc_13866: DI=0, STC
    }
    ObjMem obj{g, new_si};
    // sub_13d68 + sub_13dd6 + sub_13e15: sub-sprite allocation + init.
    // Extracted shared functions (see definitions above) — this used to be an
    // inline copy that drifted from the op_14 one: pre-tested
    // loops instead of orig's do-while, hoisted per-iteration reads.
    if (obj.sub_count() != 0) {                 // 0x382d CMP [si+1AD5],0
        if (v2_slot_alloc_13d68(g, new_si)) {          // 0x3834 call sub_13D68
            // 0x3837 JC loc_13860: no space — clear slot, creation fails.
            v2_probe_vik_spawn_failed(code_seg_idx, "SUBALLOC-FAIL");
            obj.code_seg(0);
            return -1;
        }
        // orig sub_13809 eips 0x3839-0x3843: ds:0x3A/0x38 -> [si+1A85]/[si+1AAD]
        obj.sub_slot(g.scratch_3a());
        obj.sub_end(g.scratch_38());
        v2_slot_init_13dd6(g, new_si);                 // 0x3847
        v2_slot_size_init_13e15(g, new_si);            // 0x384a
    }
    // loc_1384d: update table end
    if ((int16_t)new_si >= (int16_t)g.obj_count()) {  // CMP si,ds:372 / JL
        g.obj_count(new_si + 2);   // 0x3853/0x3857
    }
    return (int32_t)new_si;                            // loc_1385c: DI=SI, CLC
}

// sub_11080: master level init — exact replica of original call chain.
// Called when level changes (from sub_10138 or game start).
// sub_14207 init: sub_15517 + clear priority + collision.
// Exact replica of eip 0x4207-0x4210. Called at start of every VM pass.
// sub_12fe5 sub-sprite loop body (orig loc_1301B): apply the per-frame
// position delta to every sub-sprite of object di. The orig loop is a
// DO-WHILE (body, then ADD si,2 / CMP si,cx / JL) — it runs at least once
// even if [di+1A85h] >= [di+1AADh]. Callers replicate the gates
// ([di+1355h]!=0, [di+1AD5h]!=0, (tx|ty)!=0) before calling.
static void v2_subsprite_delta_apply(GameState& g, uint16_t di, uint16_t tx, uint16_t ty) {
    ObjMem self{g, di};
    uint16_t cx = self.sub_end();
    uint16_t si = self.sub_slot();
    do {
        ObjMem sub{g, si};                                        // sub-sprite slot (cursor)
        sub.spr_x(sub.spr_x() + tx);        // ADD [si+64Dh], ax
        sub.spr_y(sub.spr_y() + ty);        // ADD [si+74Dh], dx
        sub.spr_dirty(0x202);                           // MOV [si+114Dh], 202h
        si += 2;
    } while ((int16_t)si < (int16_t)cx);                     // CMP si,cx / JL
}

// Delta functions off_30BC0[0/2/4] — sub-sprite catch-up per frame.
// Exact IDIV model: the NEGATIVE branch sets DX=0 manually (no CWD!), so the
// dividend is 0:|d| — at d=-0x8000, NEG leaves 0x8000 and 0x00008000/3 =
// +10922 r 2 (a C-level `-d` on int16 would overflow instead).

// sub_1227e (type 0, bx=0): reduce d by 2/3|d| (round the reduction up at r>=2).
static int16_t v2_delta_1227e(int16_t d) {
    if (d < 0) {                                        // JGE loc_122A5
        uint16_t a = neg16((uint16_t)d);                // NEG ax
        uint16_t q = (uint16_t)((uint32_t)a / 3);       // DX=0; IDIV bx(3)
        uint16_t r = (uint16_t)((uint32_t)a % 3);
        uint16_t red = (uint16_t)(q << 1);              // SHL ax,1 → bx
        if ((int16_t)r >= 2) red++;                     // CMP dx,2 / JGE → INC bx
        return (int16_t)((uint16_t)d + red);            // ADD ax, bx (ax = original d)
    }
    int16_t q = (int16_t)(d / 3), r = (int16_t)(d % 3); // CWD; IDIV bx(3)
    uint16_t red = (uint16_t)((uint16_t)q << 1);
    if (r >= 2) red++;
    return (int16_t)((uint16_t)d - red);                // SUB ax, bx
}

// sub_122c0 (type 1, bx=2): |d|/3 rounded up at r>=2, sign restored.
static int16_t v2_delta_122c0(int16_t d) {
    if (d < 0) {
        uint16_t a = neg16((uint16_t)d);
        uint16_t q = (uint16_t)((uint32_t)a / 3);
        uint16_t r = (uint16_t)((uint32_t)a % 3);
        if ((int16_t)r >= 2) q++;                       // loc_122DB: INC ax
        return (int16_t)neg16(q);                       // NEG ax
    }
    int16_t q = (int16_t)(d / 3), r = (int16_t)(d % 3);
    if (r >= 2) q++;                                    // loc_122EF: INC ax
    return q;
}

// sub_122f3 (type 2, bx=4): |d|/3 truncated, sign restored.
static int16_t v2_delta_122f3(int16_t d) {
    if (d < 0) {
        uint16_t a = neg16((uint16_t)d);
        uint16_t q = (uint16_t)((uint32_t)a / 3);
        return (int16_t)neg16(q);                       // NEG ax
    }
    return (int16_t)(d / 3);                            // CWD; IDIV
}

// compose.h (the presenter's MOTION EXACT): the catch-up delta of sub-frame `type` (0 / 1 / 2 =
// render1 / 2 / 3) for a whole step d — the three sum to d
int16_t v2_subsprite_delta_fn(int type, int16_t d) {
    return type == 0 ? v2_delta_1227e(d) : type == 1 ? v2_delta_122c0(d) : v2_delta_122f3(d);
}

// sub_12fe5: per-object sub-sprite catch-up. Gates ([di+1355h]!=0,
// [di+1AD5h]!=0, (tx|ty)!=0) then the DO-WHILE slot loop
// (v2_subsprite_delta_apply). Orig computes the Y delta FIRST (through
// off_30BC0[bx] → dx), then the X delta (→ ax kept in ax).
static void v2_subsprite_catchup_12fe5(GameState& g, uint16_t di, int type) {
    ObjMem o{g, di};
    if (o.code_seg() == 0) return;
    if (o.sub_count() == 0) return;
    int16_t dy = (int16_t)(o.world_y() - o.y_prev());
    int16_t dx = (int16_t)(o.world_x() - o.x_prev());
    int16_t ty, tx;
    switch (type) {
    case 0:  ty = v2_delta_1227e(dy); tx = v2_delta_1227e(dx); break;
    case 1:  ty = v2_delta_122c0(dy); tx = v2_delta_122c0(dx); break;
    default: ty = v2_delta_122f3(dy); tx = v2_delta_122f3(dx); break;
    }
    if (((uint16_t)tx | (uint16_t)ty) == 0) return;     // OR cx,dx / JZ
    v2_subsprite_delta_apply(g, di, (uint16_t)tx, (uint16_t)ty);
}

// sub_12fc6 / sub_12fcb / sub_12fd0 (loc_12FD5): walk objects from
// [ds:372h]-2 down to 0 (MOV di,[372h]; SUB di,2; loop: CALL sub_12fe5;
// SUB di,2; JNS loop). The FIRST call happens unconditionally — with
// [ds:372h]==0 orig still calls sub_12fe5 once with di=0xFFFE (its gates
// then read wrapped addresses). DO-WHILE, not a pre-test loop.
static void v2_subsprite_walk_12fc6_family(GameState& g, int type) {
    int16_t di = (int16_t)(g.obj_count() - 2);
    do {
        v2_subsprite_catchup_12fe5(g, (uint16_t)di, type);
        di -= 2;                                        // SUB di,2 / JNS
    } while (di >= 0);
}
void v2_subsprite_walk_12fc6(GameState& g) { v2_subsprite_walk_12fc6_family(g, 0); }
void v2_subsprite_walk_12fcb(GameState& g) { v2_subsprite_walk_12fc6_family(g, 1); }
void v2_subsprite_walk_12fd0(GameState& g) { v2_subsprite_walk_12fc6_family(g, 2); }

// sub_15517 (eip 0x5517-0x552F): clear X/Y velocity for all objects.
// Orig is a do-while (MOV si,[372]; SUB si,2; body; SUB si,2; JNS body):
// the FIRST slot is written unconditionally — with [372]=0 the body runs
// once at si=0xFFFE, wrapping the field addresses to 0x1943/0x196B
// (divergence #30, same class as #29).
void v2_clear_velocities_15517(GameState& g) {
    uint16_t si = (uint16_t)(g.obj_count() - 2);
    do {
        g.obj_at((uint16_t)(si)).vel_x(0);
        g.obj_at((uint16_t)(si)).vel_y(0);
        si = (uint16_t)(si - 2);
    } while (!(si & 0x8000));   // JNS: repeat while the new si has bit 15 clear
}

// V2 post-VM game loop
// ---- v2_game_loop_post_vm orchestration steps (B2: extracted inline blocks) ----
// backup X/Y prev + clamp/apply per-object velocity to world+bbox (orig sub_1386b)
void v2_apply_velocity_1386b(GameState& g) {
        uint16_t table_end = g.obj_count();
        for (uint16_t di = 0; di == 0 || (int16_t)di < (int16_t)table_end; di += 2) {   // orig do-while (ADD di,2; CMP di,[372]; JL)
            if (g.obj_at((uint16_t)di).code_seg() == 0) continue;
            // Backup current X/Y
            g.obj_at((uint16_t)(di)).x_prev(g.obj_at((uint16_t)di).world_x());
            g.obj_at((uint16_t)(di)).y_prev(g.obj_at((uint16_t)di).world_y());
            // If collision state == 0xFFFF → apply velocity
            if (g.obj_at((uint16_t)di).anim_table() != 0xFFFF) continue;

            // X velocity: clamp to max, apply fractional accumulator, add to position
            {
                int16_t vel = (int16_t)g.obj_at((uint16_t)di).vel_x();
                int16_t max_vel = (int16_t)g.obj_at((uint16_t)di).vel_x_max();
                if (vel >= 0) {
                    if (vel >= max_vel) vel = max_vel;
                } else {
                    int16_t neg = -vel;
                    if (neg >= max_vel) neg = max_vel;
                    vel = -neg;
                }
                // ADD [di+19BD], al; ADC ah, 0; SAR ax, 8
                int16_t ax = vel;
                uint8_t al = ax & 0xFF;
                uint8_t ah = (ax >> 8) & 0xFF;
                uint16_t add_result = (uint16_t)g.obj_at((uint16_t)di).frac_x_lob() + al;
                g.obj_at((uint16_t)di).frac_x_lob((uint8_t)((uint8_t)add_result));
                uint8_t cf = (add_result >> 8) & 1;
                ah += cf;
                ax = sext8(ah); // SAR ax, 8
                g.obj_at((uint16_t)(di)).vel_x((uint16_t)ax);
                g.obj_at((uint16_t)(di)).world_x((uint16_t)(g.obj_at((uint16_t)(di)).world_x() + ((uint16_t)ax))); // X world
                g.obj_at((uint16_t)(di)).bbox_x0((uint16_t)(g.obj_at((uint16_t)(di)).bbox_x0() + ((uint16_t)ax))); // X start
                g.obj_at((uint16_t)(di)).bbox_x1((uint16_t)(g.obj_at((uint16_t)(di)).bbox_x1() + ((uint16_t)ax))); // X end
            }

            // Y velocity: same pattern
            {
                int16_t vel = (int16_t)g.obj_at((uint16_t)di).vel_y();
                int16_t max_vel = (int16_t)g.obj_at((uint16_t)di).vel_y_max();
                if (vel >= 0) {
                    if (vel >= max_vel) vel = max_vel;
                } else {
                    int16_t neg = -vel;
                    if (neg >= max_vel) neg = max_vel;
                    vel = -neg;
                }
                int16_t ax = vel;
                uint8_t al = ax & 0xFF;
                uint8_t ah = (ax >> 8) & 0xFF;
                uint16_t add_result = (uint16_t)g.obj_at((uint16_t)di).frac_y_lob() + al;
                g.obj_at((uint16_t)di).frac_y_lob((uint8_t)((uint8_t)add_result));
                uint8_t cf = (add_result >> 8) & 1;
                ah += cf;
                ax = sext8(ah); // SAR ax, 8
                g.obj_at((uint16_t)(di)).vel_y((uint16_t)ax);
                g.obj_at((uint16_t)(di)).world_y((uint16_t)(g.obj_at((uint16_t)(di)).world_y() + ((uint16_t)ax))); // Y world
                g.obj_at((uint16_t)(di)).bbox_y0((uint16_t)(g.obj_at((uint16_t)(di)).bbox_y0() + ((uint16_t)ax))); // Y start
                g.obj_at((uint16_t)(di)).bbox_y1((uint16_t)(g.obj_at((uint16_t)(di)).bbox_y1() + ((uint16_t)ax))); // Y end
            }
        }
}

// sub_14199 (raw-shadow form): tile type at pixel (x, y) — si>>4/di>>4 into
// sub_141a7 = sub_141ba tile read + the cell's class (AND FC00h / XCHG / SHR 2).
// sub_141ba OOB: x-tile >= [25DC] -> 0x400 (type 1), y-tile >= [25DE] -> 0
// (type 0); in-bounds: row LUT [dy*2-0x7098] + tilemap word at es([2E63]).
// (The VM-channel twin is v2_vm_tile_type_px_14199 — DI-track interface.)
static uint16_t v2_tile_type_at_14199(GameState& g, uint16_t x, uint16_t y) {
    uint16_t sx = x >> 4, sy = y >> 4;
    if (sx >= g.map_bp()) return MapCell{0x0400}.cls();
    if (sy >= g.map_height()) return 0;
    uint16_t s2 = (uint16_t)(sx << 1);
    s2 += g.word((uint16_t)((uint16_t)(sy << 1) - LUT_ROW_BASE));
    return MapCell{ld16u(g.eng.mem.tilemap + s2)}.cls();
}

// ground detection + Y position snapping for flag-0x2000 objects (orig sub_1625d)
void v2_ground_snap_1625d(GameState& g) {
        uint16_t table_end = g.obj_count();
        for (uint16_t di = 0; di == 0 || (int16_t)di < (int16_t)table_end; di += 2) {   // orig do-while (ADD di,2; CMP di,[372]; JL)
            g.cur_obj(di);
            if (g.obj_at((uint16_t)di).code_seg() == 0) continue;       // loc_16260
            if (!(g.obj_at((uint16_t)di).flags() & 0x2000)) continue; // loc_1626e
            g.obj_at((uint16_t)(di)).flags((uint16_t)(g.obj_at((uint16_t)(di)).flags() & (0xDFFF)));                // loc_16279: clear 0x2000
            if ((int16_t)g.obj_at((uint16_t)di).anim_dy() < 0) continue; // JNS check

            // loc_16289: tile type at (obj_X, obj_Y_end)
            uint16_t obj_x = g.obj_at((uint16_t)di).world_x();
            uint16_t obj_y_end = g.obj_at((uint16_t)di).bbox_y1();
            uint16_t tile_type = v2_tile_type_at_14199(g, obj_x, obj_y_end);

            int16_t y_adjust;
            bool goto_162e0 = false;

            if (tile_type == 4) {
                // loc_162c4: platform snap — y_adjust = (obj_Y_end & 0xF) + 1
                y_adjust = (int16_t)((obj_y_end & 0xF) + 1);
            } else if (tile_type == 1) {
                // tile_type == 1: check tile above at (obj_X, obj_Y_end - 0x10)
                uint16_t tt_above = v2_tile_type_at_14199(g, obj_x, (uint16_t)(obj_y_end - 0x10));
                if (tt_above >= MapCell::SLOPE) {
                    // loc_162d3: slope above — sub_16390(tt_above) + 0x10
                    y_adjust = v2_slope_diff_16390(g, tt_above, obj_x, di) + 0x10;
                } else if (tt_above == 0 || tt_above == 0xC || tt_above == 3) {
                    // loc_162c4: platform snap
                    y_adjust = (int16_t)((obj_y_end & 0xF) + 1);
                } else {
                    // orig eip 0x62C2 `JNZ loc_162e0`: ax != 3 → loc_162e0 path
                    // (NOT a skip — falls through to other-tile processing).
                    goto_162e0 = true;
                }
            } else {
                goto_162e0 = true;
            }

            if (goto_162e0) {
                // loc_162e0: all other tile types (including >= 0x30)
                // Viking platform check: sub_15fbe(0x89)
                if (di < 6) {
                    // sub_15fbe is one function, the VM's (the opcodes and the generated code call it with theirs):
                    // here it runs on a VM of this object over the same image.
                    V2VM vm{g};
                    vm.obj = di;
                    if (v2_vm_obj_search_down_15fbe(vm, 0x89, di)) continue; // carry → loc_1637f
                }

                // loc_162f4: re-read tile at feet (same result as tile_type)
                if (tile_type >= MapCell::SLOPE) {
                    // Slope at feet: sub_16390(tile_type), no offset
                    y_adjust = v2_slope_diff_16390(g, tile_type, obj_x, di);
                } else {
                    // loc_16311: check if tile is passable (0, 0xC, 3)
                    if (tile_type != 0 && tile_type != 0xC && tile_type != 3) continue; // loc_1637f

                    // loc_1632f: check tile below at (obj_X, obj_Y_end + 0x10)
                    uint16_t tt_below = v2_tile_type_at_14199(g, obj_x, (uint16_t)(obj_y_end + 0x10));
                    if (tt_below >= MapCell::SLOPE) {
                        // loc_16363: slope below — sub_16390(tt_below) - 0x10
                        y_adjust = v2_slope_diff_16390(g, tt_below, obj_x, di) - 0x10;
                    } else if (tt_below == 1 || tt_below == 5 || tt_below == 0x20 ||
                               tt_below == 4 || tt_below == 2) {
                        // loc_16353: solid below — snap up
                        y_adjust = (int16_t)((obj_y_end & 0xF) - 0xF);
                    } else {
                        continue; // loc_1637f
                    }
                }
            }

            // loc_1636d: apply Y adjustment
            di = g.cur_obj(); // reload di from ds:42h
            g.obj_at((uint16_t)(di)).bbox_y0((uint16_t)(g.obj_at((uint16_t)(di)).bbox_y0() - ((uint16_t)y_adjust)));
            g.obj_at((uint16_t)(di)).world_y((uint16_t)(g.obj_at((uint16_t)(di)).world_y() - ((uint16_t)y_adjust)));
            g.obj_at((uint16_t)(di)).bbox_y1((uint16_t)(g.obj_at((uint16_t)(di)).bbox_y1() - ((uint16_t)y_adjust)));
            g.obj_at((uint16_t)(di)).vel_y(0);
        }
}

// collision resolution: velocity apply + hflip/vflip push-apart (orig sub_13916)
void v2_collision_resolve_13916(GameState& g) {
        uint16_t table_end = g.obj_count();
        for (uint16_t si = 0; si == 0 || (int16_t)si < (int16_t)table_end; si += 2) {   // orig do-while: first slot unconditional (ADD si,2; CMP si,[372]; JL)
            if (g.obj_at(si).code_seg() == 0) continue;
            uint16_t coll_state = g.obj_at(si).anim_table();
            if (coll_state == 0xFFFF) continue; // no collision
            if ((int16_t)coll_state >= 0x100) {
                // Simple case: apply stored velocity to position
                int16_t vx = (int16_t)g.obj_at(si).vel_x();
                g.obj_at((uint16_t)(si)).world_x((uint16_t)(g.obj_at((uint16_t)(si)).world_x() + ((uint16_t)vx)));
                g.obj_at((uint16_t)(si)).bbox_x0((uint16_t)(g.obj_at((uint16_t)(si)).bbox_x0() + ((uint16_t)vx)));
                g.obj_at((uint16_t)(si)).bbox_x1((uint16_t)(g.obj_at((uint16_t)(si)).bbox_x1() + ((uint16_t)vx)));
                int16_t vy = (int16_t)g.obj_at(si).vel_y();
                g.obj_at((uint16_t)(si)).world_y((uint16_t)(g.obj_at((uint16_t)(si)).world_y() + ((uint16_t)vy)));
                g.obj_at((uint16_t)(si)).bbox_y0((uint16_t)(g.obj_at((uint16_t)(si)).bbox_y0() + ((uint16_t)vy)));
                g.obj_at((uint16_t)(si)).bbox_y1((uint16_t)(g.obj_at((uint16_t)(si)).bbox_y1() + ((uint16_t)vy)));
                g.obj_at((uint16_t)(si)).anim_table(0xFFFF); // clear collision
            }
            else {
                // Complex case (< 0x100): collision push with flip detection
                uint16_t di_coll = coll_state; // collision partner object
                g.text_row(di_coll);
                g.text_col(si);
                // Check flip flags XOR between objects
                uint16_t flags_xor = g.obj_at(di_coll).flags() ^
                                     g.obj_at(si).flags();
                // Flag 0x40 differs → CALL sub_136a0; 0x80 → CALL sub_13757.
                // Divergence #32: the old inlines duplicated the flip bodies
                // with PRE-TEST sub-sprite loops — orig calls the do-while
                // bodies (units 114-115): empty/inverted ranges write 1 slot.
                v2_flip_pair_for_resolve(g, si, flags_xor);

                // Position delta: bx = partner.X - self.X, cx = partner.Y - self.Y
                int16_t bx_delta = (int16_t)g.obj_at(di_coll).world_x() -
                                   (int16_t)g.obj_at(si).world_x();
                int16_t cx_delta = (int16_t)g.obj_at(di_coll).world_y() -
                                   (int16_t)g.obj_at(si).world_y();

                // X: if flag 0x40 set → bx -= velocity, else bx += velocity
                if (g.obj_at(si).flags() & OBJF_HFLIP) {
                    bx_delta -= (int16_t)g.obj_at(si).vel_x();
                } else {
                    bx_delta += (int16_t)g.obj_at(si).vel_x();
                }
                g.obj_at((uint16_t)(si)).vel_x((uint16_t)bx_delta);
                g.obj_at((uint16_t)(si)).world_x((uint16_t)(g.obj_at((uint16_t)(si)).world_x() + ((uint16_t)bx_delta)));
                g.obj_at((uint16_t)(si)).bbox_x0((uint16_t)(g.obj_at((uint16_t)(si)).bbox_x0() + ((uint16_t)bx_delta)));
                g.obj_at((uint16_t)(si)).bbox_x1((uint16_t)(g.obj_at((uint16_t)(si)).bbox_x1() + ((uint16_t)bx_delta)));

                // Y: if flag 0x80 set → cx -= velocity, else cx += velocity
                if (g.obj_at(si).flags() & OBJF_VFLIP) {
                    cx_delta -= (int16_t)g.obj_at(si).vel_y();
                } else {
                    cx_delta += (int16_t)g.obj_at(si).vel_y();
                }
                g.obj_at((uint16_t)(si)).vel_y((uint16_t)cx_delta);
                g.obj_at((uint16_t)(si)).world_y((uint16_t)(g.obj_at((uint16_t)(si)).world_y() + ((uint16_t)cx_delta)));
                g.obj_at((uint16_t)(si)).bbox_y0((uint16_t)(g.obj_at((uint16_t)(si)).bbox_y0() + ((uint16_t)cx_delta)));
                g.obj_at((uint16_t)(si)).bbox_y1((uint16_t)(g.obj_at((uint16_t)(si)).bbox_y1() + ((uint16_t)cx_delta)));

                g.obj_at((uint16_t)(si)).anim_table(0xFFFF); // clear collision
            }
        }
}

// sub_1406d (seg000 eips 0x406d..0x4198): animation queue processing — dirty
// tile quadrant redraw. Queue at ds:0x8734 (count, entries of 3 words indexed
// via bx=cx*2 into the [bx-0x78CA/C8/C6] staging arrays written by 13fc2).
// Per entry: stage ds:6C/6E, viewport clip mask (dx quadrant bits), mutate
// 6C/6E, then a 2x2 tile quad render per page pass (92F9 then 92FB).
// LOOP SHAPE (divergence #37, #29 class): after the JCXZ zero-gate the body
// is entered by FALL-THROUGH (loc_14078 SUB cx,3 straight into loc_1407b) —
// the first entry runs even when count-3 wrapped negative; the bottom test
// is SUB cx,3 / JNS.
void v2_anim_queue_1406d(GameState& g) {
    v2_cc_v2_hit(CC_1406D);   // M1 wave-2
    uint16_t count = g.counter_8734();                         // 0x406d cx=[8734]
    if (count == 0) return;                                    // 0x4071 JCXZ
    int16_t cx = (int16_t)(count - 3);                         // loc_14078 SUB cx,3
    do {
        uint16_t bx = (uint16_t)cx * 2;                        // loc_1407b MOV/SHL
        do {   // single-pass block: break == orig JMP loc_14191
            uint16_t pos_x = g.word((uint16_t)(bx - 0x78C8));  // 0x4083
            uint16_t pos_y = g.word((uint16_t)(bx - 0x78C6));  // 0x408a
            g.text_col(pos_x);                       // 0x4087
            g.text_row(pos_y);                       // 0x408e
            // Viewport X bounds (0x4097-0x40A1): (pos_x - vp_x + 0x10) JA 0x160 → skip.
            uint16_t ax_x = (uint16_t)(pos_x - g.viewport_x() + 0x10);
            if (ax_x > (uint16_t)(g.eng.view_w + 0x20)) break;   // 0x160 = W + 0x20
            // Quadrant clip mask (orig dx, 0x40A2-0x40D3): 8=UL 4=UR 2=LL 1=LR.
            uint16_t clip = 0;
            if (ax_x < 8)      clip |= 0x0A;                   // 0x40a5 JNC / OR dx,0Ah
            if (ax_x > (uint16_t)(g.eng.view_w + 0x18)) clip |= 0x05;   // 0x40ad JBE / OR dx,5 (0x158 = W + 0x18)
            // Viewport Y bounds (0x40B8-0x40C2): JA 0xD0 → skip.
            uint16_t ax_y = (uint16_t)(pos_y - g.viewport_y() + 0x10);
            if (ax_y > 0xD0) break;
            if (ax_y < 8)      clip |= 0x0C;                   // 0x40c6 JNC / OR dx,0Ch
            if (ax_y > 0xC8)   clip |= 0x03;                   // 0x40ce JBE / OR dx,3
            // Mutate ds:0x6C/0x6E (0x40D6-0x40E0, after the bound checks).
            g.text_col((pos_x >> 2) + 8);
            g.text_row(pos_y >> 2);
            // shadow-VGA: exact orig 2×2 quadrant renders, TWO passes
            // (page 92F9 then 92FB) — seg000 eips 0x40E5..0x418E.
            {
                uint16_t bp_fs = g.word((uint16_t)(bx - 0x78CA)); // 0x407f
                uint16_t stride = g.fs_page_stride();
                uint16_t col6C = g.text_col();
                uint16_t row6E = g.text_row();
                static const uint16_t pg_roles[2] = { DS_PAGE_SHOWN, DS_PAGE_BG };
                for (int pass = 0; pass < 2; pass++) {
                    uint16_t dip = (uint16_t)(row6E + g.word(pg_roles[pass]));
                    dip = g.word((uint16_t)(dip - 0x7608));
                    dip = (uint16_t)(dip + col6C);
                    uint16_t bp2 = (uint16_t)(bp_fs - stride);
                    auto rd_fs = [&](uint16_t off) -> uint16_t {
                        uint16_t mo = (uint16_t)(bp2 + off);
                        return (mo < V2_FS_SHADOW_SIZE - 1)
                             ? ld16u(g.eng.mem.fs + mo) : 0;
                    };
                    // The page lists (v2_render_funcs.h): each quadrant painted is a cell of this
                    // page that is a tile again (the page role value of this pass).
                    const uint16_t pl_page = g.word(pg_roles[pass]);
                    // (the page lists: the quadrant's cell shows this word now, its sprite pixels are gone)
                    auto pl_quad = [&](uint16_t fs_cell) { v2_page_tile_set(pl_page, fs_cell, rd_fs((uint16_t)(fs_cell - bp2))); v2_page_list_erase_cells(pl_page, fs_cell, 1, "1406d"); };
                    if (!(clip & 8)) { v2_vga_tile_1689e(g, rd_fs(0), dip); pl_quad((uint16_t)(bp2 + 0)); }
                    dip = (uint16_t)(dip + 2);
                    if (!(clip & 4)) { v2_vga_tile_1689e(g, rd_fs(2), dip); pl_quad((uint16_t)(bp2 + 2)); }
                    dip = (uint16_t)(dip + 0x2AE);
                    bp2 = (uint16_t)(bp2 + stride);
                    if (!(clip & 2)) { v2_vga_tile_1689e(g, rd_fs(0), dip); pl_quad((uint16_t)(bp2 + 0)); }
                    dip = (uint16_t)(dip + 2);
                    if (!(clip & 1)) { v2_vga_tile_1689e(g, rd_fs(2), dip); pl_quad((uint16_t)(bp2 + 2)); }
                }
            }
        } while (0);
        cx -= 3;                                               // loc_14191 SUB cx,3
    } while (!((uint16_t)cx & 0x8000));                        // 0x4194 JNS loc_1407b
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/objects.inc"
#endif
