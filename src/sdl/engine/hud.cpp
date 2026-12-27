// hud.cpp — the HUD band, the inventory and the pause menu, the choice of the active viking.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "engine/hud.h"
#include "app/lvx.h"
#include "debug/probes.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/input.h"
#include "engine/level.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/sound.h"
#include "engine/text.h"
#include "engine/video.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/words.h"
#include "render.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_lvx.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"
#include "v2_snes_sound.h"   // UX stage 10: the SNES DE sound option (hooks below)

// sub_117d0 (seg000): VGA healthbar draw. VGA-ONLY, no DS writes.
// Verified with seg000 lines 4228+. Draws 32x24 healthbar to VGA planes. Called from sub_120FF.
// All instructions are VGA OUT + MOVSW + REP STOSW to es:0xA000.
static void v2_vga_healthbar_117d0(GameState& g, uint16_t ax, uint16_t bx, uint16_t di_idx) {
    // shadow-VGA exact replica (seg000 eips 0x17D0..0x183C):
    //   si = ds:[(bx + ax*3)*2 − 0x7AB6]   (healthbar pixel data in DS)
    //   di = ds:[di*2 − 0x7AA4]            (HUD VGA byte address)
    //   4 passes: planes 1,2,3 at di; plane 0 at di+1 (INC di before last pass).
    //   Each pass: 0x18 rows × 4×MOVSW (8 bytes), row stride 0x4E+8 = 0x56;
    //   SI runs CONTIGUOUSLY through all passes (24×8 bytes per pass).
    uint16_t bx2 = (uint16_t)((uint16_t)(bx + ax * 3) << 1);
    uint16_t si = g.word((uint16_t)(bx2 - 0x7AB6));
    uint16_t dv = g.word((uint16_t)((uint16_t)(di_idx << 1) - 0x7AA4));
    static const int pass_plane[4] = {1, 2, 3, 0};
    for (int pass = 0; pass < 4; pass++) {
        uint16_t dp = (uint16_t)(pass_plane[pass] == 0 ? dv + 1 : dv);
        for (int r = 0; r < 0x18; r++) {
            for (int i = 0; i < 8; i++)
                v2_vga_glyph_px((uint16_t)(dp + r * 0x56 + i),
                                (uint32_t)pass_plane[pass],
                                g.byte((uint16_t)(si + r * 8 + i)));
        }
        si = (uint16_t)(si + 0x18 * 8);
    }
}

// sub_11aa4 (seg000): VGA portrait draw (32×7). shadow-VGA exact replica
// (seg000 eips 0x1AA4..): si = ds:[si_in − 0x7A7E] + 0x497D; di = ds:[di_in −
// 0x7A84]; passes (plane 3 @di), (0 @di+1), (1 @di+1), (2 @di+1); 7 rows ×
// 4×MOVSW (8 bytes), stride 0x4E+8 = 0x56; SI contiguous (7×8 per pass).
static void v2_vga_portrait_11aa4(GameState& g, uint16_t si_in, uint16_t di_in) {
    uint16_t si = (uint16_t)(g.word((uint16_t)(si_in - 0x7A7E)) + 0x497D);
    uint16_t dv = g.word((uint16_t)(di_in - 0x7A84));
    static const int pp[4] = {3, 0, 1, 2};
    for (int pass = 0; pass < 4; pass++) {
        uint16_t dp = (uint16_t)(pass == 0 ? dv : dv + 1);
        for (int r = 0; r < 7; r++)
            for (int i = 0; i < 8; i++)
                v2_vga_glyph_px((uint16_t)(dp + r * 0x56 + i), (uint32_t)pp[pass],
                                g.byte((uint16_t)(si + r * 8 + i)));
        si = (uint16_t)(si + 7 * 8);
    }
}
// sub_1183d (seg000): VGA inventory item draw (16×16). shadow-VGA exact replica:
// item ax (di_in==0x18 && ax==0 → 0x17); si = 0x507D + ax*256; di = ds:[di_in −
// 0x7A9E]; passes (3 @di), (0 @di+1), (1 @di+1), (2 @di+1); 16 rows × 2×MOVSW
// (4 bytes), stride 0x52+4 = 0x56; SI contiguous (16×4 per pass).
static void v2_vga_hud_item_1183d(GameState& g, uint16_t di_in, uint16_t ax_item) {
    v2_cc_v2_hit(2);   // M1 call-parity CC_1183D
    if (di_in == 0x18 && ax_item == 0) ax_item = 0x17;
    uint16_t si = (uint16_t)(0x507D + (ax_item << 8));
    uint16_t dv = g.word((uint16_t)(di_in - 0x7A9E));
    static const int pp[4] = {3, 0, 1, 2};
    for (int pass = 0; pass < 4; pass++) {
        uint16_t dp = (uint16_t)(pass == 0 ? dv : dv + 1);
        for (int r = 0; r < 16; r++)
            for (int i = 0; i < 4; i++)
                v2_vga_glyph_px((uint16_t)(dp + r * 0x56 + i), (uint32_t)pp[pass],
                                g.byte((uint16_t)(si + r * 4 + i)));
        si = (uint16_t)(si + 16 * 4);
    }
}
// sub_118ad (seg000): VGA selector frame draw. shadow-VGA: the exact 56 hardcoded
// (plane, si_off, di_off, width) writes extracted VERBATIM from the m2c inline
// hooks of display_selector. si = 0x637D fixed; di = ds:[di_in − 0x7A9E].
static void v2_vga_selector_118ad(GameState& g, uint16_t di_in) {
    v2_cc_v2_hit(3);   // M1 call-parity CC_118AD
    static const struct { uint8_t pl; uint16_t so, dofs; uint8_t w; } T[] = {
        // generated from src inlines (56 entries, planes 3/0/1/2 groups of 14)
        #include "v2_selector_table.inc"
    };
    uint16_t dv = g.word((uint16_t)(di_in - 0x7A9E));
    for (const auto& e : T)
        for (int i = 0; i < e.w; i++)
            v2_vga_glyph_px((uint16_t)(dv + e.dofs + i), e.pl,
                            g.byte((uint16_t)(0x637D + e.so + i)));
}

// sub_12e2d: find next alive viking starting at si (in/out). If the current
// one is alive (or si>=6) — return unchanged; else blink ([34E]/[350]=5) and
// probe up to two next slots (wrap 6→0, skipping the [3C2] start); all dead →
// 0xFFFF. Compares against ds:0x3C2 (unmodified inside — equivalent to the
// entry value).
// The compares with 6 are signed (CMP si,6 / JGE at 2E2D, / JL at 2E4B and 2E63): a negative si —
// 0xFFFF is the [3C2] of "nobody left" — is not ">= 6" and goes on to the word at [si+16ED], the
// address wrapped to 16 bits (16EC for 0xFFFF). They stood here as unsigned compares, which
// returned a negative si at once.
static uint16_t v2_viking_death_scan_12e2d(GameState& g, uint16_t si) {
    if ((int16_t)si >= 6) return si;                                                   // 2E2D CMP si,6 / JGE
    if ((int16_t)g.obj_at(si).type() >= 0) return si;                      // 2E32 CMP [si+16ED],0 / JNS
    g.scroll_delta_x(5);
    g.scroll_delta_y(5);
    uint16_t start = g.active_viking();
    si += 2; if ((int16_t)si >= 6) si = 0;                                             // 2E45 ADD si,2; CMP si,6; JL
    if (si != start && (int16_t)g.obj_at(si).type() >= 0) return si;
    si += 2; if ((int16_t)si >= 6) si = 0;                                             // 2E5D ADD si,2; CMP si,6; JL
    if (si != start && (int16_t)g.obj_at(si).type() >= 0) return si;
    return 0xFFFF;
}

// sub_12e16: viking death check — [3C2] = scan result; all dead → game over
// flag ds:0x334 |= 2.
void v2_viking_death_next_12e16(GameState& g) {
    uint16_t si = g.active_viking();
    si = v2_viking_death_scan_12e2d(g, si);
    g.active_viking(si);
    if (si == 0xFFFF) g.frame_flags(g.frame_flags() | (2));
}

// sub_12e84: viking cycling by the input edges INPUT_PREV_VIKING, INPUT_NEXT_VIKING (ds:0x3B8);
// skips the dead, zero [si+0x15AD]; found → clear blink bit on the sprite,
// [3C2]=si, [34E]/[350]=5. sub_12e79 gates it on byte ds:0x25BA.
static void v2_viking_cycle_12e84(GameState& g) {
    uint16_t new_input = g.input_edges();
    int16_t si_v = -1;
    if (new_input & INPUT_PREV_VIKING) {
        si_v = (int16_t)g.active_viking();
        do {
            si_v -= 2; if (si_v < 0) si_v = 4;               // SUB si,2; JNS; MOV si,4
            if ((uint16_t)si_v == g.active_viking()) { si_v = -1; break; }
        } while (g.obj_at((uint16_t)si_v).health() == 0);
    } else if (new_input & INPUT_NEXT_VIKING) {
        si_v = (int16_t)g.active_viking();
        do {
            si_v += 2; if (si_v >= 6) si_v = 0;              // ADD si,2; CMP 6; JL; MOV si,0
            if ((uint16_t)si_v == g.active_viking()) { si_v = -1; break; }
        } while (g.obj_at((uint16_t)si_v).health() == 0);
    }
    if (si_v >= 0) {
        uint16_t di_v = g.obj_at((uint16_t)si_v).sub_slot();
        g.obj_at((uint16_t)(di_v)).spr_flags((uint16_t)(g.obj_at((uint16_t)(di_v)).spr_flags() & (uint16_t)~SPRF_BLINK));
        g.obj_at(di_v).spr_dirty_lob((uint8_t)(2));
        g.active_viking((uint16_t)si_v);
        g.scroll_delta_x(5);
        g.scroll_delta_y(5);
    }
}

// sub_12e79: gate — byte ds:0x25BA != 0 → sub_12e84.
void v2_viking_cycle_12e79(GameState& g) {
    if (g.active_vk_sel_b() != 0) v2_viking_cycle_12e84(g);
}

static void v2_hud_status_120ff(GameState& g);
static void v2_hud_item_sync_12199(GameState& g);
static void v2_portrait_sync_11b0b(GameState& g);

// sub_11f47: viking proximity — [449]=0xFFFF word, [44B]=0xFF byte; for each
// alive viking (portrait != 0): |dx|+|dy| to the active one < 0x40 →
// byte [si>>1 + 0x449] = 0. Uses signed JNS/NEG absolute values.
void v2_viking_proximity_11f47(GameState& g) {
    v2_cc_v2_hit(5);   // M1 call-parity CC_11F47
    g.hud_field_449(0xFFFF);     // word_28929
    g.hud_force_b(0xFF);                          // byte_2892B
    uint16_t di = g.active_viking();
    for (uint16_t si = 0; si < 6; si += 2) {
        if (g.obj_at(si).health() == 0) continue;
        int16_t ax_d = (int16_t)g.obj_at(si).world_x()
                     - (int16_t)g.obj_at(di).world_x();   // sub ax, [di+173Dh]: the address 16 bits wide (di is FFFFh once no viking is left)
        if (ax_d < 0) ax_d = -ax_d;
        int16_t dx_d = (int16_t)g.obj_at(si).world_y()
                     - (int16_t)g.obj_at(di).world_y();   // sub dx, [di+1765h]
        if (dx_d < 0) dx_d = -dx_d;
        uint16_t dist = (uint16_t)ax_d + (uint16_t)dx_d;
        if ((int16_t)dist < 0x40) g.byte((uint16_t)((si >> 1) + 0x449), 0);
    }
}

// loc_1205B: HUD selector sync tail of sub_11792. Per viking: if the live
// selector [414+vk*2] differs from the tracked [41A+vk*2]: redraw the OLD
// slot's item, sync tracking, draw the new selector. The slot index carries
// the per-viking base BEFORE the *2: viking 0 di=[41A]*2 (2064), viking 1
// di=([41C]+4)*2 (2087: add di,4), viking 2 di=([41E]+8)*2 (20B0: add di,8)
// — same base on the 118ad side (2071/2097/20B4). Divergence #48: the
// mirror used the bare value for all three vikings.
static void v2_hud_sel_sync_1205b(GameState& g) {
    for (int vk = 0; vk < 3; vk++) {
        uint16_t cur_off = 0x0414 + vk * 2;
        uint16_t prev_off = DS_HUD_SEL_PREV + vk * 2;
        uint16_t base = (uint16_t)(vk * 4);          // slot base +0/+4/+8
        if (g.word(cur_off) != g.word(prev_off)) {
            uint16_t old_di = (uint16_t)((g.word(prev_off) + base) * 2);
            v2_draw_hud_item(v2_current_ds_val, old_di, g.word((uint16_t)(old_di + (DS_HUD_ITEMS))));
            v2_vga_hud_item_1183d(g, old_di, g.word((uint16_t)(old_di + (DS_HUD_ITEMS))));
            g.hud_sel_prev_at((uint16_t)(vk * 2), g.word(cur_off));
            uint16_t new_di = (uint16_t)((g.word(cur_off) + base) * 2);
            v2_draw_hud_selector(v2_current_ds_val, new_di);
            v2_vga_selector_118ad(g, new_di);
        }
    }
}

// sub_11792: per-frame HUD update — gated on [25CF]&1 and level != 0x2C:
// 120ff (status) → 12199 (item sync) → loc_1205B (selector sync) →
// 11b0b (portraits).
void v2_hud_update_11792(GameState& g) {
    if (!(g.level_flags_b() & LEVELF_HUD) || g.level() == 0x2C) return;
    v2_hud_status_120ff(g);
    v2_hud_item_sync_12199(g);
    v2_hud_sel_sync_1205b(g);
    v2_portrait_sync_11b0b(g);
}

// sub_120d1: redraw the 3 viking selectors AND unconditionally sync the
// prev-selectors 0x41A=0x414, 0x41C=0x416, 0x41E=0x418. The orig does NOT
// save DI — it exits with di = (word_288F8 + 8) * 2, and sub_12199's loop
// continues from that value (genuine DOS bug, replicated bit-exact).
// Returns the clobbered DI.
static uint16_t v2_hud_selectors_120d1(GameState& g) {
    v2_cc_v2_hit(4);   // M1 call-parity CC_120D1
    uint16_t dsv = v2_current_ds_val;
    // viking 1: word_288fa (0x41A) = word_288f4 (0x414)
    uint16_t v1 = g.hud_sel(0);
    g.hud_sel_prev(0, v1);
    v2_draw_hud_selector(dsv, v1 * 2);
    v2_vga_selector_118ad(g, v1 * 2);
    // viking 2: word_288fc (0x41C) = word_288f6 (0x416)
    uint16_t v2v = g.hud_sel(1);
    g.hud_sel_prev(1, v2v);
    v2_draw_hud_selector(dsv, (v2v + 4) * 2);
    v2_vga_selector_118ad(g, (v2v + 4) * 2);
    // viking 3: word_288fe (0x41E) = word_288f8 (0x418)
    uint16_t v3 = g.hud_sel(2);
    g.hud_sel_prev(2, v3);
    v2_draw_hud_selector(dsv, (v3 + 8) * 2);
    v2_vga_selector_118ad(g, (v3 + 8) * 2);
    return (uint16_t)((v3 + 8) * 2);
}

// sub_12199 (seg000 2199h-21B8h): HUD item-slot sync. di = 0; then for every slot: if ds:[di+3E4]
// != ds:[di+3FC]: copy + redraw (1183d) + sub_120d1 — whose DI clobber the
// loop inherits (orig bug; see v2_hud_selectors_120d1); di += 2, and the loop
// goes on while di < 18h as SIGNED words (21B3 cmp di, 18h / 21B6 jl): a
// clobbered di of 8000h or more is "less" and the walk continues from there.
// The body runs before the test (the first slot unconditionally). Legit worst
// case with the DI clobber: every sync rewinds to (v3+8)*2 and re-walks the
// tail — each sync clears its own slot's difference, so the walk ends; the
// original has no count of its own, and neither has this. (A cap of 64
// iterations stood here with an abort, and the test was unsigned.)
static void v2_hud_item_sync_12199(GameState& g) {
    uint16_t di2 = 0;                                                       // 2199 mov di, 0
    do {
        uint16_t item = g.word((uint16_t)(di2 + (DS_HUD_ITEMS)));           // 219C mov ax, [di+3E4h]
        if (item != g.word((uint16_t)(di2 + (DS_HUD_ITEMS_PREV)))) {        // 21A0 cmp ax, [di+3FCh] / 21A4 jz loc_121B0
            g.hud_items_prev_at((uint16_t)(di2), item);                     // 21A6 mov [di+3FCh], ax
            v2_draw_hud_item(v2_current_ds_val, di2, item);
            v2_vga_hud_item_1183d(g, di2, item);                            // 21AA call sub_1183D
            di2 = v2_hud_selectors_120d1(g);   // orig DI-clobber inherited    21AD call sub_120D1
        }
        di2 = (uint16_t)(di2 + 2);                                          // 21B0 add di, 2
    } while ((int16_t)di2 < 0x18);                                          // 21B3 cmp di, 18h / 21B6 jl loc_1219C
}

// sub_120ff: the status of each viking's place in the band — 2 if he is dead ([vk*2+16ED]: no type any more),
// 1 if he is not the active one, 0 if he is; the one before saved to 0x43B..; painted on a change (117d0).
static void v2_hud_status_120ff(GameState& g) {
    for (int vk = 0; vk < 3; vk++) {
        uint16_t prev = g.hud_status(vk);
        g.hud_status_prev(vk, prev);
        const bool dead = (int16_t)g.obj_at((uint16_t)(vk * 2)).type() < 0;
        uint16_t ax = dead ? 2 : (g.active_viking() != (uint16_t)(vk * 2)) ? 1 : 0;
        // UX stage 8 step 2 (co-op): a viking any player controls shows as the active one
        if (g_v2_coop_players > 1 && !dead) ax = (v2_coop_owner(g.eng.coop, (uint16_t)(vk * 2)) >= 0) ? 0 : 1;
        g.hud_status(vk, ax);
        if (ax != prev) {
            v2_draw_hud_healthbar(v2_current_ds_val, ax, vk, vk);
            v2_vga_healthbar_117d0(g, ax, vk, vk);
        }
    }
}

// sub_1201d: full HUD item redraw — copy every [3E4+di] into the [3FC+di]
// mirror and redraw all 12 slots (1183d).
static void v2_hud_items_full_1201d(GameState& g) {
    for (uint16_t di = 0; di < 0x18; di += 2) {
        uint16_t item = g.word((uint16_t)(di + DS_HUD_ITEMS));
        g.hud_items_prev_at((uint16_t)(di), item);
        v2_draw_hud_item(v2_current_ds_val, di, item);
        v2_vga_hud_item_1183d(g, di, item);
    }
}

// sub_1133a: init HUD from spawn table extension.
// Reads viking type + item data for each viking from spawn table.
uint16_t v2_hud_init_1133a(GameState& g, uint16_t di) {
    uint16_t ax = g.word((uint16_t)(di + DS_SPAWN_TABLE));   // 16-bit wrap
    g.pal_anim_en_b((uint8_t)ax); // byte_2AA63
    di += 2;
    for (uint16_t si = 0; ; si++) {
        ax = g.word((uint16_t)(di + DS_SPAWN_TABLE)) & 0xFF;
        if (ax == 0) { di++; break; }
        g.byte((uint16_t)(si + DS_PAL_ANIM_RELOAD), (uint8_t)ax);
        g.byte((uint16_t)(si + DS_PAL_ANIM_TIMER), (uint8_t)ax);
        g.byte((uint16_t)(si + DS_PAL_ANIM_START), g.byte((uint16_t)(di + (DS_SPAWN_TABLE + 1))));
        g.byte((uint16_t)(si + DS_PAL_ANIM_END), g.byte((uint16_t)(di + (DS_SPAWN_TABLE + 2))));
        di += 3;
        // Skip sub-entries until 0xFFFF
        while (g.word((uint16_t)(di + DS_SPAWN_TABLE)) != 0xFFFF) di += 2;
        di += 2;
    }
    return di;
}

// sub_10813 -> loc_107A2: viking blink. Extracted (K4) from the pre_vm inline.
// Orig eip 0x0813 (seg000 1048-1092) + loc_107A2 (1004-1042):
//   TEST byte_2AA9A,0xFF; JZ ret.
//   di=[0x3C2]; CMP di,6; JGE clear            (SIGNED: 0xFFFF=-1 enters bounds)
//   ax=[di+0x173D]-[0x44]+0x0C; JS clear        (sign of the 16-bit wrap result)
//   ax=[0x44]+0x14C-[di+0x173D]; JS clear        (0x14C = W + 0x0C with W = 0x140: the
//                                                 window is a formula of the view width, like
//                                                 every other viewport window — WIDE takes
//                                                 view_w + 0x0C; 2026-09-18: with the 0x14C
//                                                 constant a viking standing in the last W - 320
//                                                 px of a wide level was on screen but past the
//                                                 gate — the camera's limit is map - W — so its
//                                                 input was cleared for good: Baleog on STRT)
//   if ([0x46]!=0): same pair on [di+0x1765] with +0x0C / +0xB0
//   -> loc_107A2. clear: [0x3B6]=0; [0x3B8]=0; ret.
// loc_107A2: prev-viking blink clear on switch ([0x3C4]!=[0x3C2], signed <6,
//   [prev+0x16ED]>=0 -> obj=[prev+0x1A85]: [obj+0x44D]&=0xDFFF, [obj+0x114D]=2;
//   then [0x3C4]=[0x3C2], [0x3C6]=0x15), then counter: TEST [0x3C6]; JZ ret;
//   DEC; TEST &2: set -> DEC again, obj=[act+0x1A85]: |=0x2000, [0x114D]=0x200;
//   clear -> obj: &=0xDFFF, [0x114D]=2.
// Divergence #27 fixed at extraction: `active < 6` was UNSIGNED and the
// [active+0x173D]/[+0x1765] reads lacked the 64K wrap casts (orig 8086
// wraps; precedent: divergence #21 in v2_viewport_init_113d8).
void v2_viking_blink_10813(GameState& g) {
    uint16_t active = g.active_viking(); // word_288A2
    uint16_t prev = g.prev_viking();   // word_288A4

    uint8_t flag_9a = g.active_vk_sel_b(); // byte_2AA9A
    v2_probe_blink_entry(g, flag_9a, active);       // V2_10813_LOG=1: the gate's entry state
    if (flag_9a == 0) return;          // TEST ...,0xFF; JZ locret_1081C

    v2_probe_blink_pre(g, flag_9a, active, prev);   // the first ten passes on level 2Bh

    // loc_1081D: on-screen bounds. SIGNED CMP di,6; JGE loc_10862.
    bool on_screen = false;
    if ((int16_t)active < 6) {
        ObjMem av{g, active};                      // active viking object
        int16_t vx = (int16_t)av.world_x(); // world X (64K wrap)
        int16_t wx = (int16_t)g.viewport_x();                       // word_28524
        if ((int16_t)(vx - wx + 0x0C) >= 0 && (int16_t)(wx + (g.eng.view_w + 0x0C) - vx) >= 0) {   // 0x14C = W + 0x0C
            uint16_t wy = g.viewport_y(); // word_28526
            if (wy == 0) {
                on_screen = true; // CMP,0; JZ loc_1085F
            } else {
                int16_t vy = (int16_t)av.world_y(); // 64K wrap
                if ((int16_t)(vy - (int16_t)wy + 0x0C) >= 0 && (int16_t)((int16_t)wy + 0x0B0 - vy) >= 0)
                    on_screen = true;
            }
        }
    }
    // UX stage 1: the Genesis interlude scenes drive the trio
    // with the SMD's own input recordings, which walk the vikings in from
    // x -68 with the camera pinned; the SMD engine has no off-screen input
    // gate (no 0x14C/0x0C bounds test anywhere in its 68k code — docs2/
    // GENESIS_ROM_INTERNALS.md), so the LVX slots flagged LVX_NOGATE keep
    // their keys off-screen. Every canonical level keeps the orig gate.
    if (!on_screen) {
        const V2LvxEntry* lx = v2_lvx_find(g.level());
        if (lx && (lx->flags & LVX_NOGATE)) on_screen = true;
    }
    // UX stage 8 (co-op, v2_coop.h): the gate assumes the one DOS camera. In
    // co-op every player watches his own viking (the presenter camera of
    // step 2), so no viking is out of its player's view — the keys stay for
    // player 1 here and for players 2..3 in v2_coop_read_inputs.
    if (!on_screen && g_v2_coop_players > 1) on_screen = true;
    if (!on_screen) {
        // loc_10862: viking out of viewport (or slot >= 6) -> clear keys, return
        g.input_keys(0); // word_28896
        g.input_edges(0); // word_28898
        return;
    }

    v2_probe_blink_on_screen(g, flag_9a, active, prev);   // the first five passes with the viking on screen

    // loc_107A2: if active changed, clear previous viking's blink + reset counter
    if (active != prev) {
        if ((int16_t)prev < 6) { // SIGNED compare: CMP ax,6; JGE (0xFFFF=-1 < 6 -> enters)
            int16_t p_anim = (int16_t)g.obj_at(prev).type();
            if (p_anim >= 0) {
                uint16_t p_di = g.obj_at(prev).sub_slot();
                ObjMem psub{g, p_di};        // previous viking's sub-sprite slot
                psub.spr_flags(psub.spr_flags() & (uint16_t)~SPRF_BLINK);
                psub.spr_dirty(2); // word write
            }
        }
        // loc_107c9: update prev + reset counter
        g.prev_viking(active);
        g.blink_counter(0x15); // word_288A6 = 21
    }

    // loc_107d5: blink counter processing
    uint16_t blink = g.blink_counter(); // word_288A6
    if (blink != 0) { // Original: TEST word_288A6, FFFFh; JZ return (no active<6 check)
        blink -= 1; // DEC word_288A6
        g.blink_counter(blink);
        uint16_t di = active;
        if (blink & 2) {
            // Bit 1 set after decrement: extra DEC + hide sprite
            blink -= 1;
            g.blink_counter(blink);
            uint16_t sub_di = g.obj_at(di).sub_slot();
            ObjMem sub{g, sub_di};                          // hidden sub-sprite slot
            v2_probe_blink_hide(g, sub_di);
            sub.spr_flags(sub.spr_flags() | SPRF_BLINK);
            sub.spr_dirty(0x200);
        } else {
            // Bit 1 clear: show sprite
            uint16_t sub_di = g.obj_at(di).sub_slot();
            ObjMem sub{g, sub_di};                          // shown sub-sprite slot
            v2_probe_blink_show(g, sub_di);
            sub.spr_flags(sub.spr_flags() & (uint16_t)~SPRF_BLINK);
            sub.spr_dirty(2);
        }
    }
}

// sub_11B0B: the portraits, one for each viking: painted again when his health or his shield is not the one shown.
// The picture is the health's, four further on for a shielded viking. Extracted from
// 3 inline copies (12034-tail, 115d2-SF3, 11792-mirror) — divergence #26: the
// 11792-mirror copy dropped the render call. Orig eip 0x1B0B (seg000 3515-83),
// per viking k = 0..2:
//   ax = [0x429+2k] (word_28909/0B/0D, the shield)
//   if (ax == [0x42F+2k] && [0x15AD+2k] == [0x423+2k]) skip;   // both unchanged
//   si = [0x15AD+2k] (word_29A8D/8F/91, the health); if ([0x429+2k] != 0) si += 4;
//   di = 2k; v2 render hook (orig m2c inline before CALL sub_11AA4) + sub_11AA4;
//   [0x42F+2k] = [0x429+2k]; [0x423+2k] = [0x15AD+2k].
static void v2_portrait_sync_11b0b(GameState& g) {
    for (int vk = 0; vk < 3; vk++) {
        const uint16_t shield = g.shield(vk);                                  // word_28909/0B/0D
        const uint16_t health = g.obj_at((uint16_t)(vk * 2)).health();         // word_29A8D/8F/91
        if (shield == g.shield_shown(vk) && health == g.health_shown(vk)) continue;   // word_2890F/11/13, word_28903/05/07: JNZ/JZ skip pair
        uint16_t portrait_si = health;                                         // re-read [0x15AD+2k]
        if (shield != 0) portrait_si += 4;                                     // CMP word,0; ADD si,4
        // orig v2 hook + CALL sub_11AA4 (VGA portrait render → the engine's frame.hud_buf)
        v2_draw_hud_portrait(v2_current_ds_val, vk * 2, portrait_si);
        v2_vga_portrait_11aa4(g, portrait_si, vk * 2);
        g.shield_shown(vk, shield);
        g.health_shown(vk, health);
    }
}

// sub_12d2c: invincibility/flash shake-decay timers — exact replica
// (eips 0x2D2C..0x2D6B). Extracted from two identical inline copies
// (POST_FLIP1 + the sub_115d2 pass block).
void v2_flash_timers_12d2c(GameState& g) {
    if (g.shake_gate_x() != 0) {
        g.shake_gate_x((uint16_t)(g.shake_gate_x() - 1));
        if (g.shake_src_x() != 0)
            g.shake_x((uint16_t)(g.shake_x() ^ g.shake_src_x()));
        else
            g.shake_x(0);
    } else {
        g.shake_x(0);
    }
    if (g.shake_gate_y() != 0) {
        g.shake_gate_y((uint16_t)(g.shake_gate_y() - 1));
        if (g.shake_src_y() != 0)
            g.shake_y((uint16_t)(g.shake_y() ^ g.shake_src_y()));
        else
            g.shake_y(0);
    } else {
        g.shake_y(0);
    }
}

// sub_11784: init active viking. word_288A2=0, word_288A4=0. 0 bytes consumed.
void v2_active_viking_init_11784(GameState& g) {
    g.active_viking(0); // word_288A2 (active viking)
    g.prev_viking(0); // word_288A4 (previous viking)
}

// Wave B3c-I: HUD state trackers (extracted 11792-subtree mirrors).

// sub_1200a: no status is shown yet: [435]/[437]/[439] = 0xFFFF.
static void v2_hud_reset_1200a(GameState& g) {
    g.hud_status(0, 0xFFFF);
    g.hud_status(1, 0xFFFF);
    g.hud_status(2, 0xFFFF);
}

// sub_12034: no portrait is shown yet: the health and the shield shown, [423..427]/[42F..433], = 0xFFFF, then JMP
// sub_11B0B, which paints all three.
static void v2_hud_reset_12034(GameState& g) {
    g.health_shown(0, 0xFFFF);
    g.health_shown(1, 0xFFFF);
    g.health_shown(2, 0xFFFF);
    g.shield_shown(0, 0xFFFF);
    g.shield_shown(1, 0xFFFF);
    g.shield_shown(2, 0xFFFF);
    v2_portrait_sync_11b0b(g);
}

// sub_117ad: HUD full reinit — [340]=2; gated on [25CF]&1: 10cd8(ax=1,di=0)
// HUD chunk load, then the reset/redraw chain 1200a → 1201d → 12034 → 120d1.
void v2_hud_full_reinit_117ad(GameState& g) {
    g.hud_disp_mode(2);   // word_28820 — HUD redraw request (NOT 0x334)
    if (!(g.level_flags_b() & LEVELF_HUD)) return;
    v2_load_chunk_10cd8(g, 1, 0);
    v2_hud_reset_1200a(g);
    v2_hud_items_full_1201d(g);
    v2_hud_reset_12034(g);
    (void)v2_hud_selectors_120d1(g);
}

// sub_11b0b portrait state sync — must run per-frame to mirror orig sub_11792 call
// in sub_115d2 (orig eip 0x163B per frame). Without this, ds:0x423/0x425/0x427 stay at
// init value while orig updates them to match ds:0x15AD/0x15AF/0x15B1.
void v2_portrait_sync_11b0b_per_frame(GameState& g) {
    // Same gating as orig sub_11792: only run if HUD active and not on level 0x2C.
    if (!(g.level_flags_b() & LEVELF_HUD) || g.level() == 0x2C) return;
    // Viking 1
    if (g.shield(0) != g.shield_shown(0) ||
        g.obj_at(0).health() != g.health_shown(0)) {
        g.shield_shown(0, g.shield(0));
        g.health_shown(0, g.obj_at(0).health());
    }
    // Viking 2
    if (g.shield(1) != g.shield_shown(1) ||
        g.obj_at(2).health() != g.health_shown(1)) {
        g.shield_shown(1, g.shield(1));
        g.health_shown(1, g.obj_at(2).health());
    }
    // Viking 3
    if (g.shield(2) != g.shield_shown(2) ||
        g.obj_at(4).health() != g.health_shown(2)) {
        g.shield_shown(2, g.shield(2));
        g.health_shown(2, g.obj_at(4).health());
    }
}

// sub_12E2D (seg000 6065-6099): pick the viking to control. Returns the slot
// unchanged when it is not a viking row (>=6) or still alive; a dead slot
// sets the death-scroll deltas (5,5) and walks forward (0→2→4 with wrap) up
// to two steps to the first living slot; 0xFFFF when nobody is left.
// Orig compares against ds:3C2, which still holds the start slot until the
// caller stores the result.
// The compares with 6 are signed (JGE / JL), the slot addresses wrap at 16 bits, and the skipped
// slot is the one ds:3C2 holds — the caller passes [3C2] as si, but the function reads the word
// itself: a caller with another si gets the original's answer, not a compare with its own si.
uint16_t v2_viking_pick_next_12e2d(GameState& g, uint16_t si) {
    if ((int16_t)si >= 6) return si;                                 // 6065-6066 (JGE: signed)
    if ((int16_t)g.obj_at(si).type() >= 0) return si; // 6067-6068
    uint16_t start = g.active_viking();                              // ds:3C2 (6077, 6089)
    g.scroll_delta_x(5);                                             // 6069
    g.scroll_delta_y(5);                                             // 6070
    si += 2; if ((int16_t)si >= 6) si = 0;                           // 6071-6074 (JL: signed)
    if (si != start &&                                               // 6077-6078
        (int16_t)g.obj_at(si).type() >= 0) // 6079-6080
        return si;
    si += 2; if ((int16_t)si >= 6) si = 0;                           // 6083-6086 (JL: signed)
    if (si != start &&                                               // 6089-6090
        (int16_t)g.obj_at(si).type() >= 0) // 6091-6092
        return si;
    return 0xFFFF;                                                   // 6095
}

// sub_12250: probe ONE inventory category di (0..3). Returns true with
// ax_out = free slot offset when usable: di==3 → the special slot 0x18;
// a category whose gate byte [di+0x449] is nonzero is rejected; otherwise
// the four item slots [di*8 + 0x3E4] are scanned for a zero (free) one.
// sub_121f6: take-next — from viking row di: slot = ((di<<1)+[di+414])<<1,
// [443]=slot>>1... precisely: [443]=(di<<1)+[di+414]; scan the category's 4
// slots for a NON-empty one; found → [441]=item, clear-render the current
// slot (1183d di3,0), retarget [di3>>2&~1 +414]=found>>1 &3, [443]=found>>1;
// none → [441]=0.
static void v2_item_take_next_121f6(GameState& g, uint16_t di_in) {
    v2_cc_v2_hit(8);   // M1 call-parity CC_121F6
    uint16_t ax_r = g.word((uint16_t)(di_in + (DS_HUD_SEL)));
    uint16_t di_s = (uint16_t)((di_in << 1) + ax_r);
    g.quit_active(di_s);
    uint16_t di_b = (uint16_t)((di_s << 1) & 0xFFF8);
    bool found = false; uint16_t found_di = 0;
    for (int cx = 0; cx < 4; cx++) {
        if (g.word((uint16_t)(di_b + (DS_HUD_ITEMS))) != 0) { found = true; found_di = di_b; break; }
        di_b += 2;
    }
    if (!found) { g.hud_blink_field(0); return; }
    g.hud_blink_field(g.word((uint16_t)(found_di + (DS_HUD_ITEMS))));
    uint16_t saved = found_di;
    uint16_t di3 = g.hud_draw_di();
    uint16_t ax3 = g.word((uint16_t)(di3 + (DS_HUD_SEL)));
    di3 = (uint16_t)(((di3 << 1) + ax3) << 1);
    v2_draw_hud_item(v2_current_ds_val, di3, 0);
    v2_vga_hud_item_1183d(g, di3, 0);
    uint16_t si_v = (uint16_t)(saved >> 1);
    di3 = (uint16_t)((di3 >> 2) & 0xFFFE);
    g.hud_sel_at((uint16_t)(di3), si_v);
    g.hud_sel_at((uint16_t)(di3), (uint16_t)(g.hud_sel_at((uint16_t)(di3)) & 3));
    g.quit_active(si_v);
}

// sub_11f93: place the carried item. Special slot 0x18: usable-LUT
// [item+0x8592]==0 → SFX 3 + STC (refuse); else SFX 4 + render (0x18,0x17).
// Normal slot: SFX 2, drop into [di+3E4]; if the source category emptied,
// clear-render it and retarget [si+414]. Common tail loc_11FFB:
// take-next via 121f6(di=[421]), [447]=1, CLC. Returns true = CARRY (refused).
static bool v2_item_place_11f93(GameState& g) {
    v2_cc_v2_hit(6);   // M1 call-parity CC_11F93
    uint16_t di = (uint16_t)(g.quit_active() << 1);
    if (di == 0x18) {
        uint16_t item = g.hud_blink_field();
        if (g.byte((uint16_t)(item + 0x8592)) == 0) {
            if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 3);
            return true;                                   // STC
        }
        if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 4);
        v2_draw_hud_item(v2_current_ds_val, 0x18, 0x17);
        v2_vga_hud_item_1183d(g, 0x18, 0x17);
    } else {
        if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 2);
        uint16_t ax = g.hud_blink_field();
        g.hud_items_at((uint16_t)(di), ax);
        uint16_t si = g.quit_active();
        si = (uint16_t)((si & 0xFFFC) >> 1);
        uint16_t di2 = g.word((uint16_t)(si + (DS_HUD_SEL)));
        uint16_t si2 = (uint16_t)(si << 1);
        di2 = (uint16_t)(di2 + si2); si2 >>= 1; di2 <<= 1;
        if (g.word((uint16_t)(di2 + (DS_HUD_ITEMS))) == 0) {
            v2_draw_hud_item(v2_current_ds_val, di2, 0);
            v2_vga_hud_item_1183d(g, di2, 0);
            uint16_t ax2 = g.quit_active() & 3;
            g.hud_sel_at((uint16_t)(si2), ax2);
        }
    }
    v2_item_take_next_121f6(g, g.hud_draw_di());           // loc_11FFB
    g.quit_mode(1);
    return false;                                          // CLC
}

// sub_121b9: pop the selected item from the ACTIVE viking's category:
// di=[3C2]; [421]=di; slot=((di<<1)+[di+414])<<1; empty → return; else
// [441]=item, [slot+3E4]=0, [443]=slot>>1, [447]=0, [445]=9, SFX 2.
static void v2_item_pop_121b9(GameState& g) {
    v2_cc_v2_hit(7);   // M1 call-parity CC_121B9
    uint16_t di = g.active_viking();
    g.hud_draw_di(di);
    uint16_t ax = g.word((uint16_t)(di + (DS_HUD_SEL)));
    di = (uint16_t)(((di << 1) + ax) << 1);
    uint16_t item = g.word((uint16_t)(di + (DS_HUD_ITEMS)));
    if (item == 0) return;
    g.hud_blink_field(item);
    g.hud_items_at((uint16_t)(di), 0);
    di >>= 1;
    g.quit_active(di);
    g.quit_mode(0);
    g.quit_blink(9);
    if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 2);
}

static bool v2_hud_cat_probe_12250(GameState& g, uint16_t di_cat, uint16_t& ax_out) {
    if (di_cat == 3) { ax_out = 0x18; return true; }                  // 4397-4398, 4425-4427
    if (g.byte((uint16_t)(di_cat + 0x449)) != 0) return false;        // 4399-4400 test word ptr [di+449h], 0FFh / jnz → STC
    uint16_t di_i = (uint16_t)(di_cat << 3);                          // 4402
    for (int cx = 0; cx < 4; cx++) {                                  // 4403 mov cx, 4 … 4409 loop
        if (g.hud_items_at(di_i) == 0) { ax_out = di_i; return true; }   // 4406-4407 test [di+3E4h], 0FFFFh / jz → ax = di, CLC
        di_i = (uint16_t)(di_i + 2);                                  // 4408
    }
    return false;                                                     // 4413 STC
}

// Switch-viking tail shared by the prev/next branches of pause mode 1
// (orig 3842-3854 / 3873-3885): commit the new active viking, retarget the
// item cursor to its selected slot, redraw the selectors (sub_120D1),
// restart the blink timer, open nearby gates (sub_11F47), click (SFX 1).
static void v2_pause_switch_viking(GameState& g, uint16_t viking) {
    // UX stage 10: the console's inventory plays 0x83 only when the shown viking
    // changes ($F04A / $F08C: CMP $0475; BEQ skip) — the PC clicks (SFX 1) either way.
    const bool viking_changed = viking != g.active_viking();
    g.active_viking(viking);                    // 3842
    uint16_t sel = g.hud_sel_at(viking);                                 // 3843 mov ax, [di+414h]
    uint16_t slot = (uint16_t)((viking << 1) + sel);                     // 3844-3845
    g.quit_active(slot);                        // 3846
    g.hud_blink_field(g.hud_items_at((uint16_t)(slot << 1)));   // 3847-3849 shl di, 1 / mov ax, [di+3E4h]
    (void)v2_hud_selectors_120d1(g);                                     // 3850 call sub_120D1
    g.quit_blink(0x11);                         // 3851
    v2_viking_proximity_11f47(g);                                   // 3852 call sub_11F47
    if (g.sfx_mute_lob() == 0) {
        if (v2_snes_lane(g)) v2_snes_sys_id_hint = viking_changed ? 0x83 : 0x100;
        fx::play_sfx_no_audit(g, 1);                                // 3853-3854
    }
}

// sub_11CBB (seg000 3719-3989): pause-menu inventory interaction, one frame.
// Returns true (orig STC) = leave the pause menu.
//
// Mode 0 ([28927]==0) — carrying an item, choosing where to drop it:
//   Left/Right cycle the target category (sub_12250 probes usability),
//   Action/Exit place the item via sub_11F93 (Exit also leaves the menu
//   when the item was accepted).
// Mode 1 — browsing: L1/R1 switch the active viking (walk to the next
//   living slot + sub_120D1/sub_11F47 tail), arrows move the slot cursor
//   (unconditional erase of the current slot first), Action picks the slot's
//   item up (sub_121B9 + sub_120D1), Start/Select restart the blink and
//   leave the menu.
bool v2_pause_items_11cbb(GameState& g) {
    bool cbb_exit = false;
    uint16_t new_input = g.input_edges();
    uint16_t mode = g.quit_mode();   // 3719 word_28927
    (void)g.cur_obj(); // 3725 word_28522 (si — unused in body)

    if (mode == 0) {
        // Mode 0: item placement. Verified with seg000 lines 3725-3817.
        if (new_input == 0) return false;                  // 3726-3728 → CLC
        if (new_input & INPUT_LEFT) {
            // Left: find prev category via sub_12250 (seg000 3732-3761)
            // Orig: MOV di, word_28923; SHL di, 1; MOV ax, 0; CALL sub_1183d (clear current)
            v2_draw_hud_item(v2_current_ds_val, g.quit_active() << 1, 0);
            v2_vga_hud_item_1183d(g, g.quit_active() << 1, 0);
            g.quit_blink(0x11);
            uint16_t di_cat = g.quit_active() >> 2;
            // loc_11CFC / loc_11CF7: the walk has no bound — it ends at the first category
            // sub_12250 accepts (di == 3, the trash slot, is always one).
            for (;;) {
                di_cat = (uint16_t)(di_cat - 1);                         // 3750 dec di
                if ((int16_t)di_cat < 0) di_cat = 3;                     // 3751-3752 jns / mov di, 3
                uint16_t ax_r = 0;
                if (v2_hud_cat_probe_12250(g, di_cat, ax_r)) {           // 3746-3747 call sub_12250 / jnb
                    g.quit_active(ax_r >> 1); break;                     // 3757-3758
                }
            }
            // Orig eip 0x1d09: MOV ax, 1; CALL sub_177bb (play SFX 1 — selector move)
            if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 1);
        } else if (new_input & INPUT_RIGHT) {
            // Right: find next category via sub_12250 (seg000 3765-3795)
            // Orig: MOV di, word_28923; SHL di, 1; MOV ax, 0; CALL sub_1183d (clear current)
            v2_draw_hud_item(v2_current_ds_val, g.quit_active() << 1, 0);
            v2_vga_hud_item_1183d(g, g.quit_active() << 1, 0);
            g.quit_blink(0x11);
            uint16_t di_cat = g.quit_active() >> 2;
            // loc_11D39 / loc_11D34: no bound here either — the walk ends at the first
            // category sub_12250 accepts.
            for (;;) {
                di_cat = (uint16_t)(di_cat + 1);                         // 3783 inc di
                if ((int16_t)di_cat >= 4) di_cat = 0;                    // 3784-3786 cmp di, 4 / jl / mov di, 0
                uint16_t ax_r = 0;
                if (v2_hud_cat_probe_12250(g, di_cat, ax_r)) {           // 3779-3780 call sub_12250 / jnb
                    g.quit_active(ax_r >> 1); break;                     // 3791-3792
                }
            }
            // Orig eip 0x1d49: MOV ax, 1; CALL sub_177bb (play SFX 1 — selector move)
            if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 1);
        } else if (new_input & INPUT_ACTION) {
            // Action (orig 3799-3802, eip 0x1D59): CALL sub_11F93 — place the
            // carried item; the mirror includes SFX 2/3/4, the special-slot
            // render and the loc_11FFB take-next tail (mode→1 unless refused).
            (void)v2_item_place_11f93(g);
        } else if (new_input & INPUT_INVENTORY) {
            // Exit (orig 3806-3811, eip 0x1D66): CALL sub_11F93; place accepted
            // (no carry) → STC → leave the pause menu. №49: this path used a
            // TRIMMED inline copy (no SFX 2/3/4, no special-slot render) — the
            // orig calls the SAME full sub_11F93 as the Action path.
            if (!v2_item_place_11f93(g)) cbb_exit = true;
        }
    } else {
        // Mode 1: browsing — viking switch + cursor moves + pickup.
        if (new_input == 0) return false;                  // 3822-3824 → CLC
        // Prev viking (orig 3828-3854): walk backwards 4→2→0 with wrap and
        // stop at the FIRST living slot ([di+15ADh]!=0); if that is the
        // active viking itself (full circle) — no switch. The walk has no
        // bound (loc_11D8A turns until a slot answers): with no living slot
        // it never ends, in the original and here alike (the pause menu
        // opens on a living active viking).
        // №49-fix: the switch tail now mirrors orig exactly — sub_120D1
        // (selector renders, was missing) and NO extra sub_1183d call.
        if (new_input & INPUT_PREV_VIKING) {
            uint16_t viking = g.active_viking();   // 3830
            for (;;) {
                viking = (uint16_t)(viking - 2);                         // 3833 sub di, 2
                if ((int16_t)viking < 0) viking = 4;                     // 3834-3835 jns / mov di, 4
                if (g.obj_at(viking).health() != 0) // 3838-3839 test [di+15ADh], 0FFFFh / jz loc_11D8A
                    break;
            }
            if (viking != g.active_viking())       // 3840-3841
                v2_pause_switch_viking(g, viking);                  // 3842-3854
        }
        // Next viking (orig 3858-3885): same walk forwards 0→2→4 with wrap;
        // the wrap test is SIGNED (cmp di, 6 / jl) — a slot word of 0x8000 and
        // above stays as it is and its [di+15ADh] is read with the 64K wrap.
        if (new_input & INPUT_NEXT_VIKING) {
            uint16_t viking = g.active_viking();   // 3860
            for (;;) {
                viking = (uint16_t)(viking + 2);                         // 3863 add di, 2
                if ((int16_t)viking >= 6) viking = 0;                    // 3864-3866 cmp di, 6 / jl / mov di, 0
                if (g.obj_at(viking).health() != 0) // 3869-3870 test [di+15ADh], 0FFFFh / jz loc_11DD7
                    break;
            }
            if (viking != g.active_viking())       // 3871-3872
                v2_pause_switch_viking(g, viking);                  // 3873-3885
        }
        // Mode 1 arrow handlers (Left/Right/Up/Down), orig 3889-3969: each
        // pressed arrow FIRST erases the current slot unconditionally
        // (sub_1183d at word_28923<<1 / word_28921 — e.g. 3891-3894), THEN
        // moves the cursor only when the corresponding SEL bit allows it.
        // №49-fix: the erase used to sit inside the move-condition.
        auto erase_old_slot = [&]() {
            uint16_t old_di = g.quit_active() << 1;
            uint16_t old_ax = g.hud_blink_field();
            v2_draw_hud_item(v2_current_ds_val, old_di, old_ax);
            v2_vga_hud_item_1183d(g, old_di, old_ax);
        };
        // Retarget the blink item to the (possibly moved) cursor slot and
        // restart the blink timer — shared tail of all four arrows
        // (e.g. 3900-3906 for Left).
        auto arrow_commit = [&]() {
            uint16_t bx = g.quit_active() << 1;
            g.hud_blink_field(g.hud_items_at(bx));   // mov ax, [bx+3E4h]
            g.quit_blink(0x11);
            if (g.sfx_mute_lob() == 0) fx::play_sfx_no_audit(g, 1);
        };
        if (new_input & INPUT_LEFT) {                                     // Left, 3889-3906
            erase_old_slot();                                        // 3891-3894
            uint16_t viking = g.active_viking();
            if (g.hud_sel_at(viking) & 1) {                          // 3896-3897 test word ptr [di+414h], 1
                g.hud_sel_at((uint16_t)(viking), (uint16_t)(g.hud_sel_at((uint16_t)(viking)) & 0xFFFE)); // 3898
                g.quit_active((uint16_t)(g.quit_active() & 0xFFFE));     // 3899
                arrow_commit();                                      // 3900-3906
            }
        }
        if (new_input & INPUT_RIGHT) {                                     // Right, 3910-3927
            erase_old_slot();                                        // 3912-3915
            uint16_t viking = g.active_viking();
            if (!(g.hud_sel_at(viking) & 1)) {                       // 3917-3918
                g.hud_sel_at((uint16_t)(viking), (uint16_t)(g.hud_sel_at((uint16_t)(viking)) | 1));   // 3919
                g.quit_active((uint16_t)(g.quit_active() | 1));          // 3920
                arrow_commit();                                      // 3921-3927
            }
        }
        if (new_input & INPUT_UP) {                                     // Up, 3931-3948
            erase_old_slot();                                        // 3933-3936
            uint16_t viking = g.active_viking();
            if (g.hud_sel_at(viking) & 2) {                          // 3938-3939 test word ptr [di+414h], 2
                g.hud_sel_at((uint16_t)(viking), (uint16_t)(g.hud_sel_at((uint16_t)(viking)) & 0xFFFD)); // 3940
                g.quit_active((uint16_t)(g.quit_active() & 0xFFFD));     // 3941
                arrow_commit();                                      // 3942-3948
            }
        }
        if (new_input & INPUT_DOWN) {                                     // Down, 3952-3969
            erase_old_slot();                                        // 3954-3957
            uint16_t viking = g.active_viking();
            if (!(g.hud_sel_at(viking) & 2)) {                       // 3959-3960
                g.hud_sel_at((uint16_t)(viking), (uint16_t)(g.hud_sel_at((uint16_t)(viking)) | 2));   // 3961
                g.quit_active((uint16_t)(g.quit_active() | 2));          // 3962
                arrow_commit();                                      // 3963-3969
            }
        }
        if (new_input & INPUT_ACTION) {
            // Pick up (orig 3973-3976): CALL sub_121B9 (pop the selected
            // item → carry mode 0) then CALL sub_120D1 (selector commit,
            // UNCONDITIONAL — even when the slot was empty). Without the
            // selector redraw, mode 0 blink after pickup overdraws the
            // selector frame and loc_1205B doesn't redraw (prev==cur now).
            v2_item_pop_121b9(g);                                    // 3975
            (void)v2_hud_selectors_120d1(g);                         // 3976
        }
        if (new_input & (INPUT_INVENTORY | INPUT_ESC)) {                          // 3979-3983
            g.quit_blink(0x11);   // 3981
            cbb_exit = true;                               // 3982 STC
        }
    }
    return cbb_exit;
}


// sub_11c52 mirror: pause selector blink animation. Orig (eip 0x1c52..0x1c8e):
//   if word_28927 == 1 → JZ loc_11c8f (alternate path)
//   else: DEC word_28925; if (word_28925 & 0x0F) ret;
//        if (word_28925 & 0x10) call sub_1183d(di=word_28923<<1, ax=word_28921);
//        else call sub_1183d(di=word_28923<<1, ax=0); // hide selector
//   loc_11c8f: DEC word_28925; if (word_28925 & 0x0F) ret;
//             same dispatch but +0x16 (different sprite range).
//   sub_1183d → v2_draw_hud_item (HUD slot render). sub_118ad → v2_draw_hud_selector.
void v2_selector_blink_11c52(GameState& g) {
    uint16_t mode = g.quit_mode();    // word_28927
    if (mode != 1) {
        // Mode 0: regular item slot blink (sub_11c52 main path)
        uint16_t cnt = g.quit_blink() - 1;  // DEC word_28925
        g.quit_blink(cnt);
        if ((cnt & 0x0F) == 0) {
            uint16_t di = g.quit_active() << 1;
            uint16_t ax = (cnt & 0x10) ? g.hud_blink_field() : 0;
            v2_draw_hud_item(v2_current_ds_val, di, ax);  // sub_1183d mirror
            v2_vga_hud_item_1183d(g, di, ax);
            // Orig 3675/3684: CALL sub_120D1 after sub_1183d in BOTH blink
            // branches (SET/CLEAR) — the 16x16 item draw overdraws the
            // selector frames, 120D1 repaints all three (deduped: was the
            // THIRD inline copy of the selector-commit body).
            (void)v2_hud_selectors_120d1(g);
        }
    } else {
        // Mode 1: alternate blink path (loc_11c8f) — selector mode
        uint16_t cnt = g.quit_blink() - 1;
        g.quit_blink(cnt);
        if ((cnt & 0x0F) == 0) {
            uint16_t di = g.quit_active() << 1;
            if (cnt & 0x10) {
                // loc_11cb1: HUD selector render via sub_118ad
                v2_draw_hud_selector(v2_current_ds_val, di);
                v2_vga_selector_118ad(g, di);
            } else {
                // loc_11ca3: HUD item render via sub_1183d (ax=word_28921)
                v2_draw_hud_item(v2_current_ds_val, di, g.hud_blink_field());
                v2_vga_hud_item_1183d(g, di, g.hud_blink_field());
            }
        }
    }
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/hud.inc"
#endif
