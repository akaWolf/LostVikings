// camera.cpp — the viewport: scroll limits, the camera's follow and scroll steps, what scrolls in.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include "engine/camera.h"
#include "app/lvx.h"
#include "debug/probes.h"
#include "debug/vars.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/objects.h"
#include "engine/video.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/tile_words.h"
#include "engine/words.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_lvx.h"
#include "v2_obj_view.h"
#include "v2_ui.h"

// (The view's size — the loaded level's height and width in px, and the WIDE option's width — are the engine's
// view_h, view_w and view_w_opt: engine/engine.h says what every window of the engine derives from them.)

// sub_113b0: init scroll limits from map dimensions (word_2AABC/word_2AABE = ds:0x25DC/0x25DE).
void v2_scroll_limits_113b0(GameState& g) {
    uint16_t width = g.map_bp();   // word_2AABC (map width in tiles)
    // UX stage 9, step 4: the level's view width — the WIDE option's, clamped to
    // the map (a 20-tile scene room stays 320) and never below the VGA line.
#ifdef V2_ONLY
    g.eng.view_w_opt = v2_wide_view_width();   // the WIDE option (v2_ui); the verification builds stay at the 320 raster
    // V2_VIEW_W=<px>: force the view width (the deterministic wide canon runs a
    // HEADLESS+V2_ONLY binary — vikings_headless is the dual-run judge, which
    // stays 320 — with this set; tests/wide_canon.sh).
    { static const int env_w = dbg::num_if_set("V2_VIEW_W", -1);
      if (env_w > 0) g.eng.view_w_opt = env_w; }
#endif
    g.eng.view_w = g.eng.view_w_opt;
    // UX stage 0/1 (LVX_CAMLOCK, looked up once for the pin below): a pinned
    // interlude scene IS the console's 320-px composition (the room beyond the
    // Genesis camera window is not part of the picture, and the map ends 80 px
    // past it) — it keeps the 320 frame at any WIDE setting; the presenter
    // centres a narrower frame (v2_present_frame: dst = the fitted PW x H).
    const V2LvxEntry* lx = v2_lvx_find(g.level());
    const uint16_t fl = lx ? lx->flags : 0;
    if (fl & LVX_CAMLOCK) g.eng.view_w = 0x140;
    // 2026-10-07: every NON-INTERACTIVE slot keeps the 320 frame too — the mode word 0x8000
    // at this load (the intro chain of slots 0x2B..0x2F and the attract demo play a recorded
    // input stream, sub_12d72) and the PC's own scene slots 37..47 (logos, title, the story
    // cards, the finale). Their choreography was recorded against the 320 camera: with a
    // wider view the follow starts later (the dead zone is W/2 +- 16), the activation window
    // reaches W + 16 ahead and the in-viewport probes test W - 0x1F, so the same key stream
    // meets another world — on the intro's slot 0x2B at 426 px Erik is knocked down at
    // x = 664 by an object the 320 run has not activated yet, and the scene never scrolls past
    // 661 where the original reaches 1724. Interactive levels keep the WIDE width.
    if (g.game_mode_ac() == GAME_MODE_DEMO || (g.level() >= LEVEL_SCENES_FIRST && g.level() < LEVEL_TABLE_END)) g.eng.view_w = 0x140;
    if (g.eng.view_w > (int)width * 16) g.eng.view_w = (int)width * 16;
    if (g.eng.view_w < 0x140) g.eng.view_w = 0x140;
    g.clip_limit_x(width * 2);         // word_31648
    g.scroll_limit_x(width * 16 - g.eng.view_w); // word_2AA84 (scroll X limit: map - W; 0x140 on a canonical level)
    uint16_t height = g.map_height();   // word_2AABE (map height in tiles)
    g.clip_limit_y(height * 2);        // word_3164A
    g.scroll_limit_y(height * 16 - g.eng.view_h); // word_2AA86 (scroll Y limit; 0xB0, or 224 on an LVX_TALL224 level)
    // UX stage 0/1 (LVX_CAMLOCK): full-screen scene slots pin the camera at
    // the trailer's (pin_x, pin_y) — v2_lvx_pin_camera parks it there right
    // after sub_113d8 and locks both axes; the limits collapse to the same
    // point so nothing can ever clamp the viewport elsewhere. Key = the
    // CURRENT level ([25AD]): by now the header unpack has already dropped
    // the scene's next-level byte into [25C9] (level_load) — measured live:
    // level_load=4 level=53 at this point on slot 53 — so that one is stale.
    // Only LVX slots carry the flag; canonical levels keep the orig limits.
    {
        if (fl & LVX_CAMLOCK) {
            g.scroll_limit_x(lx->pin_x);
            g.scroll_limit_y(lx->pin_y);
        }
        v2_probe_lvx_scroll_limits(g, fl, lx, width, height);   // V2_LVX_TRACE
    }
    // jmp loc_16595: build row lookup table at ds:0x8F68 (256 entries).
    // ax = ds:0x25DC (from above), shl 1 = row stride in tilemap words.
    // ds:[0x8F68 + i*2] = i * stride for i=0..255.
    {
        uint16_t stride = g.map_bp() * 2; // ax was already ds:0x25DC, shl 1
        uint16_t dx_val = 0;
        for (uint16_t i = 0; i < 0x100; i++) {
            g.fs_row_off_tbl(i, dx_val);
            dx_val += stride;
        }
    }
}

// sub_113d8: init viewport + scroll from active viking position.
// Centers viewport on viking, clamps to scroll limits.
void v2_viewport_init_113d8(GameState& g) {
    uint16_t si = 0;
    if (g.active_vk_sel_b() != 0) si = g.active_viking(); // byte_2AA9A, word_288A2

    // X: center on viking, clamp to [0, scroll_X_limit]
    int16_t ax = (int16_t)g.obj_at(si).world_x() - (int16_t)(g.eng.view_w / 2);   // 16-bit wrap (unit 46, div #21); W/2 = 0xA0 on a canonical level
    if (ax < 0) ax = 0;
    if (ax > (int16_t)g.scroll_limit_x()) ax = (int16_t)g.scroll_limit_x();
    g.viewport_x((uint16_t)ax);   // word_28524 (viewport X)
    g.saved_vp_x((uint16_t)ax);   // word_2AA5B
    uint16_t scroll_x = (uint16_t)ax >> 3;
    g.scroll_col(scroll_x);        // word_2AA5F
    g.scroll_disp_x(scroll_x);        // word_317CF
    g.scroll_disp_x2(scroll_x >> 1);  // word_317D3

    // Y: center on viking, clamp to [0, scroll_Y_limit]
    ax = (int16_t)g.obj_at(si).world_y() - (int16_t)(g.eng.view_h / 2);   // 16-bit wrap (0x58 = half the 0xB0 view; 112 on an LVX_TALL224 level)
    if (ax < 0) ax = 0;
    if (ax > (int16_t)g.scroll_limit_y()) ax = (int16_t)g.scroll_limit_y();
    g.viewport_y((uint16_t)ax);   // word_28526 (viewport Y)
    g.saved_vp_y((uint16_t)ax);   // word_2AA5D
    uint16_t scroll_y = (uint16_t)ax >> 3;
    g.scroll_row(scroll_y);        // word_2AA61
    g.scroll_disp_y(scroll_y);        // word_317D1
    g.scroll_disp_y2(scroll_y >> 1);  // word_317D5
}

// sub_173c7: build FS (render tilemap) from ES (game tilemap) + GS (tile graphics).
// For chunk/intro levels (flag 0x42): clear FS.
// For tile levels: nested loop height × width, copies tile data to FS with VGA page layout.
// Also copies GS row data to DS at ds:0x2E65 offset.
void v2_scroll_init_173c7(GameState& g) {
    V2FarMemory& mem = g.eng.mem;
    if (g.level_flags_b() & LEVELF_NO_MAP) {                                 // 73C7 test byte ds:25CFh, 42h / jnz
        // loc_1744F: chunk/intro level — es = fs = ds:2E69h, di = 0, cx = 3020h, rep stosd of 0: C080h bytes, as many
        // as the block has
        mem.reg_fs = g.seg_fs();
        mem.fs_loaded_end = 0;                                      // no render map: the block is as long as DOS made it
        const V2Seg fs(g, mem.reg_fs);
        for (uint32_t di = 0; di < 0x3020u * 4u; di += 2) fs.word((uint16_t)di, 0);
        mem.fs_valid = true;
        return;
    }
    // Normal tile level: build FS from ES (tilemap) + GS (tile masks)
    const uint16_t rows = g.map_height();                           // 73D0 cx = ds:25DEh (cs:7469h: the rows to go)
    const uint16_t cols = g.map_bp();                               // 73D9 bp = ds:25DCh (cs:7467h: the columns to go)
    v2_probe_173c7_dims(g, cols);
    const uint16_t bp = (uint16_t)(cols << 2);                      // 73E2 shl bp, 2: a row of the render map, two words a cell
    mem.reg_fs = g.seg_fs();                                        // 73E9 mov fs, ds:2E69h
    // The render map is a load like the others of the segments v2 keeps longer than the original's blocks
    // (engine/memory.h): a map of the console pack fills more than C080h bytes, and the block is that long then. A map
    // of more than 64K goes round the segment, as the original's would.
    const uint32_t whole = (uint32_t)rows * cols * 8u;
    mem.fs_loaded_end = (mem.reg_fs == mem.block_seg[V2_DOS_FS] && whole <= V2_FS_SHADOW_SIZE) ? whole : 0;
    const V2Seg es(g, g.seg_tilemap());                             // 73E5 mov es, ds:2E63h: the map
    const V2Seg fs(g, mem.reg_fs);
    const V2Seg gs(g, g.seg_tiledata());                            // 73ED mov gs, ds:2E5Dh: the tile data (not ds:2E61h!)
    uint16_t bx = 0;  // offset in the map
    uint16_t di = 0;  // offset in the render map
    uint16_t rows_left = rows, cols_left = cols;
    do {                                                            // the counters are stepped behind the body (7424, 7436):
        do {                                                        // a dimension of 0 counts from 0 down through FFFFh
            const uint16_t si = MapCell{es.word(bx)}.tile_data();                       // 73F7..73FE
            fs.word(di, gs.word(si));                                                    // 7401 mov ax, gs:[si] / mov fs:[di], ax
            fs.word((uint16_t)(di + 2), gs.word((uint16_t)(si + 2)));
            fs.word((uint16_t)(bp + di), gs.word((uint16_t)(si + 4)));
            fs.word((uint16_t)(bp + di + 2), gs.word((uint16_t)(si + 6)));
            bx += 2;                                                                     // 741E
            di += 4;                                                                     // 7421
        } while (--cols_left != 0);                                                      // 7424 dec cs:7467h / jnz
        di += bp;                                                                        // 742B: the row's second half
        cols_left = cols;
    } while (--rows_left != 0);                                                          // 7436 dec cs:7469h / jnz
    mem.fs_valid = true;
    // 743D..744B: di = ds:2E65h (the end of the map's data), si = 0, ds = gs, cx = 78h, rep movsw — the head of the tile
    // data, thirty entries, behind the map: sub_13FC2 reads a changed cell's render words there
    uint16_t di_dest = g.decomp_di_end();
    v2_probe_173c7_gscopy(di_dest);
    for (uint16_t i = 0; i < 0x78; i++) es.word((uint16_t)(di_dest + i * 2), gs.word((uint16_t)(i * 2)));
    // (HW watchpoint moved to seg000.cpp right after orig chunk decompress —
    //  catches writers that fire BEFORE v2_scroll_init_173c7.)
}

// sub_1673c (seg000 eips 0x673c..0x6774): tile-scroll spawn tracker.
// Axis 1: [257F]>>1 vs [92F3] — JL: track+CALL 13a14, JG: track+CALL 13a34.
// Axis 2: [2581]>>1 vs [92F5] — JZ: RETN, JL: track+JMP 13a74, JG: track+JMP 13a54.
void v2_scroll_spawn_tracker_1673c(GameState& g) {
    uint16_t scroll_y = g.scroll_col() >> 1;                          // 0x673c/0x673f
    uint16_t track_y = g.scroll_disp_x2();                            // 0x6741 bx=[92F3]
    if (scroll_y != track_y) {                                        // 0x6747 JZ
        g.scroll_disp_x2(scroll_y);                                   // 0x674b / 0x6753
        if ((int16_t)scroll_y < (int16_t)track_y) {                   // 0x6749 JG
            v2_scroll_spawn_up_13a14(g);                              // 0x674e CALL sub_13A14
        } else {
            v2_scroll_spawn_down_13a34(g);     // 0x6756 CALL sub_13A34
        }
    }
    uint16_t scroll_x = g.scroll_row() >> 1;                          // 0x6759/0x675c
    uint16_t track_x = g.scroll_disp_y2();                            // 0x675e bx=[92F5]
    if (scroll_x != track_x) {                                        // 0x6764 JZ -> RETN
        g.scroll_disp_y2(scroll_x);                                   // 0x6768 / 0x676e
        if ((int16_t)scroll_x < (int16_t)track_x) {                   // 0x6766 JG
            v2_scroll_spawn_left_13a74(g);                            // 0x676b JMP loc_13A74
        } else {
            v2_scroll_spawn_right_13a54(g);    // 0x6771 JMP loc_13A54
        }
    }
}

// sub_139ef (seg000 eips 0x39ef..0x3a0d): full viewport spawn bounds.
// ds:34/36 = vp_x-0x10 .. +0x160; ds:38/3A = vp_y-0x10 .. +0xD0.
void v2_viewport_bounds_139ef(GameState& g) {
    uint16_t ax = g.viewport_x() - 0x10;                    // 0x39ef/0x39f2
    g.scratch_34(ax);                                       // 0x39f5
    ax += (uint16_t)(g.eng.view_w + 0x20);                     // 0x39f8 (0x160 = W + 0x20)
    g.scratch_36(ax);                                       // 0x39fb
    ax = g.viewport_y() - 0x10;                             // 0x39fe/0x3a01
    g.scratch_38(ax);                                       // 0x3a04
    ax += 0xD0;                                             // 0x3a07
    g.scratch_3a(ax);                                       // 0x3a0a
}

// sub_13a14 (eips 0x3a14..0x3a32): scroll-up spawn band (thin Y strip above
// the viewport: ds:34/36 = vp_x-0x10 .. +0x20; ds:38/3A = vp_y-0x10 .. +0xD0),
// then the loc_13a94 clamp+spawn scan.
void v2_scroll_spawn_up_13a14(GameState& g) {
    uint16_t ax = g.viewport_x() - 0x10;                    // 0x3a14/0x3a17
    g.scratch_34(ax);                                       // 0x3a1a
    ax += 0x20;                                             // 0x3a1d
    g.scratch_36(ax);                                       // 0x3a20
    ax = g.viewport_y() - 0x10;                             // 0x3a23/0x3a26
    g.scratch_38(ax);                                       // 0x3a29
    ax += 0xD0;                                             // 0x3a2c
    g.scratch_3a(ax);                                       // 0x3a2f
    v2_spawn_bounds_scan_13a94(g);                          // 0x3a32 JMP loc_13a94
}

// sub_13a34 (eips 0x3a34..0x3a52): scroll-down spawn band
// (ds:36 = vp_x+0x150; ds:34 = that-0x20; ds:38/3A = vp_y-0x10 .. +0xD0).
void v2_scroll_spawn_down_13a34(GameState& g) {
    uint16_t ax = g.viewport_x() + (uint16_t)(g.eng.view_w + 0x10);  // 0x3a34/0x3a37 (0x150 = W + 0x10)
    g.scratch_36(ax);                                       // 0x3a3a
    ax -= 0x20;                                             // 0x3a3d
    g.scratch_34(ax);                                       // 0x3a40
    ax = g.viewport_y() - 0x10;                             // 0x3a43/0x3a46
    g.scratch_38(ax);                                       // 0x3a49
    ax += 0xD0;                                             // 0x3a4c
    g.scratch_3a(ax);                                       // 0x3a4f
    v2_spawn_bounds_scan_13a94(g);                          // 0x3a52 JMP loc_13a94
}

// loc_13a54 (eips 0x3a54..0x3a72): scroll-right spawn band (JMP-tail of
// sub_1673c; ds:3A = vp_y+0xC0; ds:38 = that-0x20; ds:34/36 = vp_x-0x10..+0x160).
void v2_scroll_spawn_right_13a54(GameState& g) {
    uint16_t ax = g.viewport_y() + 0xC0;                    // 0x3a54/0x3a57
    g.scratch_3a(ax);                                       // 0x3a5a
    ax -= 0x20;                                             // 0x3a5d
    g.scratch_38(ax);                                       // 0x3a60
    ax = g.viewport_x() - 0x10;                             // 0x3a63/0x3a66
    g.scratch_34(ax);                                       // 0x3a69
    ax += (uint16_t)(g.eng.view_w + 0x20);                     // 0x3a6c (0x160 = W + 0x20)
    g.scratch_36(ax);                                       // 0x3a6f
    v2_spawn_bounds_scan_13a94(g);                          // 0x3a72 JMP loc_13a94
}

// loc_13a74 (eips 0x3a74..0x3a92): scroll-left spawn band (JMP-tail of
// sub_1673c; ds:38/3A = vp_y-0x10..+0x20; ds:34/36 = vp_x-0x10..+0x160).
void v2_scroll_spawn_left_13a74(GameState& g) {
    uint16_t ax = g.viewport_y() - 0x10;                    // 0x3a74/0x3a77
    g.scratch_38(ax);                                       // 0x3a7a
    ax += 0x20;                                             // 0x3a7d
    g.scratch_3a(ax);                                       // 0x3a80
    ax = g.viewport_x() - 0x10;                             // 0x3a83/0x3a86
    g.scratch_34(ax);                                       // 0x3a89
    ax += (uint16_t)(g.eng.view_w + 0x20);                     // 0x3a8c (0x160 = W + 0x20)
    g.scratch_36(ax);                                       // 0x3a8f
    v2_spawn_bounds_scan_13a94(g);                          // 0x3a92 jmp $+2 -> loc_13a94
}

// Viewport movers — called from v2_game_loop_post_vm (sub_1064b camera follow)
static void v2_scroll_left_17496(GameState& g, int16_t si_speed) {
    // Scroll left: ds:0x44 = max(ds:0x44 - si_speed, 0)
    if (g.scroll_lock_x()) return; // lock flag
    int16_t ax = (int16_t)g.viewport_x();
    ax -= si_speed;
    if (ax < 0) ax = 0;
    int16_t dx = (int16_t)g.viewport_x() - ax;
    g.viewport_x((uint16_t)ax);
    g.scroll_col((uint16_t)ax >> 3);
    g.scroll_delta_x((uint16_t)dx);
}

static void v2_scroll_right_1746c(GameState& g, int16_t si_speed) {
    // Scroll right: ds:0x44 = min(ds:0x44 + si_speed, ds:0x25A4)
    if (g.scroll_lock_x()) return;
    int16_t ax = (int16_t)g.viewport_x();
    ax += si_speed;
    uint16_t limit = g.scroll_limit_x();
    if ((uint16_t)ax >= limit) ax = (int16_t)limit;
    int16_t dx = ax - (int16_t)g.viewport_x();
    g.viewport_x((uint16_t)ax);
    g.scroll_col((uint16_t)ax >> 3);
    g.scroll_delta_x((uint16_t)dx);
}

static void v2_scroll_up_174e9(GameState& g, int16_t si_speed) {
    // Scroll up: ds:0x46 = max(ds:0x46 - si_speed, 0)
    if (g.scroll_lock_y()) return;
    int16_t ax = (int16_t)g.viewport_y();
    ax -= si_speed;
    if (ax < 0) ax = 0;
    int16_t dx = (int16_t)g.viewport_y() - ax;
    g.viewport_y((uint16_t)ax);
    g.scroll_row((uint16_t)ax >> 3);
    g.scroll_delta_y((uint16_t)dx);
}

static void v2_scroll_down_174bf(GameState& g, int16_t si_speed) {
    // Scroll down: ds:0x46 = min(ds:0x46 + si_speed, ds:0x25A6)
    if (g.scroll_lock_y()) return;
    int16_t ax = (int16_t)g.viewport_y();
    ax += si_speed;
    uint16_t limit = g.scroll_limit_y();
    if ((uint16_t)ax >= limit) ax = (int16_t)limit;
    int16_t dx = ax - (int16_t)g.viewport_y();
    g.viewport_y((uint16_t)ax);
    g.scroll_row((uint16_t)ax >> 3);
    g.scroll_delta_y((uint16_t)dx);
}

// sub_10704 / sub_10753 (orig eips 0x704-0x752 / 0x753-0x7A1): apply the
// pending per-axis scroll amounts through a speed table. X: 0x3D8 (left) wins
// over 0x3DA (right); Y: 0x3DE (up) wins over 0x3DC (down). Speed lookup =
// ds:[amount*2 + table] (0x2B82 for sub_10704, 0x2B80 for sub_10753).
// Consolidated from three inline lambda copies (sub_115d2 zone x2 call sites,
// POST_FLIP1 zone, POST_FLIP2 zone); covered by FNSELFTEST.
static void v2_scroll_apply(GameState& g, uint16_t table_off) {
    uint16_t v = g.scroll_amt_left();
    if (v != 0) v2_scroll_left_17496(g, (int16_t)g.word((uint16_t)(v * 2 + table_off)));
    else {
        v = g.scroll_amt_right();
        if (v != 0) v2_scroll_right_1746c(g, (int16_t)g.word((uint16_t)(v * 2 + table_off)));
    }
    v = g.scroll_amt_up();
    if (v != 0) v2_scroll_up_174e9(g, (int16_t)g.word((uint16_t)(v * 2 + table_off)));
    else {
        v = g.scroll_amt_down();
        if (v != 0) v2_scroll_down_174bf(g, (int16_t)g.word((uint16_t)(v * 2 + table_off)));
    }
}
void v2_scroll_step1_10704(GameState& g) { v2_scroll_apply(g, DS_SCROLL_STEP1_TBL); }
void v2_scroll_step2_10753(GameState& g) { v2_scroll_apply(g, DS_SCROLL_STEP2_TBL); }

// sub_1064b (orig eips 0x64B-0x702): camera follow — compute per-axis scroll
// amounts toward the active viking and move the viewport via the speed table
// at ds:0x2B84.
// FLAG MODEL (same class FNSELFTEST caught in sub_13c0c): every branch here
// is ADD/SUB (16-bit wrap, flags dropped) then SUB + JLE — i.e. the SIGNED
// COMPARE of the last SUB's OPERANDS, while the stored amount is the wrapped
// difference itself. The old code compared the sign of the difference, which
// diverges when the subtraction overflows.
void v2_camera_follow_1064b(GameState& g) {
    g.scroll_delta_x(0); // word_2882E
    g.scroll_delta_y(0); // word_28830
    g.scroll_amt_left(0); // word_288B8
    g.scroll_amt_right(0); // word_288BA
    g.scroll_amt_up(0); // word_288BE
    g.scroll_amt_down(0); // word_288BC

    uint16_t di = g.active_viking(); // active viking

    // X (orig eips 0x66F-0x6B8)
    {
        uint16_t sum = (uint16_t)(g.viewport_x() + (g.eng.view_w / 2 - 0x10));   // the dead zone's left edge: W/2 - 0x10 = 0x90
        uint16_t obj = g.obj_at(di).world_x();
        if ((int16_t)sum > (int16_t)obj) {                 // JLE not taken
            uint16_t amt = (uint16_t)(sum - obj);          // wrapped SUB value
            if ((int16_t)amt >= (int16_t)0x10) amt = 0x10; // CMP si,10h; JL
            g.scroll_amt_left(amt);
            v2_scroll_left_17496(g, (int16_t)g.word((uint16_t)(amt * 2 + DS_SCROLL_AMT_TBL)));
        } else {                                           // loc_10698
            uint16_t diff = (uint16_t)(obj - g.viewport_x());
            if ((int16_t)diff > (int16_t)(g.eng.view_w / 2 + 0x10)) {           // SUB si,0B0h; JLE — the right edge W/2 + 0x10 = 0xB0
                uint16_t amt = (uint16_t)(diff - (g.eng.view_w / 2 + 0x10));
                if ((int16_t)amt >= (int16_t)0x10) amt = 0x10;
                g.scroll_amt_right(amt);
                v2_scroll_right_1746c(g, (int16_t)g.word((uint16_t)(amt * 2 + DS_SCROLL_AMT_TBL)));
            }
        }
    }
    // Y (orig eips 0x6BB-0x702; up/down are tail-jumps into the movers)
    {
        uint16_t sum = (uint16_t)(g.viewport_y() + 0x50);
        uint16_t obj = g.obj_at(di).world_y();
        if ((int16_t)sum > (int16_t)obj) {
            uint16_t amt = (uint16_t)(sum - obj);
            if ((int16_t)amt >= (int16_t)0x10) amt = 0x10;
            g.scroll_amt_up(amt);
            v2_scroll_up_174e9(g, (int16_t)g.word((uint16_t)(amt * 2 + DS_SCROLL_AMT_TBL)));
        } else {
            uint16_t diff = (uint16_t)(obj - g.viewport_y());
            if ((int16_t)diff > (int16_t)0x60) {
                uint16_t amt = (uint16_t)(diff - 0x60);
                if ((int16_t)amt >= (int16_t)0x10) amt = 0x10;
                g.scroll_amt_down(amt);
                v2_scroll_down_174bf(g, (int16_t)g.word((uint16_t)(amt * 2 + DS_SCROLL_AMT_TBL)));
            }
        }
    }
}

// sub_16661 (eips 0x6661..0x66e7): scroll-change tile bands + sprite dirty
// marks. Axis 1: [257F] vs [92EF] — JL: 16e75+166e8, JG: 16f5f+16710.
// Axis 2: [2581] vs [92F1] — JZ: RETN, JL: 17049+loc_16694, JG: 170b9+loc_166bc.
void v2_scroll_tracker_16661(GameState& g) {
    v2_cc_v2_hit(14);   // M1 call-parity CC_16661
    uint16_t ax_y = g.scroll_col();                                   // 0x6661
    uint16_t cx_y = g.scroll_disp_x();                                // 0x6664
    if (ax_y != cx_y) {                                               // 0x666a JZ
        if ((int16_t)ax_y < (int16_t)cx_y) {                          // 0x666c JG
            v2_probe_scroll_mark_left();   // V2_VGAPARITY: the first 200
            v2_vga_scroll_col_left_16e75(g);                          // 0x666e CALL sub_16E75
            v2_mark_dirty_left_166e8(g);                              // 0x6671 CALL sub_166E8
        } else {
            v2_probe_scroll_mark_right();   // V2_VGAPARITY: the first 200
            v2_vga_scroll_col_right_16f5f(g);          // 0x6676 CALL sub_16F5F
            v2_mark_dirty_right_16710(g);              // 0x6679 CALL sub_16710
        }
    }
    uint16_t ax_x = g.scroll_row();                                   // loc_1667c
    uint16_t cx_x = g.scroll_disp_y();                                // 0x667f
    if (ax_x != cx_x) {                                               // 0x6685 JZ -> RETN
        if ((int16_t)ax_x < (int16_t)cx_x) {                          // 0x6687 JG
            v2_probe_scroll_mark_top();   // V2_VGAPARITY: the first 200
            v2_vga_scroll_row_top_17049(g);                           // 0x6689 CALL sub_17049
            v2_mark_dirty_top_16694(g);                               // loc_16694 tail
        } else {
            v2_probe_scroll_mark_bottom();   // V2_VGAPARITY: the first 200
            v2_vga_scroll_row_bottom_170b9(g);         // 0x668e CALL sub_170B9
            v2_mark_dirty_bottom_166bc(g);             // loc_166bc tail
        }
    }
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/camera.inc"
#endif
