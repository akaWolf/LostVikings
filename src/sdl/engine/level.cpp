// level.cpp — loading a level: the head, the templates, the sprite and animation banks, the first render.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#ifndef _WIN32
#include <unistd.h>    // _exit, close, syscall — some libcs pull these in transitively, Ubuntu's does not.
#endif
#include "engine/level.h"
#include "app/log.h"
#include "app/lvx.h"
#include "app/parallax.h"
#include "debug/probes.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/host.h"
#include "engine/hud.h"
#include "engine/input.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/objects.h"
#include "engine/palette.h"
#include "engine/resources.h"
#include "engine/sound.h"
#include "engine/text.h"
#include "engine/video.h"
#include "engine/vm_collision.h"
#include "engine/vm_core.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/watch.h"
#include "render.h"
#include "presenter.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_lvx.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"
#include "v2_snes_sound.h"   // UX stage 10: the SNES DE sound option (hooks below)
#include "v2_ui.h"
#include "engine/words.h"

// (UX stage 9: whether the console-finale variant head is loaded — v2_load_template sets it, op 13/D9 then keeps
// palette row 192 for the crowd like the SNES does — is the engine's console_variant, engine/engine.h.)

// v2_load_chunk_10cd8: exact copy of orig sub_10cd8 (read_and_display_raw_chunk).
// Orig flow:
//   1. the chunk's table entry is read into ds:0x2BB4, its plane size — 2 bytes — into ds:0x2BBC
//   2. chunk_addr = ds:0x2E77 (chunk segment)
//   3. cx = plane_size << 2 bytes are read to chunk_addr:0 (a count of 16 bits)
//   4. if (display_offset == 0) v2_draw_hud_background(ds, chunk_addr, plane_size)
//      else                     v2_draw_viewport_chunk(chunk_addr, plane_size)
//   5. VGA OUTs + REP MOVSB, plane_size bytes for each of the four planes (commented in v2)
// Args: ax = chunk_id, di = display_offset (VGA dest)
void v2_load_chunk_10cd8(GameState& g, uint16_t ax, uint16_t di) {
    // orig (ax = FFFAh): early RETN before any read — no DS writes. The reader stores the 8-byte chunk-table
    // entry into ds:0x2BB4 and the plane size into ds:0x2BBC, as the original's reads do (№46).
    if (!v2_read_raw_chunk(g, ax)) return;    // (orig error paths → sub_10dba DOS-abort, class E)
    uint16_t chunk_seg = g.seg_chunk();       // 0D2D mov ds, [2E77h]
    uint16_t plane_size = g.decomp_size();    // 0D26 mov ax, [2BBCh] / mov cs:word_10980, ax
    if (plane_size == 0) return;              // rep movsb with cx = 0: nothing is copied
    v2_probe_chunk_blit(g, ax, di, plane_size, chunk_seg);   // V2_FLIP_DUMP: every raw picture chunk the game shows
    if (di == 0) {
        v2_draw_hud_background(v2_current_ds_val, chunk_seg, plane_size);
    } else {
        v2_draw_viewport_chunk(chunk_seg, plane_size);
    }
    // shadow-VGA: replay the orig 4-plane VGA copy (read_and_display_raw_chunk,
    // seg000 eips 0xD44..0xD8A: OUT plane select + REP MOVSB — A000:[di] ← ds:[si], plane_size bytes: di starts
    // over for each plane (push di / pop di), si runs on from 0 through the four of them, both 16 bits wide).
    {
        g.eng.video.bg_writer = true;   // the background VGA (v2_render_funcs.h): a picture chunk is background too
        V2FarCursor src(chunk_seg, 0, false, g);   // 0D51 mov si, 0
        for (uint32_t p = 0; p < 4; p++)
            for (uint32_t i = 0; i < plane_size; i++)
                v2_vga_glyph_px((uint16_t)(di + i), p, src.get());
        g.eng.video.bg_writer = false;
    }
}

// ============================================================================
// V2 Level Init — exact replica of sub_11080 + all sub-functions
// ============================================================================

// sub_1450b (seg000): save game state.
// Original: seg000 lines 9467-9482 (eip 0x450B..0x452F).
// DS writes: ds:0x342 = al<<1, ds:0x343 = si<<1 (byte), ds:0x344 = di<<1 (byte),
//            ds:0x7EFD |= 1, ds:0x7EFE = 4, ds:0x7F00 = 0x8202.
// Then JMP sub_10E99 (palette correction).
void v2_save_game_1450b(GameState& g, uint8_t al, uint16_t si, uint16_t di) {
    v2_cc_v2_hit(CC_1450B);   // M1 wave-2
    g.pal_shade_r_b((uint8_t)(al << 1));                                // SHL al, 1; MOV ds:342h, al
    g.pal_shade_g_b((uint8_t)((uint8_t)si << 1));                       // SHL al, 1; MOV ds:343h, al
    g.pal_shade_b_b((uint8_t)((uint8_t)di << 1));                       // SHL al, 1; MOV ds:344h, al
    g.pal_flags_b(g.pal_flags_b() | (1));                                                 // OR byte ptr ds:7EFDh, 1
    v2_probe_ladder_req4(2);
    g.pal_req(4);                                   // MOV word ptr ds:7EFEh, 4
    g.pal_src_ptr(DS_PAL_OUT);                      // MOV word ptr ds:7F00h, 8202h
    // JMP sub_10E99: palette correction — writes 768 bytes to ds:0x8202
    v2_pal_correct_10e99(g);
}

// sub_111a1: clear sprite table — 0xE00 words at ds:0x44D
static void v2_clear_sprite_table_111a1(GameState& g) {
    g.fill(OBJ_SPRITE_FLAGS, 0xE00 * 2, 0);   // 11A5..11AE mov di, 44Dh / mov cx, 0E00h / mov ax, 0 / rep stosw
}

// sub_11192: clear bit flags — 16 bytes at ds:0x356
static void v2_clear_bit_flags_11192(GameState& g) {
    for (int i = 0; i < 0x10; i++) g.byte((uint16_t)(0x356 + i), 0);   // 1195 mov byte ptr [si+356h], 0, si = 0..0Fh
}

// sub_111df: clear viking state bytes
static void v2_clear_viking_state_111df(GameState& g) {
    g.pal_shade_r_b(0); // byte_28822
    g.pal_shade_g_b(0); // byte_28823
    g.pal_shade_b_b(0); // byte_28824
    g.pal_shade_r2_b(0); // byte_28825
    g.pal_shade_g2_b(0); // byte_28826
    g.pal_shade_b2_b(0); // byte_28827
    g.scratch_348(0); // word_28828
}

// sub_137f1: init velocity tables — clear all object velocity fields
// sub_137f1: clear object table slots — exact replica.
// si=0..0x26 (20 objects, fixed range 0x28): [si+0x1355]=0 (code_seg free),
// [si+0x1A0D]=0xFFFF (anim frame ptr none)
static void v2_clear_obj_slots_137f1(GameState& g) {
    for (uint16_t si = 0; si != 0x28; si += 2) {
        g.obj_at((uint16_t)(si)).code_seg(0);      // code_seg = 0 (inactive)
        g.obj_at((uint16_t)(si)).anim_pc(0xFFFF);  // anim frame ptr = none
    }
}

// sub_12fb3: clear the FIRST 0x80 sprite-flag slots (ds:0x44D..0x54D)
static void v2_clear_sprite_res_12fb3(GameState& g) {
    for (uint16_t si = 0; si < 0x100; si += 2) {
        g.obj_at((uint16_t)(si)).spr_flags(0); // clear sprite flags
    }
}

// sub_11439: init word_3287C rendering flag
// sub_11439: init render flag + first page flip.
// if !(byte_2AAAF & 0x42): call sub_16ded (VGA tile row rendering)
// then jmp sub_16775 (page flip — tail call)
static void v2_render_flag_init_11439(GameState& g) {
    if (!(g.level_flags_b() & 0x42)) {
        v2_vga_band_16ded(g);                // CALL sub_16DED (extracted, unit 136)
    }
    // jmp sub_16775: page flip (tail call)
    v2_page_flip_16775(g);
}

// sub_1167a: sprite resource loading from level data.
// Reads chunk IDs from spawn table, decompresses into sprite segment, fills resource table.
static uint16_t v2_load_sprites_1167a(GameState& g, uint16_t di) {
    // Init sprite shadow base from current sprite segment.
    uint16_t spr_seg = g.seg_sprite();
    v2_probe_sprite_seg(spr_seg);           // a line when the sprite segment changes
    if (spr_seg) {
        g.eng.mem.sprite_base = (uint32_t)spr_seg << 4;
        g.eng.mem.sprite_active = true;
    }
    uint16_t si = 0;
    uint16_t bx = 0; // offset within sprite segment
    g.eng.mem.sprite_loaded_end = 0;   // this level's banks: where they end in the segment (engine/memory.h)
    while (true) {
        uint16_t chunk_id = g.word((uint16_t)(di + DS_SPAWN_TABLE));
        if (chunk_id == 0xFFFF) { di += 2; break; }
        // Store chunk_id in resource table
        g.sprite_res_id_at((uint16_t)(si), chunk_id);
        // Store sprite base (bx + 1) in resource table
        g.sprite_res_base_at((uint16_t)(si), (uint16_t)(bx + 1));
        // Decompress chunk into the sprite segment at offset bx.
        // Original: es = word_2B353 (ds:0x2E73 = sprite segment), di = bx (168E mov di, bx / 1698 mov es, [2E73h] /
        // 169C call sub_10982); behind the call bx = di (169F). The reader raises g.eng.mem.sprite_loaded_end for the
        // bank before it stores it (engine/memory.h).
        uint32_t dest_sz = v2_read_chunk(g, chunk_id, g.seg_sprite(), bx);
        v2_probe_sprite_bank(chunk_id, bx, dest_sz);   // V2_SPRITE_TRACE=<file>: the bank layout record
        v2_probe_sprite_init(chunk_id, bx, dest_sz);
        bx += (uint16_t)dest_sz;
        di += 6;
        si += 2;
    }
    return di;
}

// sub_116ae: animation bytecode loading from level data.
// Decompresses animation chunks into CHUNK BUFFER (ds:0x2E77), NOT animation data (ds:0x2E67).
// dword_2B359 (ds:0x2E79:0x2E7B) tracks write position as far pointer within chunk buffer.
// Stores chunk table at ds:0x124D, buffer addresses at ds:0x126D/0x128D.
static uint16_t v2_load_anims_116ae(GameState& g, uint16_t di) {
    uint16_t si = 0;
    while (true) {
        uint16_t chunk_id = g.word((uint16_t)(di + DS_SPAWN_TABLE));
        if (chunk_id == 0xFFFF) break;
        g.anim_chunk_ids_at((uint16_t)(si), chunk_id);
        // les di, dword_2B359: load es:di from animation buffer pointer
        uint16_t buf_di = g.anim_ptr_lo();  // offset
        uint16_t buf_es = g.anim_ptr_hi();  // segment
        g.anim_chunk_off_at((uint16_t)(si), buf_di);       // store buffer offset
        g.anim_chunk_seg_at((uint16_t)(si), buf_es);       // store buffer segment
        // Decompress to that far pointer (16CB call sub_10982) — wherever it points: inside the chunk buffer
        // as the loads of a level leave it, or behind it
        uint32_t sz = v2_read_chunk(g, chunk_id, buf_es, buf_di);
        // sub_10E85: normalize es:di past decompressed data
        // es = es + (di >> 4) + 1, di = 0
        uint16_t di_after = (uint16_t)(buf_di + (uint16_t)sz);
        uint16_t new_es = v2_para_advance_10e85(buf_es, di_after);
        g.anim_ptr_hi(new_es);  // segment
        g.anim_ptr_lo(0);       // offset = 0
        di += 5;
        si += 2;
    }
    return di; // orig RETNs with di pointing AT 0xFFFF sentinel (no advance)
}

// sub_11397: init collision type lookup from level table.
// Does NOT use di passthrough — reads from word_2AAAB (ds:0x25CB).
static void v2_collision_lut_init_11397(GameState& g) {
    uint16_t di_val = g.level_load_aux(); // word_2AAAB
    g.pan_x(g.word((uint16_t)(di_val - 0x7AC2)) & 0xFF); // word_28886
    g.pan_y(g.word((uint16_t)(di_val - 0x7ABC)) & 0xFF); // word_28888
}

// sub_11446 (seg000 2713-2830): spawn the level's starting objects by game
// mode byte_2AA9A:
//   0        — normal gameplay: spawn the single stored object, scan-start=2;
//   2 / 4 / 5 — scripted trios: sub_11569 with position-table 0x8508 / 0x851A
//              / 0x852C;
//   0x10 / * — three vikings spread around the spawn point: X ±0x20/±0x40 by
//              anim hflip bit6, Y offsets 0xFFF0/0xFFF8 (mode 0x10) or 0/0
//              (default; orig PUSHes both then POPs — LIFO: second push is
//              popped for the SECOND viking).
// All non-0 modes share the loc_1154A tail: portrait/sound state → viking
// rows, scan-start=6, prev-viking=0xFFFF.
static void v2_game_mode_init_11446(GameState& g) {
    g.obj_scan_start(0);                 // 2713 word_2881C = 0
    uint16_t mode = g.active_vk_sel_b() & 0xFF;              // 2714-2715 byte_2AA9A
    v2_probe_vik_mode_init(g, mode);                         // V2_VIK_DBG=1
    if (mode == 0) {
        // loc_1146A (2729-2741): normal gameplay — single spawn, early RETN.
        g.spawn_pool_sel(g.spawn_pool0());
        g.text_col(g.spawn_x());
        g.text_row(g.spawn_y());
        g.cur_obj(0xFFFF);
        v2_spawn_object_13809(g, g.spawn_code(), 0xFFFF, g.spawn_anim());
        g.obj_scan_start(2);             // 2740
        return;                                              // 2741 RETN
    }
    if (mode == 2 || mode == 4 || mode == 5) {
        // loc_11496/1149F/114A8 (2745-2759): table-driven viking trio.
        uint16_t table = (mode == 2) ? 0x8508 : (mode == 4) ? 0x851A : 0x852C;
        v2_spawn_vikings_11569(g, table);
    } else {
        // loc_114B1/114B9 → loc_114BD (2763-2830): three vikings around the
        // spawn point. Y offsets are PUSHed 0xFFF8,0xFFF0 for mode 0x10
        // (LIFO: first POP = 0xFFF0 → second viking) or 0,0 otherwise.
        uint16_t y_off_2, y_off_3;
        if (mode == 0x10) { y_off_3 = 0xFFF8; y_off_2 = 0xFFF0; }
        else              { y_off_3 = 0;      y_off_2 = 0;      }
        // First viking (code_seg = 1) at the base position (2773-2783).
        g.spawn_pool_sel(g.spawn_pool0());
        g.text_col(g.spawn_x());
        g.text_row(g.spawn_y());
        g.cur_obj(0xFFFF);
        v2_spawn_object_13809(g, 1, 0xFFFF, g.spawn_anim());
        // Second viking (code_seg = 0): X ±0x20 by anim bit6, Y + y_off_2
        // (2784-2804).
        uint16_t base_x = g.spawn_x();
        if (g.spawn_anim() & 0x40)
            g.text_col(base_x + 0x20);
        else
            g.text_col(base_x - 0x20);
        g.text_row(y_off_2 + g.spawn_y());
        g.cur_obj(0xFFFF);
        v2_spawn_object_13809(g, 0, 0xFFFF, g.spawn_anim());
        // Third viking (code_seg = 2): X ±0x40, Y + y_off_3 (2805-2830,
        // orig tail-jumps into sub_13809).
        if (g.spawn_anim() & 0x40)
            g.text_col(base_x + 0x40);
        else
            g.text_col(base_x - 0x40);
        g.text_row(y_off_3 + g.spawn_y());
        g.cur_obj(0xFFFF);
        v2_spawn_object_13809(g, 2, 0xFFFF, g.spawn_anim());
    }
    // loc_1154A: portrait/sound state → viking rows, mode 6.
    // (VIK_PORTRAIT aliases the OBJ_RES_HANDLE column of viking row 0 —
    // write through ObjMem so the stage-4 evac mirror stays in sync; the
    // raw-pointer store here tripped the STRICT gate the first time a
    // scene ran the sel=6 head path, hw-watchpoint-proven.)
    g.obj_at(0).res_handle(g.portrait_prev(0)); // word_29A8D = word_28903 (dst = viking-row object column)
    g.vk_portrait_snd_2(g.portrait_snd_2()); // word_29A8F = word_28905
    g.vk_portrait_snd_3(g.portrait_snd_3()); // word_29A91 = word_28907
    g.obj_scan_start(6);    // word_2881C
    g.prev_viking(0xFFFF); // word_288A4
}

// sub_112ae: init vikings from level spawn table extension.
// Entry format: chunk_id (word) + type (byte, read as word & 0xFF) = 3 bytes per entry.
// Decompresses chunk into DS at type*3 + 0x7F02.
static uint16_t v2_load_viking_cfg_112ae(GameState& g, uint16_t di_start) {
    uint16_t di = di_start;
    while (true) {
        uint16_t chunk_id = g.word((uint16_t)(di + DS_SPAWN_TABLE));   // 16-bit wrap
        if (chunk_id == 0xFFFF) break;
        uint16_t type_val = g.word((uint16_t)((uint16_t)(di + 2) + DS_SPAWN_TABLE)) & 0xFF;
        uint16_t dest_off = type_val * 3 + DS_PAL_SRC;
        v2_read_chunk_ds(g, chunk_id, dest_off);   // the header words 2BB4/2BBC go into the same DS (class #22)
        di += 3;
    }
    // loc_112da: palette clearing + state copy (falls through from loop end)
    // Clear 15 palette dwords at step 0x30 starting at ds:0x7F32, mask 0xFF000000
    // (12DA mov eax, 0FF000000h; 12E0.. and dword_30412, eax and fourteen more: of each dword the low word is
    // cleared and the high word keeps its high byte)
    for (int i = 0; i < 15; i++) {
        const uint16_t addr = (uint16_t)(0x7F32 + i * 0x30);
        g.word(addr, 0);
        g.word((uint16_t)(addr + 2), (uint16_t)(g.word((uint16_t)(addr + 2)) & 0xFF00));
    }
    // Copy word_303EB → word_2AA88, byte_303ED → byte_2AA8A
    // intentional RAW word read: the orig grabs the DAC R+G byte pair as
    // one word ([7F0B] word view); the fields are byte-typed (dac_r/dac_g),
    // so a view call would hide the pairing. (phase-9 reviewed, kept raw)
    g.dac_r_save_w(g.word(DS_DAC_R));
    g.dac_b_save_b(g.pal_src_bytes()[DS_DAC_B - DS_PAL_SRC]);
    // jmp sub_10e99: palette color correction (copies 7F02 → 8202 with shading)
    v2_pal_correct_10e99(g);
    return di + 2;
}

// sub_116e3: init level descriptor. Sets transition mode based on level number.
// sub_12ce4: viking health init. Exact replica.
void v2_viking_health_init_12ce4(GameState& g) {
    v2_cc_v2_hit(CC_12CE4);   // M1 wave-2
    v2_probe_health_init(g);                      // the first eight calls
    g.hud_sel(0, 0);
    g.hud_sel(1, 0);
    g.hud_sel(2, 0);
    for (uint16_t si = 0; si < 0x18; si += 2)
        g.hud_items_at((uint16_t)(si), 0);
    g.portrait_prev(0, 6);
    g.portrait_snd_2(6);
    g.portrait_snd_3(6);
    g.portrait_snd(0, 0);
    g.hud_scratch_42b(0);
    g.hud_scratch_42d(0);
}

// sub_116E3 (seg000 3005-3075): level-descriptor init at level (re)start.
// Resets the RNG timer and the 3CE/3D0 scratch pair, then routes by state:
//   password levels 0x2D-0x2F or mode 1     → transition path;
//   mode 0x8002                             → sub_12CE4 (health init) only;
//   mode 0x8001                             → clear the 0x800-word object
//                                             queue at ds:2191;
//   any other mode                          → mode:=0.
// Transition path (loc_11733): flag 398:=1, mode:=0x8000, pick the text
// chunk (0x2B → 0x1BB; 0x2C-0x2F → 0x1BC; else the [si+2B66]/[si+2B74]
// transition tables also retarget the level), load it at ds:2193 and
// tail-jump into sub_12CE4.

static void v2_level_desc_init_116e3(GameState& g) {
    g.rng_timer(0x1E);    // 3005 word_28832
    g.scratch_3ce(0);     // 3006 word_288AE
    g.scratch_3d0(0);     // 3007 word_288B0
    uint16_t level = g.level_load();              // 3008 word_2AAA9
    bool transition = (level == 0x2D || level == 0x2E || level == 0x2F); // 3009-3014
    if (!transition) {
        uint16_t ac = g.game_mode_ac();           // 3015 word_288AC
        // UX stage 1 (interludes): an LVX demo scene that just ENDED
        // (D8's 0F, or its own timer) still carries the attract mode word
        // 0x8000 here; the canonical branch below would then chain it like
        // the attract demo (mode stays 0x8000, the next level's "demo
        // chunk" is picked from the transition tables — a world level has
        // none, the queue turns to garbage: level 4 auto-advanced to 5,
        // level 33 tripped a ch6/7 FATAL from stray "held" input — seen
        // live). A finished world-entry scene hands over to NORMAL play:
        // mode 0, then the else-branch decides for the incoming level
        // (which re-arms only if IT is another LVX demo slot). ds:25AD is
        // still the scene here (the reload updates it later); canonical
        // slots have no demo_cid and never take this line.
        if (ac == GAME_MODE_DEMO && v2_lvx_demo_cid(g.level())) {
            g.game_mode_ac(0);
            ac = 0;
        }
        if (ac == 1) {                                             // 3016-3017
            transition = true;
        } else if (ac == GAME_MODE_REPLAY) {
            // 3018-3019 → loc_11780: jmp sub_12CE4 (tail call).
            v2_viking_health_init_12ce4(g);
            return;
        } else if (ac == GAME_MODE_RECORD) {
            // loc_11720 (3027-3034): clear 0x800 words at ds:2191.
            for (uint16_t di = 0; di < 0x800; di += 2)
                g.obj_queue_head_at((uint16_t)(di), 0);
            return;
        } else {
            // Demo interludes: an LVX slot carrying a demo stream arms
            // the CANONICAL transition machinery with its own chunk — the
            // exact attract-demo path below (398=1, ac=0x8000, queue head 2,
            // RLE stream at ds:2193, 12ce4 tail), only the chunk id differs.
            // Canonical slots never reach here with a demo_cid (count 0).
            uint16_t dc = v2_lvx_demo_cid(level);
            if (dc) {
                g.coll_state_398(1);
                g.game_mode_ac(GAME_MODE_DEMO);
                g.obj_queue_head(2);
                v2_read_chunk_ds(g, dc, 0x2193);
                v2_viking_health_init_12ce4(g);
                return;
            }
            g.game_mode_ac(0);                 // 3022-3023
            return;
        }
    }
    // loc_11733 (3039-3075): transition state + text chunk load.
    g.coll_state_398(1);                               // 3039 word_28878
    g.game_mode_ac(GAME_MODE_DEMO);                    // 3040
    level = g.level_load();                       // 3041 reload
    uint16_t chunk;
    if (level == 0x2B) {                                           // 3042-3043
        chunk = 0x1BB;                                             // 3060
    } else if (level >= 0x2C && level <= 0x2F) {                   // 3044-3051
        chunk = 0x1BC;                                             // 3066
    } else {
        // Transition tables (3052-3055): also retargets the level.
        uint16_t si = g.hud_sel_si();             // word_288B4
        g.level_load(g.word((uint16_t)(si + DS_TRANSITION_LEVEL_TBL)));  // 16-bit wrap
        chunk = g.word((uint16_t)(si + DS_TRANSITION_CHUNK_TBL));                            // 16-bit wrap
    }
    // loc_11774 (3070-3072): load the transition chunk at ds:2193.
    g.obj_queue_head(2);                       // word_2A671
    v2_read_chunk_ds(g, chunk, 0x2193);
    v2_viking_health_init_12ce4(g);                                // 3075 jmp sub_12CE4
}

// The transpiled gen-code bakes template bytecode constants
// into C. A modded template chunk (e.g. the SMD-scene ladder patch in 1C6)
// would silently execute canon constants — detect it when the template is
// (re)loaded and route that world through the classic interpreter instead.
// Canon FNV-1a over the six template chunks' decompressed payloads
// (assets == DATA.DAT stream, round-trip-judged in stage 5).
// (The mark is the engine's gen_tmpl_dirty, engine/engine.h.)
static void v2_load_template(GameState& g);
static void v2_load_level_data(GameState& g);

// sub_115d2 (eips 0x15D2..0x1677): first game-loop frame of a freshly loaded
// level — sub_12345 input clear, ONE VM pass (sub_14207), then four render
// sub-frames with five page flips (PF5 = the orig tail JMP sub_16775).
// Matches the VGA triple-buffer model: each page gets one render pass.
// SF1: post-VM chain + PF1 + render + PF2; SF2: 15530+10704+12fcb + render
// + PF3; SF3: 10753+13c0c+12fd0+11792 + render + PF4; SF4: render + PF5.
static void v2_level_init_render_115d2(GameState& g) {
    // ====== SUB-FRAME 1: VM + full post-VM processing ======
    // sub_12345: clear input only (NOT the full sub_12352..sub_10138 chain!)
    v2_input_clear_12345(g);
    // sub_14207: VM execution — runs ONCE for the entire sub_115d2 call
    v2_vm_pass_14207(g);   // extracted exact sweep (live [372]/[376] re-reads)
    v2_watch_level_init_render(V2_LEVEL_INIT_AFTER_VM);           // orig sub_115d2 eip 0x15D5 (after sub_14207)
    // sub_1386b..sub_13916: physics, collision, spawn.
    // Flag the transition path so the MAIN_AFTER_* snap compares inside
    // are skipped (they would pair against frame-head snaps of a different
    // execution point); the T_SF* series around this call keeps the coverage.
    g.eng.in_115d2_transition_render = true;
    v2_game_loop_post_vm(g);
    g.eng.in_115d2_transition_render = false;
    // sub_12fc6: sub-sprite position delta type 0
    // MUST be called — updates sub-sprite X/Y from world position deltas.
    // Exact same function as in game loop RENDER1 phase.
    v2_subsprite_walk_12fc6(g);
    v2_watch_level_init_render(V2_LEVEL_INIT_AFTER_POST_VM);      // eip 0x15E7: sub_1386b..sub_1064b + sub_12fc6 done
    // sub_16775: PAGE FLIP 1 (eip 0x15EA — one call only)
    v2_page_flip_16775(g);
    v2_watch_level_init_render(V2_LEVEL_INIT_AFTER_PF1);
    v2_vsync_wait_10130(g); // sub_10130: VGA vsync wait
    // CALLF sub_1DE05
    v2_bg_latch_1de05(g);
    // sub_1de05_dirty_update_position(NULL); // seg003 recreated
    // sub_1c8f1_door_rendering_with_state(_state); // seg003 recreated
    // sub_165aa + sub_16661: despawn + scroll tracking. №55: orig sub_115d2
    // never calls sub_1406d (its only sites are eip 0x5C/0x91/0x1BEB) —
    // skip the anim queue on all four SF blocks.
    v2_game_loop_post_render(g, /*include_anim_queue=*/false);
    // CALLF sub_1DD9C (1st DD9C in sub_115d2)
    v2_late_sprites_1dd9c(g);
    // m2c-inline at the orig CALLF site: v2_draw_flagged_tiles BEFORE the
    // scan (the scan clears bit 0 — drawing must read the flags first).
    // (unit sub_115d2 finding: all four SF blocks missed this pair.)
    // Shadow-VGA of the 1C8F1 draw half lives INSIDE the scan below
    // (v2_masked_tile_1c939 per word, orig interleaved order).
    v2_draw_flagged_tiles(v2_current_ds_val);
    // MOV ax, 0FFFEh; CALLF sub_1C8F1 — flagged tile FS update (clears bit 0)
    v2_dirty_tile_scan_1c8f1(g, 0xFFFE);

    // ====== SUB-FRAME 2: collision pass 2 + scroll apply 1 ======
    // sub_16775: PAGE FLIP 2
    v2_page_flip_16775(g);
    v2_watch_level_init_render(V2_LEVEL_INIT_AFTER_PF2);          // eip 0x1608
    // sub_15530: collision detection pass 2 (ds:0x390 = 0xFFFF)
    v2_coll_sweep_15530(g);
    // sub_10704: apply pending scroll, step 1 (speed table 0x2B82) — consolidated into v2_scroll_step1_10704
    // (v2_scroll_apply + the v2_scroll_left_17496 mover family; lambdas removed)
    v2_scroll_step1_10704(g);
    // sub_12fcb: sub-sprite position delta type 1
    v2_subsprite_walk_12fcb(g);
    // sub_10130 (orig 2907, ONE call — a duplicated second call was
    // removed in phase C: with [A39C] already 0 it was a no-op).
    v2_vsync_wait_10130(g);
    v2_bg_latch_1de05(g);
    // sub_165aa + sub_16661: despawn + scroll tracking. №55: orig sub_115d2
    // never calls sub_1406d (its only sites are eip 0x5C/0x91/0x1BEB) —
    // skip the anim queue on all four SF blocks.
    v2_game_loop_post_render(g, /*include_anim_queue=*/false);
    // CALLF sub_1DD9C (line 2911 in original)
    v2_late_sprites_1dd9c(g);
    // m2c-inline at the orig CALLF site: v2_draw_flagged_tiles BEFORE the
    // scan (the scan clears bit 0 — drawing must read the flags first).
    // (unit sub_115d2 finding: all four SF blocks missed this pair.)
    // Shadow-VGA of the 1C8F1 draw half lives INSIDE the scan below
    // (v2_masked_tile_1c939 per word, orig interleaved order).
    v2_draw_flagged_tiles(v2_current_ds_val);
    // MOV ax, 0FFFEh; CALLF sub_1C8F1 — flagged tile FS update (clears bit 0)
    v2_dirty_tile_scan_1c8f1(g, 0xFFFE);

    // ====== SUB-FRAME 3: scroll apply 2 + viewport bounds + HUD ======
    // sub_16775: PAGE FLIP 3
    v2_page_flip_16775(g);
    v2_watch_level_init_render(V2_LEVEL_INIT_AFTER_PF3);          // eip 0x162F = end of SF2
    // sub_10753: apply pending scroll, step 2 — lookup at ds:[si*2 + 0x2B80]
    v2_scroll_step2_10753(g); // sub_10753 (consolidated)

    // sub_13c0c: viewport bounds update + object visibility marking.
    // Consolidated: this was one of two correct inline copies while
    // v2_despawn_bounds_13c0c itself was dead code with a Y-clamp bug (0x3A from
    // raw). Single implementation now, covered by FNSELFTEST.
    v2_despawn_bounds_13c0c(g);
    // sub_12fd0: sub-sprite position delta type 2
    v2_subsprite_walk_12fd0(g);
    // sub_11792: per-frame HUD update — 120ff → 12199 → loc_1205B →
    // 11b0b behind the [25CF]&1 && level!=0x2C gate. №54: the former
    // inline copy here skipped sub_12199 entirely (its "rendering
    // only" claim was false — 12199 writes prev-slots + inherits the
    // 120d1 DI clobber) and skipped the 1183d old-slot redraw inside
    // loc_1205B. The extracted mirror does all of it.
    v2_hud_update_11792(g);
    // sub_10130 (orig 2919): vsync wait — was MISSING in v2 SF3
    // (the SF2 duplicate call masked the count; phase C restored the
    // orig per-sub-frame placement).
    v2_vsync_wait_10130(g);
    // CALLF sub_1DE05 (PASS 3)
    v2_bg_latch_1de05(g);
    // sub_165aa + sub_16661: despawn + scroll tracking. №55: orig sub_115d2
    // never calls sub_1406d (its only sites are eip 0x5C/0x91/0x1BEB) —
    // skip the anim queue on all four SF blocks.
    v2_game_loop_post_render(g, /*include_anim_queue=*/false);
    // CALLF sub_1DD9C
    v2_late_sprites_1dd9c(g);
    // CALLF sub_1dd9c; // seg003: sprite render — v2 full-frame
    // m2c-inline at the orig CALLF site: v2_draw_flagged_tiles BEFORE the
    // scan (the scan clears bit 0 — drawing must read the flags first).
    // (unit sub_115d2 finding: all four SF blocks missed this pair.)
    // Shadow-VGA of the 1C8F1 draw half lives INSIDE the scan below
    // (v2_masked_tile_1c939 per word, orig interleaved order).
    v2_draw_flagged_tiles(v2_current_ds_val);
    // MOV ax, 0FFFEh; CALLF sub_1C8F1 — flagged tile FS update (clears bit 0)
    v2_dirty_tile_scan_1c8f1(g, 0xFFFE);
    // sub_16775: PAGE FLIP 4
    v2_page_flip_16775(g);
    v2_watch_level_init_render(V2_LEVEL_INIT_AFTER_PF4);          // eip 0x1659 = end of SF3
    // After sub_115d2: 4th post-render block (eip 0x165C..0x1677)
    // sub_10130 (orig 2927): vsync wait — was MISSING in v2 SF4 (see SF3).
    v2_vsync_wait_10130(g);
    // CALLF sub_1DE05 (4th)
    v2_bg_latch_1de05(g);
    // sub_1de05_dirty_update_position(NULL); // seg003 recreated
    // sub_1c8f1_door_rendering_with_state(_state); // seg003 recreated
    // sub_165aa + sub_16661 (№55: no sub_1406d — see SF1 note):
    v2_game_loop_post_render(g, /*include_anim_queue=*/false);
    // CALLF sub_1DD9C
    v2_late_sprites_1dd9c(g);
    // CALLF sub_1dd9c; // seg003: sprite render — v2 full-frame
    // m2c-inline at the orig CALLF site: v2_draw_flagged_tiles BEFORE the
    // scan (the scan clears bit 0 — drawing must read the flags first).
    // (unit sub_115d2 finding: all four SF blocks missed this pair.)
    // Shadow-VGA of the 1C8F1 draw half lives INSIDE the scan below
    // (v2_masked_tile_1c939 per word, orig interleaved order).
    v2_draw_flagged_tiles(v2_current_ds_val);
    // MOV ax, 0FFFEh; CALLF sub_1C8F1 — flagged tile FS update (clears bit 0)
    v2_dirty_tile_scan_1c8f1(g, 0xFFFE);
    v2_page_flip_16775(g); // PAGE FLIP 5 (tail jmp sub_16775 at eip 0x1677)
    v2_watch_level_init_render(V2_LEVEL_INIT_AFTER_PF5);          // eip 0x1677: the SF4 final flush
}

void v2_load_level_11080(GameState& g) {
    v2_watch_level_load_entry();
    // Clear game state variables (20+ words)
    g.transition(0); // word_2880F
    g.scroll_lock_x(0); // word_28874
    g.scroll_lock_y(0); // word_28876
    g.obj_count(0); // word_28852 (table end — will be set by object creation)
    g.cmd_read(0); // word_2B044
    g.cmd_write(0); // word_2A66F
    g.glyph_dirty_b(0);                // byte_31A4B
    g.shake_src_x(0); // word_2887A
    g.shake_src_y(0); // word_2887C
    g.shake_gate_x(0); // word_28882
    g.shake_gate_y(0); // word_28884
    g.scratch_3d6(0); // word_288B6
    g.coll_state_398(0); // word_28878
    g.coll_state_392(0); // word_28872
    g.scratch_348(0); // word_28828
    g.counter_8734(0); // word_30C14
    g.blink_counter(0); // word_288A6
    g.input_accum(0); // word_30BBE
    g.input_joy(0); // word_30BBC
    // The clear of word_30bbe (eip 0x10E5) reaches the keyboard adapter's held bits as well (engine/host.h
    // v2_host_keys_clear says why).
    v2_host_keys_clear(g);
    g.input_keys(0); // word_28896
    g.input_edges(0); // word_28898

    // sub_10fa0: palette fade to black
    v2_pal_fade_seq_10fa0(g);
    // The old world's last flip was the fade-out's; every flip from here on (sub_115d2's five,
    // the fade-in's 71, the frame's own render1..3 — all under THIS frame's counter, since the
    // load runs inside PRE_VM and the loop returns to the VM of the same frame) shows the new
    // one: the presenter's cross-flip history starts over (the engine's world_gen; no page
    // flip lies between this point and sub_115d2's PF1). Without it the exact logical camera of
    // the new level's first sub-frames was the line from the previous screen's camera (the ring
    // entry of frame N-1) to the new one — the picture jumped and slid back at every level start.
    g.eng.world_gen++;
    // sub_17912: stop active sounds + clear DS slots.
    // 100% mirror of orig (vikings.exe_seg000.cpp:16304-16350) — per-slot SDL
    // stop_xmidi_external(handle) + DS FFFF clear. Both orig and v2 now execute
    // the same path (m2c port early-RETN bypass removed in seg000).
    fx::stop_all_sfx(g);
    // sub_12816: clear UI glyph list
    v2_glyph_list_clear_12816(g);

    // VGA page init
    g.page_draw(0);     // word_317D7
    g.page_shown(0x34); // word_317D9
    g.page_bg(0x68); // word_317DB

    // Reset animation buffer pointer (dword_2B359) from initial values
    // Original: mov ax, word_2B355; mov dword_2B359, ax; mov ax, word_2B357; mov dword_2B359+2, ax
    g.anim_ptr_lo(g.anim_init_off()); // dword offset = initial offset (0)
    g.anim_ptr_hi(g.seg_chunk()); // dword segment = chunk buffer segment

    // sub_116e3: init level descriptor
    v2_level_desc_init_116e3(g);
    // sub_11784: init active viking
    v2_active_viking_init_11784(g);
    // sub_16880: clear VGA / render buffer
    v2_clear_pages_16880(g);
    // sub_111a1: clear sprite table
    v2_clear_sprite_table_111a1(g);
    // sub_11192: clear bit flags
    v2_clear_bit_flags_11192(g);

    // Save level number
    uint16_t old_level = g.level(); // word_2AA8D
    g.level_prev(old_level); // word_2AA8B = old
    uint16_t new_level = g.level_load(); // word_2AAA9
    g.level(new_level); // word_2AA8D = new

    // sub_111b1: template + level header load (NOT tile chunks — those come after sub_117ad)
    v2_load_template(g);
    // sub_111df: clear viking state
    v2_clear_viking_state_111df(g);
    // sub_12ce4: viking health init (if level != 0x25)
    if (new_level != 0x25)
        v2_viking_health_init_12ce4(g);

    // sub_117ad: HUD full reinit — [340]=2; gated on [25CF]&1: 10cd8(1,0) HUD
    // chunk load + 1200a → 1201d → 12034 (11b0b tail) → 120d1. Dedup: the
    // former inline copy here had missed the №46 chunk-header mirror into
    // ds:0x2BB4 that v2_load_chunk_10cd8 carries.
    v2_hud_full_reinit_117ad(g);

    // sub_11204: load level data chunks (tile graphics, tilemap, etc.)
    v2_load_level_data(g);

    // di passthrough chain — each function consumes part of spawn table extension:
    uint16_t di = v2_spawn_table_end_11383(g);       // find spawn table end
    di = v2_load_viking_cfg_112ae(g, di);            // init viking chunk data
    di = v2_hud_init_1133a(g, di);            // init HUD config
    di = v2_load_sprites_1167a(g, di);            // sprite resource loading (fills ds:0x12AD/0x12ED)
    di = v2_load_anims_116ae(g, di);            // animation segment init
    v2_collision_lut_init_11397(g);             // collision type lookup (not from di chain)
    // sub_137f1: clear velocity tables
    v2_clear_obj_slots_137f1(g);
    // sub_12fb3: clear sprite resources (sprite flags) — dedup of an inline for
    v2_clear_sprite_res_12fb3(g);
    v2_game_mode_init_11446(g);                      // game mode init (not di chain)
    // sub_113b0: init scroll limits from map dimensions
    v2_scroll_limits_113b0(g);
    // sub_113d8: init viewport + scroll from viking position
    v2_viewport_init_113d8(g);
    // UX stage 1 (LVX_CAMLOCK): park + lock the camera of a full-screen
    // scene slot (no-op for every other level)
    v2_lvx_pin_camera(g);
    // sub_17749: music/sound init at level enter. Dispatches via off_3285A[ds:0x25B7 & 0xFF].
    v2_music_dispatch(g, 0x25B7);
    if (v2_snes_lane(g)) {                       // UX stage 10: the console's level-entry glue ($00:9BCC)
        v2_snes_sound_start();
        v2_snes_snd_set_music_on(g.music_mute() == 0);
        v2_snes_snd_set_sfx_on(g.sfx_mute() == 0);
        v2_snes_snd_level_start(new_level);
    }
    // sub_173c7: init scroll tracking
    v2_scroll_init_173c7(g);
    v2_watch_level_load_scroll_ready(g, new_level);
    // sub_11439: init word_3287C
    v2_render_flag_init_11439(g);
    // sub_13ba5: init permanent objects from spawn table
    v2_spawn_table_13ba5(g);
    // sub_13a0e: full viewport scan — create objects visible in initial viewport
    v2_spawn_visible_13a0e(g);

    // CALL sub_115d2 (orig eip 0x1189): first game-loop frame (extracted —
    // orig has it as a separate procedure; PSNAP T_SF1..T_SF4 compares listen
    // at its points).
    v2_level_init_render_115d2(g);
    v2_watch_level_load_first_frame(g);
    // UX stage 2: the parallax layer of this level (display lane; before the
    // fade-in so the first shown frame already carries it).
    v2_parallax_load(g);
    g.eng.pal_tick_acc = 0;   // UX stage 1 tail: the console palette-tick accumulator (LVX_PALTICK3)
    // CALL sub_10f5d (orig eip 0x118C): palette fade-in (extracted).
    v2_pal_fade_in_10f5d(g);
    // JMP sub_12345 (orig eip 0x118F, tail): input state clear (extracted).
    v2_input_clear_12345(g);

    {
    v2_log(Log::Game, "V2: sub_11080 level init complete for level %d, pageflip_count=%d, 92F7=%04X 92F9=%04X 92FB=%04X\n",
        new_level, g.eng.pageflip_count,
        g.page_draw(), g.page_shown(), g.page_bg()); }
    v2_watch_level_loaded(g);
}

// sub_111b1: load template chunk + level header chunk
static void v2_load_template(GameState& g) {
    uint16_t level = g.level_load(); // word_2AAA9
    g.eng.current_level = level;
    uint16_t di_idx = level * 2;
    uint16_t level_chunk = g.word((uint16_t)(di_idx - 0x6BF4));
    uint16_t template_chunk = g.word((uint16_t)(di_idx - 0x6B94));
    // LVX slots live past the 48-entry tables — their chunk ids come
    // from the trailer instead of the (out-of-range) table read above.
    if (const V2LvxEntry* lx = v2_lvx_find(level)) {
        level_chunk = lx->hdr_cid;
        template_chunk = lx->tmpl_cid;
    }
    // UX stage 7: with the SNES-balance option on, a canonical slot that has
    // an LVX_ALT record loads the SNES-variant head instead (the script, the
    // password and the progression stay the canonical ones)
    v2_options_ensure_loaded();
    if (v2_options.snes_balance.load()) {
        if (const V2LvxEntry* alt = v2_lvx_find_alt(level, LVX_ALT)) {
            level_chunk = alt->hdr_cid;
            v2_log(Log::Content, "V2-LVX-ALT: level %u -> SNES balance head %04X\n", level, level_chunk);
        }
    }
    // UX stage 9: the console finale — the SNES DE finale's BG2 dragon layer
    // and crowd on the PC concert (slot 0x2F), an LVX_CONSOLE variant head;
    // its LVX_TALL224 flag switches the view to the console's 224 rows
    g.eng.view_h = 0xB0;
    g.eng.console_variant = false;
    // UX stage 1 (2026-09-06): an interlude scene carries LVX_TALL224 of its
    // own — the console's 224-row frame, with the room art the Genesis hides
    // under its lower window band (HInt 0x74B2) on show; same view machinery
    // as the console finale below
    if (const V2LvxEntry* lx = v2_lvx_find(level))
        if (lx->flags & LVX_TALL224) g.eng.view_h = 224;
    if (v2_options.console_finale.load()) {
        if (const V2LvxEntry* alt = v2_lvx_find_alt(level, LVX_CONSOLE)) {
            level_chunk = alt->hdr_cid;
            g.eng.console_variant = true;
            if (alt->flags & LVX_TALL224) g.eng.view_h = 224;
            // the variant's own script when the record names one: a copy of
            // the world script whose crowd class (4E) points at the converted
            // SNES crowd bank (16 frames) and whose crowd anim addresses those
            // frames on the PC's 72-byte units — the shared SNES/PC anim bytes
            // carry console OAM tile numbers (integrate_snes.finale_integrate)
            if (alt->tmpl_cid && alt->tmpl_cid != 0xFFFF) template_chunk = alt->tmpl_cid;
            v2_log(Log::Content, "V2-LVX-ALT: level %u -> console finale head %04X (view %d rows, script %04X)\n",
                    level, level_chunk, g.eng.view_h, template_chunk);
        }
    }

    // Load template → shadow animation data (ds:0x2E67)
    // Exact replica of sub_111b1: CMP ax, word_2B351; JZ skip
    if (template_chunk != 0xFFFF && template_chunk != g.template_chunk()) {
        g.template_chunk(template_chunk);
        uint32_t sz = v2_read_chunk(g, template_chunk, g.seg_anim(), 0);   // 11CA mov di, 0 / mov es, [2E67h] / 11D1 call sub_10982
        if (sz > 0) { g.eng.mem.animdata_valid = true; }
        v2_gen_tmpl_check(g, template_chunk, g.eng.mem.animdata, sz);
    }

    // Load level chunk → DS at offset 0x25B3 (level header)
    // (the stripe is a bulk write into the DS: the reader refreshes every member it covers — the level header's
    // fields among them; the header words 2BB4/2BBC go into the same DS, class #22)
    v2_read_chunk_ds(g, level_chunk, DS_ANIM_SCROLL_DX);
    // UX stage 1 (LVX4): an interlude slot places its three vikings
    // individually — its record's 18 bytes ARE the mode-2 position table
    // sub_11446 hands to sub_11569 (3 × {x, y, anim}); the scene header's
    // +0x07 mode byte (just landed at ds:0x25BA above) is 2. Canonical
    // slots: no entry / no bit -> the table keeps the image's zeros and no
    // canonical head mode (0x10 / 6 / 0) ever reads it.
    if (const V2LvxEntry* lx = v2_lvx_find(level)) {
        if (lx->flags & LVX_TRIO) {
            g.store(DS_SCENE_TRIO_TBL, lx->trio, sizeof lx->trio);
        }
    }
}

// sub_11204: load level data chunks (tile graphics, tilemap, etc.)
static void v2_load_level_data(GameState& g) {
    // Do NOT clear shadow segments — init_shadow_early copied the same garbage
    // as real segments. v2_read_chunk overwrites the decompressed portion.
    // Unused portions stay as garbage, matching real segments.
    uint8_t flags = g.level_flags_b();
    // Orig sub_11204:
    //   test byte_2AAAF, 2;     jnz loc_11254 (intro type 1, retn)
    //   test byte_2AAAF, 0x20;  jnz loc_112a2 (HUD-only, jmp loc_1121b)
    //   test byte_2AAAF, 0x40;  jnz loc_1127b (intro type 2, retn)
    //   fall through → loc_1121b (tile-based)
    bool tile_based = false;
    if (flags & 2) {
        // loc_11254 (intro type 1) — exact copy:
        //   ax=word_2AAC1, di=0x20C8/0x66A8/0xAC88, sub_10cd8 ×3
        //   ax=0x180, di=0, sub_10cd8; retn
        uint16_t chunk = g.chunk_cur(); // word_2AAC1
        v2_load_chunk_10cd8(g, chunk, 0x20C8);
        v2_load_chunk_10cd8(g, chunk, 0x66A8);
        v2_load_chunk_10cd8(g, chunk, 0xAC88);
        v2_load_chunk_10cd8(g, 0x180, 0);
        g.eng.mem.chunk_valid = true;
    } else if (flags & 0x20) {
        // loc_112a2 (HUD-only) — exact copy:
        //   ax=0x211, di=0, sub_10cd8; jmp loc_1121b
        v2_load_chunk_10cd8(g, 0x211, 0);
        g.eng.mem.chunk_valid = true;
        tile_based = true;
    } else if (flags & 0x40) {
        // loc_1127b (intro type 2) — exact copy:
        //   ax=word_2AAC1, di=0x20C8/0x66A8/0xAC88, sub_10cd8 ×3
        //   ax=0x213, di=0, sub_10cd8; retn
        uint16_t chunk = g.chunk_cur(); // word_2AAC1
        v2_load_chunk_10cd8(g, chunk, 0x20C8);
        v2_load_chunk_10cd8(g, chunk, 0x66A8);
        v2_load_chunk_10cd8(g, chunk, 0xAC88);
        v2_load_chunk_10cd8(g, 0x213, 0);
        g.eng.mem.chunk_valid = true;
    } else {
        tile_based = true;
    }
    if (tile_based) {
        // loc_1121b (orig sub_11204): tile-based level — 4 LZSS decompressions.
        // Orig (eip 0x121B..0x1251):
        //   ax=word_2AAC3,   di=0, es=word_2B33F (=ds:0x2E5F tilegfx),    sub_10982
        //   ax=word_2AAC3+1, di=0, es=word_2B341 (=ds:0x2E61 GS masks),   sub_10982
        //   ax=word_2AAC1,   di=0, es=word_2B343 (=ds:0x2E63 tilemap),    sub_10982
        //   word_2B345 = di    (=ds:0x2E65 = decompressed tilemap size after sub_10982)
        //   ax=word_2AAC5,   di=0, es=word_2B33D (=ds:0x2E5D gs_tiledata), JMP sub_10982 (tail)
        // V2: the segments are v2's own buffers, addressed as the original addresses its segments (engine/memory.h).
        // v2_read_chunk = sub_10982 (LZSS). The tile graphics and the tile map of a console level are longer than
        // the original's blocks: each of the two is as long as the load that follows (g.eng.mem.tilegfx_loaded_end,
        // g.eng.mem.tilemap_loaded_end — set to 0 here, raised by the reader).
        // (viewport chunk already cleared at v2_load_level_data entry)

        // 1. tile_chunk → tilegfx (ds:0x2E5F)
        g.eng.mem.tilegfx_loaded_end = 0;
        v2_read_chunk(g, g.chunk_tile() /* word_2AAC3 */, g.seg_tilegfx(), 0);
        g.eng.mem.tilegfx_valid = true;

        // 2. tile_chunk+1 → GS masks (ds:0x2E61)
        v2_read_chunk(g, (uint16_t)(g.chunk_tile() + 1), g.seg_gs(), 0);
        g.eng.mem.gs_valid = true;

        // 3. main_chunk → tilemap (ds:0x2E63); save decompressed size to ds:0x2E65
        g.eng.mem.tilemap_loaded_end = 0;
        uint32_t sz3 = v2_read_chunk(g, g.chunk_cur() /* word_2AAC1 */, g.seg_tilemap(), 0);
        g.eng.mem.tilemap_valid = true;
        g.decomp_di_end((uint16_t)sz3); // word_2B345 = di after decomp

        // 4. bg_chunk → gs_tiledata (ds:0x2E5D) — tail call in orig
        v2_read_chunk(g, g.chunk_bg() /* word_2AAC5 */, g.seg_tiledata(), 0);
        g.eng.mem.gs_tiledata_valid = true;

        // Interludes: a TILE level with HUD off ([25CF] bit0 = 0) never
        // exists in the canon (every canonical tile level runs the HUD, the
        // HUD-less screens are chunk-based intros that repaint the split
        // band themselves via 10cd8 di=0). The LVX scenes are the first
        // such combination, and the split-screen band (the engine's frame.hud_buf) kept
        // showing the PREVIOUS intro chunk's bottom rows — seen live.
        // Black the band; dead branch on canonical data.
        if (!(g.level_flags_b() & 1)) {
            memset(g.eng.frame.hud_buf, 0, sizeof(uint8_t) * 320 * 64);
        }
    }
}

// Combined loader for backward compatibility (called from game loop)
[[maybe_unused]] static void v2_load_level(GameState& g) {
    uint16_t level = g.level_load();
    if (level == g.eng.current_level) return;
    v2_load_template(g);
    v2_load_level_data(g);
}

// Load pristine EXE data segment from ds_static.bin into shadow DS.
// This contains static data only: lookup tables, VGA constants, slope tables, etc.
// NO runtime data (no segments, no PRNG, no DATA.DAT header).
// After this, v2_startup() fills runtime data via sub_12948..sub_108b8.
// The file ships with the game: it is looked for in the working directory, then beside the executable
// (engine/resources.h v2_open_shipped).
bool v2_load_exe_ds(GameState& g) {
    FILE* f = v2_open_shipped("ds_static.bin");
    if (!f) {
        printf("V2: ERROR: cannot open ds_static.bin\n");
        return false;
    }
    static uint8_t image[V2_VM_SHADOW_SIZE];   // the file's 64 KB: the game's state takes them (what was read of them, as the image did)
    size_t read = fread(image, 1, V2_VM_SHADOW_SIZE, f);
    fclose(f);
    g.store(0, image, (uint32_t)read);
    if (read != V2_VM_SHADOW_SIZE) {
        printf("V2: ERROR: ds_static.bin: read %zu bytes, expected %d\n", read, V2_VM_SHADOW_SIZE);
        return false;
    }
    g.eng.world_loaded = true;   // from here on the retrace callback counts (v2_render_callback)
    // The retrace counter ds:A39Ch and the palette request ds:7EFEh are the image's, 0 both, as the original finds
    // them when its entry begins; the 1 the counter holds at the first frame is the entry's own store behind the
    // level's load (0018h: v2_game_entry).
    v2_log_out(Log::Game, "V2: loaded ds_static.bin (%zu bytes), ds[0x945A]=%04X\n",
           read, g.word(0x945A));
    return true;
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/level.inc"
#endif
