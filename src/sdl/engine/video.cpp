// video.cpp — the VGA side: the pages and their tiles, the scroll bands, the sprite engine of seg003, the glyph
// layer, the page flip.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <vector>
#ifndef _WIN32
#endif
#include <SDL2/SDL.h>
#include "engine/video.h"
#include "app/leave.h"
#include "app/locale.h"
#include "app/lvx.h"
#include "debug/probes.h"
#include "engine/camera.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/loop.h"
#include "engine/memory.h"
#include "engine/startup.h"  // v2_port_fatal: the divide error of sub_1E0C7
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file
#include "engine/watch.h"
#include "engine/tile_words.h"
#include "engine/words.h"
#include "render.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_coop.h"   // UX stage 8: per-player input words / active vikings (inert with one player)
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"

// sub_1686f (seg000): VGA mode restore on exit. Verified with seg000 lines 15588-15597.
// The original calls it at the fatal exit (sub_10dba 0DCF) and at the quit to DOS (loc_10e35 0E7A); the port's
// quit sites reach it through v2_quit_to_dos_10e35. DS write: [92FF]=0 if [9300]!=FF.
void v2_vga_mode_restore_1686f(GameState& g) {
    uint8_t al = g.vga_mode_byte_b();                                    // MOV al, ds:9300h
    if (al == 0xFF) return;                                              // CMP al, FFh; JZ ret
    // MOV ah, 0
    // INT 10h — VIDEO SET MODE — commented
    g.vga_page_flag_b(0);                                                       // MOV byte ptr ds:92FFh, 0
}

// The developers' prints on a second screen — a monochrome card's text page at B000:0000, two bytes a character: its code
// and its attribute, for the sixteen digits as the table at ds:931Fh has them. Nothing in the program calls either of the two
// or their far entries (7333h call sub_172D3 / retf, 73C3h call sub_17337 / retf). The page is no memory the far walk models:
// in a game what is stored there would be lost, and the log would say so.
//
// sub_172d3 (seg000): the word in ax as four digits from offset dx on; every register is given back.
void v2_mono_digits_172d3(GameState& g, uint16_t ax, uint16_t dx) {
    uint16_t di = dx;                                                              // 72D9 mov di, dx
    for (int i = 0; i < 4; i++) {                                                  // 72DF, 72F3, 7307, 731B: the body four times
        ax = (uint16_t)(ax << 4 | ax >> 12);                                       // rol ax, 4
        const uint16_t bx = (uint16_t)((ax & 0x000F) << 1);                        // mov bx, 0Fh / and bx, ax / shl bx, 1
        v2_far_put16(0xB000, di, g.word((uint16_t)(bx + DS_MONO_DIGITS)), g);      // mov cx, [bx-6CE1h] / mov es:[di], cx
        di += 2;                                                                   // add di, 2
    }
}

// sub_17337 (seg000): the word in ax as four digits where the print's own cursor stands, ds:9343h, and four spaces behind
// them; the cursor goes on by ten — the digits and the first of the spaces — and from C80h on back to 14Ah.
void v2_mono_print_17337(GameState& g, uint16_t ax) {
    const auto digit = [&]() {
        ax = (uint16_t)(ax << 4 | ax >> 12);                                       // rol ax, 4
        return g.word((uint16_t)(((ax & 0x000F) << 1) + DS_MONO_DIGITS));          // mov bx, 0Fh / and bx, ax / shl bx, 1 / mov cx, [bx-6CE1h]
    };
    const uint16_t si = g.word(DS_MONO_CURSOR);                                    // 734E mov si, ds:9343h
    v2_far_put16(0xB000, si, digit(), g);                                          // 7356 mov es:[si], cx
    v2_far_put16(0xB000, (uint16_t)(si + 0x2), digit(), g);                        // 7367
    v2_far_put16(0xB000, (uint16_t)(si + 0x4), digit(), g);                        // 7379
    const uint16_t space = g.word(DS_MONO_SPACE);                                  // 737D mov cx, ds:933Fh
    for (uint16_t at = 0x6; at <= 0xE; at += 2) v2_far_put16(0xB000, (uint16_t)(si + at), space, g);   // 7381 .. 7391
    v2_far_put16(0xB000, (uint16_t)(si + 0x6), digit(), g);                        // 73A3: over the first of them
    g.word(DS_MONO_CURSOR, (uint16_t)(g.word(DS_MONO_CURSOR) + 0x0A));             // 73A7 add word ptr ds:9343h, 0Ah
    if ((int16_t)g.word(DS_MONO_CURSOR) >= 0x0C80) g.word(DS_MONO_CURSOR, 0x014A); // 73AC cmp / 73B2 jl / 73B4
}

// sub_1689e (seg000): VGA tile draw. Verified with seg000 lines 228-287.
// Reads tile data from ds:0x2E5F segment (64 bytes: 4 planes × 8 words × 2 bytes).
// si = tile_word: bit 4 (10h) = horizontal flip, bit 5 (20h) = vertical flip, both (30h) = both.
//                 bits 15-6 = tile_index * 64 (data offset in tile GFX segment).
// di = VGA destination offset. es = 0xA000.
// For each of 4 planes: OUT(0x3C4, plane_mask); 8 × MOV word to VGA at row offsets 0,0x56,0xAC,...
// VGA pitch = 0x56 (86 bytes per row in Mode X).
// No DS writes. Pure VGA pixel copy.
[[maybe_unused]] static void v2_tile_blit_1689e(GameState& /*g*/, uint16_t /*si_tile*/, uint16_t /*di_vga*/) {
    // Input: si = tile word (bits 5-4=flip, bits 15-6=data_offset), di = VGA dest offset.
    // Tile data: 64 bytes from ds:0x2E5F segment: 4 planes x 16 bytes (8 rows x 2 bytes/row).
    // VGA pitch = 0x56 (86 bytes). Row offsets: 0, 0x56, 0xAC, 0x102, 0x158, 0x1AE, 0x204, 0x25A.
    //
    // uint16_t flip = si_tile & 0x30;
    // uint16_t data_off = si_tile & 0xFFC0;
    // ds = ds:0x2E5F;  // tile GFX segment
    // es = 0xA000;     // VGA
    //
    // Flip dispatch (si & 0x30) — `test si, 30h / jz loc_168BD`; `test si, 20h / jnz` over `jmp loc_169DE`;
    // `test si, 10h / jnz` over `jmp loc_16B3F`; `jmp loc_16C60`:
    //   0x00 (loc_168BD): normal - no flip
    //     For each plane P = {0x0102, 0x0202, 0x0402, 0x0802}:
    //       OUT(0x3C4, P);           // select VGA plane
    //       src = data_off + plane_offset;  // plane 0: +0, plane 1: +0x10, plane 2: +0x20, plane 3: +0x30
    //       for (r = 0; r < 8; r++):
    //         es:[di + r*0x56] = ds:[src + r*2];  // write 1 word (2 bytes) per row
    //
    //   0x10 (loc_169DE): hflip - the planes in reverse and the bytes swapped
    //     The source's four blocks, in their order, go to the planes P = {0x0802, 0x0402, 0x0202, 0x0102}, each
    //     word through XCHG ah,al:
    //       ax = ds:[src + r*2]; XCHG ah,al; es:[di + r*0x56] = ax;
    //
    //   0x20 (loc_16B3F): vflip - rows reversed
    //     Same as normal but the rows are stored bottom-to-top:
    //       es:[di + (7-r)*0x56] = ds:[src + r*2];
    //
    //   0x30 (loc_16C60): hflip+vflip - both
    //     The planes in reverse, the bytes swapped, the rows bottom-to-top.
    //
    // POP dx, bx, es, ds; RETN
}

// sub_16dc1 (seg000): VGA tile ROW render. Verified with seg000 lines 14348-14366.
// Loop cx=0x2B (43 tiles). Each: si=fs:[bx], call sub_1689e(si, di), bx+=2, di+=2.
// Renders one horizontal row of 43 tiles to VGA page.
// No DS writes. Pure VGA rendering.
// sub_1689e: render ONE tile (tile_word: bits 15:6 = gfx offset, bit4 hflip,
// bit5 vflip) into the shadow VGA at byte address di. Address layout is the
// verified v2_draw_tiles pixel mapping in VGA-address form: 8 rows × 2 bytes,
// row pitch 0x56; byte0 plane p = pixel x=p (b0 of plane p), byte1 plane p =
// pixel x=4+p (b1); hflip swaps bytes and mirrors planes (3−p); vflip mirrors
// the source row.
void v2_vga_tile_1689e(GameState& g, uint16_t tile_word, uint16_t di_vga) {
    const RenderWord cell{tile_word};
    uint16_t tg_seg = g.seg_tilegfx();
    if (!tg_seg) return;
    uint8_t held[64];
    const uint8_t* tile = v2_far_read(tg_seg, cell.image(), sizeof held, held, g);   // behind the block's end too (engine/memory.h)
    g.eng.video.bg_writer = true;   // the background VGA (v2_render_funcs.h): a tile paint reaches the background plane
    const bool hflip = cell.hflip(), vflip = cell.vflip();
    for (int row = 0; row < 8; row++) {
        int src_row = vflip ? (7 - row) : row;
        uint16_t a0 = (uint16_t)(di_vga + row * 0x56);
        for (int plane = 0; plane < 4; plane++) {
            uint8_t b0 = tile[plane * 16 + src_row * 2];
            uint8_t b1 = tile[plane * 16 + src_row * 2 + 1];
            if (!hflip) {
                v2_vga_glyph_px(a0,               (uint32_t)plane, b0);
                v2_vga_glyph_px((uint16_t)(a0+1), (uint32_t)plane, b1);
            } else {
                v2_vga_glyph_px((uint16_t)(a0+1), (uint32_t)(3 - plane), b0);
                v2_vga_glyph_px(a0,               (uint32_t)(3 - plane), b1);
            }
        }
    }
    g.eng.video.bg_writer = false;
}
// Shadow-VGA mirror of seg003 sub_1C8F1's DRAW half. The orig scans
// the visible 25x43 FS window; a word with bit0 (dirty request) gets bit0
// cleared (the DS/FS side of that lives in v2_dirty_tile_scan_1c8f1), and
// if bit3 (door/masked visible) is ALSO set the tile is repainted through
// the masked jpt_1c9b1 engine onto the SHOWN page ([92F9] row LUT
// [-0x7608] + (col*2+8)&0xFFFE). This mirror reads the FRESH flags, so it
// must run BEFORE the clearing scan — exactly like the orig draw happens
// inside the same pass that clears. Geometry line-verified against seg003
// 0E25:00C1-0x14D; pixel math shared with v2_render_tile_masked.
// (resolved) A separate v2_vga_flagged_1C8F1 mirror used to live here.
// It re-derived the whole 1C8F1 draw pass as a read-only sweep over the
// window BEFORE the bit0 clears — wrong: the orig interleaves AND fs:[di],ax
// per word inside the ONE scan, so on overlapping windows (unit seed had
// [25DC]=0 → every "row" rescans the same 43 words) it painted rows the
// oracle never draws. The exact mirror is v2_dirty_tile_scan_1c8f1 below
// (scan + per-word clear + v2_masked_tile_1c939 draw leg) — the unit's
// db-vs-vga channel now verifies THAT path directly.

static void v2_tile_row_16dc1(GameState& g, uint16_t bx_fs, uint16_t /*unused*/) {
    // Verified with seg000 lines 14410-14428 (eip 0x6DC1..0x6DD8).
    // PUSH bx, cx, di; MOV cx, 0x2B;
    // loc_16DC7: MOV si, fs:[bx]; CALL sub_1689e; ADD bx,2; ADD di,2; LOOP.
    // di on entry = the freshly computed ds:930B (DRAW page row base + column) —
    // the caller (16DED mirror) stores it right before this call.
    uint16_t di_vga = g.page_vga_2();
    const V2Seg fs(g, g.eng.mem.reg_fs);
    for (int c = 0; c < 0x2B; c++) {
        uint16_t moff = (uint16_t)(bx_fs + c * 2);
        const uint16_t tw = fs.word(moff);
        v2_vga_tile_1689e(g, tw, (uint16_t)(di_vga + c * 2));
        v2_page_tile_set_all(moff, tw);   // the page lists (v2_render_funcs.h): the word every page now shows there
    }
    // The page lists (v2_render_funcs.h): the row's 43 cells are tiles again on the draw page
    // and, through sub_171DC right after, on the other two. On a wide level the row has
    // the view's columns (engine/camera.h v2_erase_cols): the cells of its wing are fresh tiles
    // as well — no record of a sprite drawn there on an earlier visit of the camera survives
    // the row's entry into the view (the page's own word stays unpainted there: the
    // composition shows the map's tile for a wing cell).
    v2_page_lists_erase_cells_all(bx_fs, v2_erase_cols(g), 2, "16DC1");
}

// sub_171dc (seg000): VGA page copy for COLUMN tiles. Verified with seg000 lines 14709+.
// Similar structure to sub_1712b but for column (horizontal) rendering.
// OUT(0x3C4, 0x0F02); OUT(0x3CE, 0x0008);
// Copies tile column between VGA pages using ds:930D/930F/930B offsets.
// No DS writes.
static void v2_page_copy_col_171dc(GameState& g) {
    // Verified with seg000 lines 16580-16178 (eip 0x71DC..0x721A).
    // PUSH es, cx, dx;
    // OUT(0x3C4, 0x0F02);            // EGA sequencer: enable all 4 planes — no-op here
    // OUT(0x3CE, 0x0008);            // EGA graphics: bit mask (latch copy) — no-op here
    // MOV si, ds:930B;               // source VGA row (DRAW page, drawn by 16DC1)
    // MOV di, ds:930D;               // dest VGA row (SHOWN page)
    // MOV dx, ds:930F;               // dest VGA row (BG page)
    // MOV cx, 0x2B0;  REP MOVSB;     // 0x2B0 bytes = 8 scanlines × 0x56
    // MOV di, dx; MOV cx, 0x2B0; REP MOVSB;
    // OUT(0x3CE, 0xFF08);            // reset bit mask — no-op
    // shadow-VGA: replay both copies into the shadow VGA (4 planes, latch semantics).
    {
        uint16_t src = g.page_vga_2();
        v2_vga_copy_span(g.page_vga_3(), src, 0x2B0);
        v2_vga_copy_span(g.page_vga_1(), src, 0x2B0);
    }
}

// sub_16dd9 (seg000): VGA tile COLUMN render. Verified with seg000 lines 14367-14377.
// Loop cx=0x19 (25 rows). Each: si=fs:[bx], call sub_1689e(si, di),
//   bx += ds:0x8F6C (FS page stride), di += 0x2B0 (VGA pitch * 8 rows).
// Renders one vertical column of 25 tiles to VGA page.
// No DS writes.
static void v2_tile_col_16dd9(GameState& g, uint16_t bx_fs) {
    // Verified with seg000 lines 16118-16126 (eip 0x6DD9..0x6DEC).
    // MOV cx, 0x19; loc_16DDC: MOV si, fs:[bx]; CALL sub_1689e;
    // ADD bx, ds:8F6C (map row stride); ADD di, 0x2B0; LOOP.
    // di on entry = ds:9315 (the freshly computed DRAW-page column base — the
    // band mirror stores it in DS_PAGE_COPY_SRC1 right before this call).
    uint16_t di_vga = g.page_copy_src1();
    uint16_t stride = g.fs_page_stride();
    // The page lists (v2_render_funcs.h): the column's 25 cells are tiles again on the draw page
    // and, through sub_1712B right after, on the other two — 30 on an LVX_TALL224 level
    // (app/lvx.h v2_erase_rows; the VGA paint below keeps to the page's 25 rows).
    v2_page_lists_erase_cells_all(bx_fs, v2_erase_rows(), stride, "16DD9");
    const V2Seg fs(g, g.eng.mem.reg_fs);
    for (int r = 0; r < 0x19; r++) {
        const uint16_t tw = fs.word(bx_fs);
        v2_vga_tile_1689e(g, tw, di_vga);
        v2_page_tile_set_all(bx_fs, tw);   // the page lists (v2_render_funcs.h): the word every page now shows there
        bx_fs = (uint16_t)(bx_fs + stride);
        di_vga = (uint16_t)(di_vga + 0x2B0);
    }
}

// sub_1712b (seg000): VGA page copy for ROW tiles. Verified with seg000 lines 119-182.
// Copies rendered tile row from source VGA page to other pages.
// OUT(0x3C4, 0x0F02); OUT(0x3CE, 0x0008);
// 3 copy phases using ds:9315/9317/9311/9312/9319/931B/9313/9314/931D tracking vars:
//   Phase 1: si=ds:9315, di=ds:9317, cx=ds:9311 → copy cx rows, 2 bytes/row, stride 0x56
//   Phase 2: si+=bx, di=ds:9319, cx=ds:9312 → copy remainder to page 2
//   Phase 3: si=ds:9315, di=ds:931B, cx=ds:9313 → copy to page 3
//            then ds:931D for ds:9314 remainder
// OUT(0x3CE, 0xFF08); // reset bit mask
// No DS writes.
static void v2_page_copy_row_1712b(GameState& g) {
    // Exact replica of seg000 eips 0x712B..0x71DB (redraw_tilemap): copies the
    // freshly drawn tile COLUMN (2 bytes wide × N rows, row pitch 0x56) from the
    // DRAW page onto the other two pages, split at the page-block seam:
    //   Phase 1: si=[9315], di=[9317], cl=[9311] rows: copy 2 bytes, bx += 0x56
    //   Phase 2: cl=[9312]; if non-zero: si += bx (continue source), di=[9319]
    //   Phase 3: si=[9315] afresh, di=[931B], cl=[9313]
    //   Phase 4: cl=[9314]; if non-zero: si += bx, di=[931D]
    // M2C PORT QUIRK (parity target!): the port's inline drawBuffer hooks for
    // these column-copy loops iterate `for (i = 0; i <= cx; i++)` — ONE MORE
    // row than the DOS `LOOP cx`. The visible-window extraction never reads
    // the extra row (it lands past the page blocks, e.g. 0xE828), but byte
    // parity with THIS binary requires replicating cl+1. (Measured: real
    // writes at 931B_base + 8·0x56 with cl=8 — exactly the i==cx row.)
    // The real per-row copy order also matters for overlapping phases: the
    // hook copies row i fully before row i+1 — our span copy per row matches.
    uint16_t si = g.page_copy_src1();
    uint16_t di = g.page_copy_dst1();
    uint16_t bx = 0;
    uint16_t cl = g.page_split_1a_b();
    for (uint16_t r = 0; r <= cl; r++) {          // port-quirk: <=
        v2_vga_copy_span((uint16_t)(di + bx), (uint16_t)(si + bx), 2);
        if (r < cl) bx += 0x56;                    // bx after loop = cl*0x56 (orig LOOP semantics)
    }
    cl = g.page_split_1b_b();
    if (cl) {
        si = (uint16_t)(si + bx);
        di = g.page_copy_src2();
        bx = 0;
        for (uint16_t r = 0; r <= cl; r++) {      // port-quirk: <=
            v2_vga_copy_span((uint16_t)(di + bx), (uint16_t)(si + bx), 2);
            if (r < cl) bx += 0x56;
        }
    }
    si = g.page_copy_src1();
    di = g.page_copy_dst2();
    bx = 0;
    cl = g.page_split_2a_b();
    for (uint16_t r = 0; r <= cl; r++) {          // port-quirk: <=
        v2_vga_copy_span((uint16_t)(di + bx), (uint16_t)(si + bx), 2);
        if (r < cl) bx += 0x56;
    }
    cl = g.page_split_2b_b();
    if (cl) {
        si = (uint16_t)(si + bx);
        di = g.page_copy_src3();
        bx = 0;
        for (uint16_t r = 0; r <= cl; r++) {      // port-quirk: <=
            v2_vga_copy_span((uint16_t)(di + bx), (uint16_t)(si + bx), 2);
            if (r < cl) bx += 0x56;
        }
    }
}

// sub_1E16D (seg003): VGA glyph pixel render. Verified with seg003 lines 3116-3142.
// Computes glyph data offset: si = (si_glyph * 8 + si_glyph) * 8 → si*72.
//   Then ADD si, 0x687E (glyph table base in seg003 code segment).
// Writes to cs:word_1C830=0xFF, cs:word_1C834=0, cs:word_1C832=0, cs:byte_1C83A=4.
// Then JMP loc_1CF39 → complex glyph rendering dispatch (switch on glyph pixel pattern).
// Each dispatch path: OUT(0x3C4, plane); writes to es:0xA000 via indexed addressing.
// All writes go to VGA (es) and cs temporaries — NO DS writes.
//
// Verified with seg003 lines 3116-3142 (eip 0x193D..0x1966).
// Renders one glyph (72 bytes: 8 strips x 9 bytes) to VGA.
//
// Glyph data offset computation:
//   si = si_glyph;
//   si <<= 3;                    // SHL si, 3
//   bx = si;                     // save si*8
//   si <<= 3;                    // SHL si, 3 (now si = original * 64)
//   si += bx;                    // si = original * 72 (9 bytes/strip x 8 strips)
//   si += 0x687E;                // glyph data table base in seg003 code segment
//
// VGA setup:
//   cs:word_1C830 = 0xFFFF;      // full mask (no clipping)
//   cs:word_1C834 = 0;           // no vertical clip
//   cs:word_1C832 = 0;           // no horizontal clip
//   cs:byte_1C83A = 4;           // 4 strips per plane pass
//
// JMP loc_1CF39: glyph pixel render dispatcher.
// For each of 8 strips (4 per plane pass x 2 passes):
//   mask = cs:[si]; si++;         // 1 mask byte: bits 7-0 control 8 pixel columns
//   data[0..7] = cs:[si..si+7]; si += 8;  // 8 data bytes
//   For each set bit N in mask (7 downto 0):
//     OUT(0x3C4, plane_for_column_N);  // select VGA write plane
//     es:[di + col_offset] = data[N];  // write pixel byte to VGA
//   di += 0x56;                  // advance to next VGA scanline
//
// All writes to es:0xA000 (VGA) and cs temporaries. NO DS/FS writes.
static void v2_glyph_draw_1e16d(GameState& g, uint16_t si_glyph, uint16_t di_vga) {
    // shadow-VGA: replay the orig glyph render into the shadow VGA at the EXACT
    // orig address stream. Glyph data: ds:0x687E + idx*72 (mask at [si-1] =
    // 0x687D+…); 8 strips of (1 mask + 8 data); strips pair into 4 plane
    // passes × 2 halves; each mask bit b lights pixel (x=bit_dx+plane,
    // y=bit_dy) of the 8x8 cell; VGA bytes: addr = di + y*0x56 + (bit_dx>>2),
    // plane pass order 0..3, strip halves at di and di+0x158 (4 rows down).
    {
        static const int bit_dx[8] = {0,4,0,4,0,4,0,4};
        static const int bit_dy[8] = {0,0,1,1,2,2,3,3};
        uint8_t cell[72];
        const uint8_t* glyph = v2_glyph_bytes(g, si_glyph, cell);   // UX6: the language page for its codes
        for (int plane = 0; plane < 4; plane++) {
            for (int strip = 0; strip < 2; strip++) {
                uint8_t mask = glyph[0];
                const uint8_t* data = glyph + 1;
                if (mask) {
                    for (int b = 0; b < 8; b++) {
                        if (!(mask & (0x80 >> b))) continue;
                        uint32_t addr = (uint16_t)(di_vga
                                       + (strip * 4 + bit_dy[b]) * 0x56
                                       + (bit_dx[b] >> 2));
                        v2_vga_glyph_px(addr, (uint32_t)plane, data[b]);
                    }
                }
                glyph += 9;
            }
        }
    }
}

// sub_1C939 / loc_1C939 (seg003): VGA flagged tile render with mask.
// Verified with seg003 lines 65-102.
// Called from sub_1C8F1 when fs:[di] has bit 3 set.
// Reads: si=fs:[di] (tile word), computes VGA position from bx (row), cx (col),
//   ds:0x2581/0x257F (scroll), ds:0x92F9 (page offset), [di-0x7608] (VGA row base).
// Reads tile data from ds:0x2E5F (tile GFX segment), mask from gs=ds:0x2E61.
// Renders masked tile: gs:[ecx] = mask byte, dispatches by jpt_1C9B1 to render with mask.
// Flip dispatch: si & 0x30 → 4 paths (normal/hflip/vflip/both).
// Each path: OUT(0x3C4, plane_mask); read tile+mask, write to es:0xA000 with masking.
// No DS writes.
// shadow-VGA masked-tile core, all four flip variants (seg003 eips 0x109..0x540).
// masks: 8 bytes at maskseg[2E61]:[(tile&FFC0)>>3]; data: 64 bytes at
// gfxseg[2E5F]:[tile&FFC0]. Portion k (0..7) = (plane k>>1, strip k&1); the
// jpt_1C9B1 bit layout is the SAME verified glyph core (bit b → row bit_dy,
// byte bit_dx>>2, val data[b]). Flip variants (read from the 1CA91/1CB87
// cascades): hflip → OUT planes 3..0 (write plane = 3−(k>>1)) + byte swap;
// vflip → strips bottom-first (+0x158 first) + rows mirrored (3−bit_dy).
static void v2_vga_masked_tile(GameState& g, uint16_t tile_word, uint16_t di_vga) {
    uint16_t mseg = g.seg_gs();
    uint16_t tseg = g.seg_tilegfx();
    if (!mseg || !tseg) return;
    const RenderWord cell{tile_word};
    uint8_t held[64], held_mask[8];
    const uint8_t* const tb = v2_far_read(tseg, cell.image(), sizeof held, held, g);          // ds:2E5Fh:image, 64 bytes
    const uint8_t* const mb = v2_far_read(mseg, cell.mask(), sizeof held_mask, held_mask, g);  // ds:2E61h:image/8, 8 bytes
    const bool hflip = cell.hflip(), vflip = cell.vflip();
    static const int bit_dx[8] = {0,4,0,4,0,4,0,4};
    static const int bit_dy[8] = {0,0,1,1,2,2,3,3};
    for (int k = 0; k < 8; k++) {
        uint8_t mask = mb[k];
        if (!mask) continue;
        const uint8_t* data = tb + k * 8;
        int p  = k >> 1;             // data plane
        int st = k & 1;              // strip (0=rows 0-3, 1=rows 4-7)
        for (int b = 0; b < 8; b++) {
            if (!(mask & (0x80 >> b))) continue;
            int dy = bit_dy[b];
            int row = st * 4 + dy;
            int xpx = bit_dx[b] + p;            // source pixel column
            if (vflip) row = 7 - row;
            int wr_plane, wr_byte;
            if (!hflip) { wr_plane = p;     wr_byte = bit_dx[b] >> 2; }
            else        { wr_plane = 3 - p; wr_byte = 1 - (bit_dx[b] >> 2); }
            (void)xpx;
            v2_vga_glyph_px((uint16_t)(di_vga + row * 0x56 + wr_byte),
                            (uint32_t)wr_plane, data[b]);
        }
    }
}
// Verified with seg003 lines 65-310 (eip 0x0109..0x0540).
// Renders flagged/animated tile with transparency mask to VGA.
// Called from sub_1C8F1 when fs:[di] has bit 3 set.
//
// VGA address computation:
//   row = 0x19 - bx + ds:0x2581;  // tile row in scroll coords
//   col = 0x2B - cx + ds:0x257F;  // tile col in scroll coords
//   page_row = row*2 + ds:0x92F9; // page-relative row index
//   vga_base = ds:[page_row - 0x7608]; // VGA row base from lookup table
//   di = vga_base + col*2 + 8;    // VGA destination offset
//
// Segment setup:
//   gs = ds:0x2E61;               // tile mask segment
//   ds = ds:0x2E5F;               // tile GFX segment
//   es = 0xA000;                  // VGA
//   ecx = (si & 0xFFC0) >> 3;    // mask data offset (same tile index, mask table)
//
// Flip dispatch (si & 0x30):
//   0x00 (loc_1C99B): normal
//     For each plane P = {0x0102, 0x0202, 0x0402, 0x0802}:
//       OUT(0x3C4, P);
//       mask = gs:[ecx + plane_offset];  // 1-byte transparency mask per plane
//       Dispatch by mask value (jpt_1C9B1, 256-entry jump table):
//         For each set bit in mask: es:[di + row*0x56] = ds:[tile_off + row*2]
//         For each clear bit: skip (transparent, leave existing VGA pixel)
//   0x10 (loc_1CA91): hflip — OUT planes 0x0802 .. 0x0102, the handlers of the table at cs:1B70h
//   0x20 (loc_1CB87): vflip — the lower strip first (di + 0x158), the handlers of the table at cs:1D70h
//   0x30 (loc_1CC81): hflip+vflip — both, the handlers of the table at cs:1F70h
//   (`test si, 30h / jz loc_1C99B`; `test si, 20h / jz loc_1CA91`; `test si, 10h / jz loc_1CB87`;
//   `jmp loc_1CC81`)
//
// POP ds, es; RETF
// All writes to VGA (es:0xA000). NO DS/FS writes.
static void v2_masked_tile_1c939(GameState& g, uint16_t fs_val, uint16_t row_vis, uint16_t col_vis) {
    // shadow-VGA: VGA address per orig loc_1C939 (eips 0x110..0x137):
    //   di = LUT[(row_vis+2581)*2 + 92F9 − 0x7608] + (((col_vis+257F)*2)+8)&~1
    uint16_t rw = (uint16_t)(row_vis + g.scroll_row());
    uint16_t cw = (uint16_t)(col_vis + g.scroll_col());
    uint16_t idx = (uint16_t)(rw * 2 + g.page_shown());
    uint16_t base = g.word((uint16_t)(idx - 0x7608));
    uint16_t di_vga = (uint16_t)(base + (uint16_t)(((uint16_t)(cw * 2 + 8)) & 0xFFFE));
    v2_vga_masked_tile(g, fs_val, di_vga);
}

// If bit 3 also set: render flagged tile to VGA — VGA only, skipped for v2.
// DS reads: ds:0x2581, ds:0x257F, ds:0x25DC, ds:[di-0x7098].
// FS writes: AND fs:[di], ax (clears dirty flag bit 0).
void v2_dirty_tile_scan_1c8f1(GameState& g, uint16_t ax_mask) {
    v2_cc_v2_hit(11);   // M1 call-parity CC_1C8F1
    uint16_t cx = (uint16_t)v2_erase_cols(g);                         // MOV cx, 2Bh (columns; the view's columns on a wide level — engine/camera.h v2_erase_cols)
    uint16_t bx = (g.eng.view_h == 0xB0) ? 0x19 : 0x1E;            // MOV bx, 19h (rows: the 200-line page; 30 for the 240-line page of an LVX_TALL224 level)
    // line 36-40: di = row_offset_table[ds:0x2581] + ds:0x257F, scaled
    uint16_t di_base = g.scroll_row();                                // MOV di, ds:2581h
    di_base <<= 1;                                                    // SHL di, 1
    di_base = g.word((uint16_t)(di_base - LUT_ROW_BASE));             // MOV di, [di-7098h]
    di_base += g.scroll_col();                                        // ADD di, ds:257Fh
    di_base <<= 1;                                                    // SHL di, 1
    // line 41-43: bp = ds:0x25DC * 4 - 0x56 (row skip: the map row's words minus the columns scanned)
    uint16_t bp = g.map_bp();                         // MOV bp, ds:25DCh
    bp <<= 2;                                                        // SHL bp, 2
    bp -= (uint16_t)(cx * 2);                                         // SUB bp, 56h (2 bytes per column scanned)

    uint16_t di = di_base;
    const V2Seg fs(g, g.eng.mem.reg_fs);
    for (uint16_t row = 0; row < bx; row++) {                       // outer loop (rows)
        for (uint16_t col = 0; col < cx; col++) {                   // inner loop (columns)
            {
                const RenderWord cell{fs.word(di)};
                // line 46-49: TEST fs:[di], 9; JZ skip; TEST fs:[di], 1; JZ skip
                if ((cell.w & (RenderWord::FRONT | RenderWord::MARK)) && cell.marked()) {
                    // line 50: AND fs:[di], ax (clear the mark)
                    fs.word(di, cell.w & ax_mask);
                    // line 51-52: TEST fs:[di], 8; JNZ loc_1C939 — the orig
                    // TESTs (and later MOV si, fs:[di]) read the word AFTER
                    // the AND, so the draw leg gets the post-AND value.
                    const RenderWord post{(uint16_t)(cell.w & ax_mask)};
                    if (post.front()) {
                        if (col < 0x2B && row < 0x19) v2_masked_tile_1c939(g, post.w, row, col);  // VGA flagged tile render (a wing cell, a row below 200 px of a TALL224 page has no VGA address)
                        // The page lists (v2_render_funcs.h): this repaint is a command of page [92F9]
                        v2_page_list_fgtile(g.page_shown(), (int16_t)((g.scroll_col() + col) * 8), (int16_t)((g.scroll_row() + row) * 8), post.w);
                    }
                }
            }
            di += 2;                                                  // ADD di, 2
        }
        di += bp;                                                     // ADD di, bp (skip to next row)
    }
    // OUT(0x3CE, 0xFF08); OUT(0x3C4, 0x0F02); — VGA register cleanup, commented for v2
}

// sub_1CD7D / sub_1CD7B (seg003): set dirty flags in fs for sprite tile rectangle.
// Original: seg003 lines 607-682 (eip 0x054B..0x05BE).
// sub_1CD7B: entry with bp=si (small sprites). sub_1CD7D: entry with bp from caller (large sprites, bp=5).
// Takes: cx=X pixel, dx=Y pixel, si=height tiles, bp=width tiles.
// Clips against viewport (ds:0x9168, ds:0x916A).
// For each tile in clipped rect: OR fs:[si_off], 3.
// Also renders to VGA (sub_1C8F1 style) — VGA part skipped for v2.
static void v2_sprite_draw_1cd7d(GameState& g, int16_t cx_x, int16_t dx_y, int16_t si_h, int16_t bp_w) {
    v2_cc_v2_hit(12);   // M1 call-parity CC_1CD7D
    // line 615-619: if !(cx & 7) → DEC bp                          ; TEST cx, 7; JNZ; DEC bp
    if (!(cx_x & 7)) bp_w--;
    // line 622-624: if !(dx & 7) → DEC si                          ; TEST dx, 7; JNZ; DEC si
    if (!(dx_y & 7)) si_h--;
    // line 627-628: SAR cx, 3; SAR dx, 3                           ; convert to tile coords (signed!)
    cx_x >>= 3;
    dx_y >>= 3;
    // line 629-630: ax = si; si = 0                                ; ax=visible height, si=fs offset
    int16_t ax_h = si_h;
    int16_t si_off = 0;

    // X bounds check
    // line 631-634: OR cx, cx; JNS loc_1CDA0                       ; if cx >= 0 → check right bound
    if (cx_x < 0) {
        bp_w += cx_x;                                                // ADD bp, cx
        if (bp_w <= 0) return;                                      // JLE locret_1CDEE
    } else {
        // line 638-644: check right bound
        si_off += cx_x;                                              // ADD si, cx
        if (cx_x >= (int16_t)g.clip_limit_x()) return;               // CMP cx, ds:9168h; JGE return
        int16_t overflow = cx_x + bp_w - (int16_t)g.clip_limit_x();
        if (overflow > 0) bp_w -= overflow;                          // SUB bp, cx (clip right)
    }

    // Y bounds check
    // line 647-651: OR dx, dx; JNS loc_1CDBC
    if (dx_y < 0) {
        ax_h += dx_y;                                                // ADD ax, dx
        if (ax_h <= 0) return;                                      // JLE return
    } else {
        // line 654-662: check bottom bound
        if (dx_y >= (int16_t)g.clip_limit_y()) return;     // CMP dx, ds:916Ah; JGE return
        // line 656-658: si += row_offset_table[dx]
        uint16_t bx = (uint16_t)dx_y << 1;
        si_off += (int16_t)g.word((uint16_t)(bx - LUT_ROW_BASE));  // ADD si, [bx-7098h]
        // line 659-662: clip bottom
        int16_t overflow = dx_y + ax_h - (int16_t)g.clip_limit_y();
        if (overflow > 0) ax_h -= overflow;                          // SUB ax, dx
    }

    // line 665-668: compute skip and convert to word offsets
    int16_t dx_skip = ((int16_t)g.clip_limit_x() - bp_w) * 2;        // (vw - bp) * 2
    si_off *= 2;                                                     // SHL si, 1
    v2_probe_dirty_rect(cx_x, dx_y, si_off, bp_w, ax_h, dx_skip);   // the first five rectangles at 5580h..5590h

    // line 670-679: mark dirty flags. Both counters are stepped behind the body (LOOP, DEC ax / JNZ): a width of 0 —
    // a sprite of less than eight strips on a tile's edge — is 65536 columns, the whole segment.
    const V2Seg fs(g, g.eng.mem.reg_fs);
    do {                                                             // loc_1CDDE
        uint16_t cols_left = (uint16_t)bp_w;                          // MOV cx, bp
        do {                                                         // loc_1CDE0
            const uint16_t si = (uint16_t)si_off;
            fs.word(si, fs.word(si) | RenderWord::MARK | RenderWord::BG_MARK);   // OR fs:[si], 3
            si_off += 2;                                              // ADD si, 2
        } while (--cols_left != 0);                                   // LOOP loc_1CDE0
        si_off += dx_skip;                                           // ADD si, dx
    } while (--ax_h != 0);                                           // DEC ax / JNZ loc_1CDDE
}

// sub_1E0C7 (seg003): UI glyph rendering. Full replica with commented VGA writes.
// Original: seg003 lines 3037-3115 (eip 0x1897..0x193C).
// DS reads: 0x956B (glyph dirty flag), 0x25CF (HUD mode), 0x98DC (throttle),
//           0x956C (glyph buffer, 0x370 bytes), 0x257F (col scroll), 0x2581 (row scroll),
//           0x92F9 (page offset), ds:[di-0x7098] (row offset table), ds:[di-0x7608] (VGA row table),
//           0x9569 (full screen text flag).
// DS writes: INC 0x98DC (conditional).
// FS writes: OR fs:[bp], 1 (per glyph — dirty page flag).
// VGA writes: sub_1E16D renders glyph pixels to es:0xA000 — commented for v2.
void v2_glyph_flush_1e0c7(GameState& g) {
    // line 3037: TEST byte ptr ds:956Bh, 0FFh                      ; glyph dirty flag
    if (g.glyph_dirty_b() == 0) return;                                      // JZ locret_1E16C

    // line 3041: TEST byte ptr ds:25CFh, 0E0h                      ; HUD mode bits
    if (g.level_flags_b() & LEVELF_TEXT_STAYS) {                                         // JZ loc_1E0E4
        // line 3043: CMP word ptr ds:98DCh, 3                      ; throttle check
        if ((int16_t)g.ui_throttle() > 3) return;          // JG locret_1E16C
        // line 3045: INC word ptr ds:98DCh                         ; throttle increment
        g.ui_throttle((uint16_t)(g.ui_throttle() + (1)));
    }

    const V2Seg fs(g, g.eng.mem.reg_fs);
    // loc_1E0E4: scan glyph buffer for non-zero entries
    uint16_t bx = DS_GLYPH_BUF;                                           // MOV bx, 956Ch
    uint16_t cx = 0x370;                                             // MOV cx, 370h

    while (true) {
        // loc_1E0EA: REPE SCASB — scan for first non-zero byte in ds:[bx..bx+cx-1]
        // ax = 0, es = ds, di = bx. (With cx = 0 — the last cell's glyph is painted, 0 behind it — nothing is
        // compared and ZF is the one of the CMP that led here: set.)
        uint16_t scan_pos = bx;
        bool zero = true;
        while (cx != 0 && zero) { zero = g.byte(scan_pos) == 0; scan_pos++; cx--; }
        if (zero) return;                                            // JZ locret_1E16C (all zero)
        bx = scan_pos - 1;                                           // MOV bx, di / DEC bx

        // line 3061: si = MOVZX(ds:[bx]) - 0x10                   ; glyph index
        uint16_t si_glyph = (uint16_t)g.byte(bx) - 0x10;                // SUB si, 10h

        // Position calculation:
        // line 3063-3064: ax = bx - 0x956C                         ; offset in glyph buffer
        uint16_t ax = bx - DS_GLYPH_BUF;                                  // SUB ax, 956Ch
        // line 3065-3066: DIV dl(0x28) → al=row, ah=col. (A quotient over FFh is the divide error, on which DOS ends
        // the program. Only a glyph in the buffer's last cell with a byte other than 0 behind it, ds:98DCh, gets the
        // original so far: LOOP below steps cx from 0 to FFFFh there.)
        if (ax / 0x28 > 0xFF) v2_port_fatal("Divide overflow: the text layer ran past its buffer.");
        uint8_t row = (uint8_t)(ax / 0x28);                         // al = quotient
        uint8_t col = (uint8_t)(ax % 0x28);                         // ah = remainder
        // line 3067-3068: dx = col, ax = row
        uint16_t dx = (uint16_t)col;                                 // MOVZX dx, ah
        ax = (uint16_t)row;                                          // XOR ah, ah
        // line 3069: dx += ds:0x257F                                ; add viewport column scroll
        dx += g.scroll_col();                                    // ADD dx, ds:257Fh
        // line 3070: ax += ds:0x2581                                ; add viewport row scroll
        ax += g.scroll_row();                                    // ADD ax, ds:2581h
        uint16_t pl_col = dx, pl_row = ax;                       // the page lists: the run's first MAP cell

        // Tile map lookup:
        // line 3071-3072: di = ax; SHL di, 1                       ; row word index
        uint16_t di = ax;
        di <<= 1;                                                    // SHL di, 1
        // line 3073: bp = ds:[di - 0x7098]                         ; row offset from tile map row table
        uint16_t bp = g.word((uint16_t)(di - LUT_ROW_BASE));         // MOV bp, [di-7098h]
        // line 3074: bp += dx                                       ; add column
        bp += dx;                                                    // ADD bp, dx
        // line 3075: SHL bp, 1                                      ; word offset for fs
        bp <<= 1;                                                    // SHL bp, 1
        // line 3076: di += ds:0x92F9                                ; add page offset
        di += g.page_shown();                              // ADD di, ds:92F9h
        // line 3077: di = ds:[di - 0x7608]                          ; VGA row base from page table
        di = g.word((uint16_t)(di - 0x7608));             // MOV di, [di-7608h]
        // line 3078-3080: dx = (dx + 4) * 2; di += dx              ; VGA column offset
        dx += 4;                                                     // ADD dx, 4
        dx <<= 1;                                                    // SHL dx, 1
        di += dx;                                                    // ADD di, dx
        v2_probe_glyph_cell(g, bx, di);                              // V2_DILOG: the cell addresses of buffer rows 2-3 (first 30)
        // line 3081-3082: es = 0xA000                               ; VGA segment
        // es = 0xA000; — commented, VGA not used in v2

        // Inner loop: process consecutive glyphs in row. The count is stepped behind the body: the glyph the scan has
        // found is painted with cx = 0 too, the buffer's last cell.
        bool next_run = false;
        do {
            // loc_1E133:
            // line 3085-3088: dirty flag condition
            bool set_dirty = true;
            if (g.text_fullscreen() == 0) {                          // TEST word ds:9569h
                if (g.level_flags_b() & LEVELF_TEXT_STAYS) {                      // TEST byte ds:25CFh, 0E0h
                    set_dirty = false;                               // JNZ loc_1E147 (skip OR)
                }
            }
            // loc_1E142: OR word ptr fs:[bp], 1
            if (set_dirty) fs.word(bp, fs.word(bp) | RenderWord::MARK);

            // loc_1E147: render glyph to VGA (if not full-screen text mode)
            // line 3094-3095: TEST word ds:9569h; JNZ loc_1E158
            if (g.text_fullscreen() == 0) {
                v2_glyph_draw_1e16d(g, si_glyph, di);  // VGA glyph pixel render
                // The page lists (v2_render_funcs.h): the glyph cell painted at map cell (pl_col, pl_row) of [92F9]
                v2_page_list_glyph(g.page_shown(), (int16_t)(pl_col * 8), (int16_t)(pl_row * 8), si_glyph);
            }
            pl_col++;

            // loc_1E158:
            // line 3105: INC bx                                     ; next glyph position
            bx++;
            // line 3106-3107: if ds:[bx] == 0 → back to outer scan
            if (g.byte(bx) == 0) { next_run = true; break; }             // JZ loc_1E0EA
            // line 3108-3109: si = ds:[bx] - 0x10; next glyph index
            si_glyph = (uint16_t)g.byte(bx) - 0x10;                      // SUB si, 10h
            // line 3110-3111: advance VGA and fs pointers
            di += 2;                                                  // ADD di, 2
            bp += 2;                                                  // ADD bp, 2
        } while (--cx != 0);                                          // LOOP loc_1E133
        // If cx reached 0 → return (LOOP fell through to locret_1E16C)
        if (!next_run) return;
        // Otherwise: ds:[bx]==0 → go back to outer scan (loc_1E0EA).
        // Orig DOES NOT advance bx past the zero — it does `mov di, bx; repe scasb`
        // which scans past zero bytes (di++ and cx-- per zero) until non-zero.
        // Previous v2 had a spurious `bx++` here that mis-aligned cx by one each
        // restart, causing ds:0x98DC throttle differential downstream.
    }
}
void v2_bg_latch_1de05(GameState& g) {
    v2_cc_v2_hit(9);   // M1 call-parity CC_1DE05
    // ---- Pass 1: per-object background restore (orig 38051-38086) ----
    for (int16_t slot = 0xFE; slot >= 0; slot -= 2) {
        if (g.obj_at((uint16_t)slot).spr_dirty_hib() == 0) continue;          // 38054 test byte [di+114Eh]
        // The page lists (v2_render_funcs.h): nothing to record here — this pass only MARKS the
        // object's OLD rect (sub_1CD7D below, fs OR 3); the pixels go in pass 2, per cell.
        v2_pl_trace_ds("1DE05-mark", g, slot);
        // Redraw size class = strip_count/8 + 1; >5 means "large sprite"
        // (orig 38056-38061: bp forced to 5 on the large path).
        uint16_t size = (g.obj_at((uint16_t)slot).spr_strips() >> 3) + 1;
        int16_t clamped = (size > 5) ? 5 : (int16_t)size;
        g.obj_at((uint16_t)slot).spr_dirty_hib((uint8_t)(g.obj_at((uint16_t)slot).spr_dirty_hib() - 1)); // 38064/38076 dec byte [di+114Eh]
        // Restore background at the OLD sprite position (orig 38062-38065 /
        // 38074-38077: cx=[di+0F4Dh], dx=[di+104Dh], call 1CD7D/1CD7B —
        // sub_1CD7D sets fs dirty bits + VGA render, commented in orig).
        int16_t old_x = (int16_t)g.obj_at((uint16_t)slot).spr_old_x();
        int16_t old_y = (int16_t)g.obj_at((uint16_t)slot).spr_old_y();
        v2_sprite_draw_1cd7d(g, old_x, old_y, (int16_t)size, clamped);
        // Latch current sprite position → OLD (orig 38066-38069 / 38078-38081:
        // [0F4Dh]←[0D4Dh], [104Dh]←[0E4Dh]).
        g.obj_at((uint16_t)slot).spr_old_x(g.obj_at((uint16_t)slot).spr_cur_x());
        g.obj_at((uint16_t)slot).spr_old_y(g.obj_at((uint16_t)slot).spr_cur_y());
    }

    // ---- Pass 2: dirty-tile scan over the visible window (orig 38087-38208) ----
    // OUT(0x3C4, 0x0F02); — VGA sequencer: all planes (orig 38089, commented)
    // OUT(0x3CE, 0x0008); — VGA graphics: bit mask (orig 38093, commented)
    {
        v2_page_cells_copy_begin(g.page_draw(), g.page_bg(), "1DE05p2");   // the page lists: this pass's span copies BG → [92F7]
        const uint16_t cols = (uint16_t)v2_erase_cols(g);     // 0x2B; the view's columns on a wide level (engine/camera.h v2_erase_cols)
        const uint16_t rows = (uint16_t)v2_erase_rows();     // 0x19; 0x1E on an LVX_TALL224 level (app/lvx.h v2_erase_rows)
        uint16_t cols_left = cols;                           // 38096 mov cx, 2Bh
        uint16_t rows_left = rows;                           // 38097 mov bx, 19h
        // fs cursor at the window's top-left tile (orig 38098-38102):
        //   di = LUT_ROW[[DS_SCROLL_ROW]] (word idx), +[DS_SCROLL_COL], ×2 bytes
        uint16_t fs_cur = g.scroll_row();
        fs_cur <<= 1;
        fs_cur = g.word((uint16_t)(fs_cur - LUT_ROW_BASE));   // 38100 mov di, [di-7098h]
        fs_cur += g.scroll_col();
        fs_cur <<= 1;
        // Row advance = map_width×4 − 0x56 bytes (2 per column scanned): from
        // just-past-scanned back to the start of the next window row (orig 38103-38105).
        int16_t row_adv = (int16_t)g.map_bp();
        row_adv <<= 2;
        row_adv -= (int16_t)(cols * 2);

        const V2Seg fs(g, g.eng.mem.reg_fs);
        while (rows_left != 0) {                             // loc_1DE93
            // Scan for the first marked tile in the rest of this row
            // (orig 38109-38112).
            bool found = false;
            while (cols_left != 0) {
                if (RenderWord{fs.word(fs_cur)}.marked()) { found = true; break; }
                fs_cur += 2;
                cols_left--;
            }
            if (!found) {
                // Row clean: advance to next row (orig 38113-38116).
                fs_cur = (uint16_t)((int16_t)fs_cur + row_adv);
                cols_left = cols;
                rows_left--;
                continue;
            }

            // loc_1DEAA (orig 38121-38131): start a span at the found tile —
            // clear its background mark, remember the tile's window coordinates.
            fs.word(fs_cur, fs.word(fs_cur) & (uint16_t)~RenderWord::BG_MARK);   // AND fs:[di], FFFDh
            const uint16_t span_fs0 = fs_cur;                // the page lists: the span's first cell (render-map offset)
            fs_cur += 2;
            uint16_t span_bytes = 2;                         // 2 VGA bytes per tile
            const uint16_t win_row = rows - rows_left;       // the span's row within the window
            uint16_t tile_row = win_row + g.scroll_row();
            const uint16_t win_col = cols - cols_left;       // the span's first column within the window
            uint16_t tile_col = win_col + g.scroll_col();
            cols_left--;
            bool row_done = (cols_left == 0);                // 38131 jcxz loc_1DEDE

            // loc_1DECA (orig 38134-38139): extend the span while the next
            // tiles are marked too (clearing their background marks). Stops at the first
            // clean tile (span ends mid-row) or when the row is exhausted.
            if (!row_done) {
                while (cols_left != 0) {
                    if (RenderWord{fs.word(fs_cur)}.marked()) {
                        fs.word(fs_cur, fs.word(fs_cur) & (uint16_t)~RenderWord::BG_MARK);
                        fs_cur += 2;
                        span_bytes += 2;
                        cols_left--;
                    } else break;                            // 38135 jz loc_1DEE4
                }
                row_done = (cols_left == 0);                 // loop fell through → loc_1DEDE
            }
            if (row_done) {
                // loc_1DEDE (orig 38142-38144): row exhausted while spanning —
                // advance the cursor to the next row before rendering.
                fs_cur = (uint16_t)((int16_t)fs_cur + row_adv);
                cols_left = cols;
                rows_left--;
            }

            // loc_1DEE4 (orig 38147-38199): copy the span BG page → DRAW page.
            // Orig calls this to redraw dirty tiles (= erase sprite trail):
            // it computes A000 offsets from the page-row LUT and does
            // 8× REP MOVSB (rows, pitch 0x56); regs are pushed/popped around
            // it, then `or bx,bx / jnz loc_1DE93` resumes the scan — here the
            // while-condition performs that check.
            // v2 display path cannot replicate per-pass tile redraw without
            // page-flip (single buffer + multi-pass swap causes flicker):
            // tile-based levels use full-frame redraw in v2_draw_tiles;
            // intro/menu uses chunk_bg restore. The shadow-VGA replays the
            // span copy at the exact orig addresses:
            //   src = LUT[tile_row*2 + ds:92FB]  (BG page row base)
            //   dst = LUT[tile_row*2 + ds:92F7]  (DRAW page row base)
            //   byte_col = (tile_col*2 + 8) & ~1
            {
                uint16_t src_row = g.word((uint16_t)((uint16_t)(tile_row * 2 + g.page_bg())   - 0x7608)); // 38154/38156
                uint16_t dst_row = g.word((uint16_t)((uint16_t)(tile_row * 2 + g.page_draw()) - 0x7608)); // 38155/38157
                uint16_t byte_col = (uint16_t)((uint16_t)(tile_col * 2 + 8) & 0xFFFE);   // 38158-38160
                // the VGA bytes of the span's cells within the page's 0x2B columns and 0x19 rows
                // (a wing cell of a wide view, a row below 200 px of a TALL224 level has no VGA
                // address; at 320 x 200 the span is within them)
                const uint16_t vga_bytes = (win_col < 0x2B && win_row < 0x19) ? (uint16_t)((span_bytes < (0x2B - win_col) * 2) ? span_bytes : (0x2B - win_col) * 2) : 0;
                for (int r = 0; vga_bytes && r < 8; r++)
                    v2_vga_copy_span((uint16_t)(dst_row + byte_col + r * 0x56),
                                     (uint16_t)(src_row + byte_col + r * 0x56), vga_bytes);
                // The page lists (v2_render_funcs.h): these cells of page [92F7] now show what the
                // background page [92FB] shows there — its tile words, its (baked) sprites.
                v2_page_cells_copy_span(span_fs0, (int)(span_bytes >> 1), (int)tile_col, (int)tile_row, fs);
            }
        }
    }

    v2_page_cells_copy_end();   // the page lists: one copy per background record with pixels in this pass's spans
    // loc_1DF5C (orig 38211-38217):
    // OUT(0x3CE, 0xFF08); — VGA graphics: bit mask reset, commented
    g.sprite_force_b(0);                                  // 38215 mov byte ds:9568h, 0
    // POP es; RETF
}

// sub_1CDEF (seg003 36337-36422, eips 0x5BF..0x647): sprite visibility test.
// Clips the sprite's tile rectangle (position [64D]/[74D], size from strip
// count [C4D]) against the viewport tile window ([9168]×[916A]), then scans
// the clipped rectangle in the fs tile-dirty map: the sprite is "visible" iff
// any covered tile is marked (bit 0; orig returns NZ; ZF → caller skips).
// Width/height start at strips/8+1 and lose one tile when the position is
// tile-aligned (orig 36344-36351: TEST cx,7 / TEST dx,7 → DEC).
bool v2_sprite_visible_1cdef(const GameState& g, int16_t slot) {
    int16_t px = (int16_t)g.obj_at((uint16_t)slot).spr_x();   // 36338 [di+64Dh]
    int16_t py = (int16_t)g.obj_at((uint16_t)slot).spr_y();   // 36339 [di+74Dh]
    int16_t height = (int16_t)((g.obj_at((uint16_t)slot).spr_strips() >> 3) + 1); // 36340-36342
    int16_t width = height;                                        // 36343 mov bp, si
    if (!(px & 7)) width--;                                        // 36344-36346
    if (!(py & 7)) height--;                                       // 36349-36351
    px >>= 3;                                                      // 36354 sar cx, 3 (signed!)
    py >>= 3;                                                      // 36355 sar dx, 3 (signed!)
    int16_t rows = height;                                         // 36356 mov ax, si
    int16_t fs_off = 0;                                            // 36357 mov si, 0

    // X clip against viewport tile width [9168] (orig 36358-36372).
    int16_t vw = (int16_t)g.clip_limit_x();
    if (px < 0) {
        width += px;                                               // 36360 add bp, cx
        if (width <= 0) return false;                              // 36361 jle loc_1CE75
    } else {
        fs_off += px;                                              // 36366 add si, cx
        if (px >= vw) return false;                                // 36367-36368
        int16_t overflow = px + width - vw;                        // 36369-36370
        if (overflow > 0) width -= overflow;                       // 36371-36372
    }

    // Y clip against viewport tile height [916A] (orig 36376-36396).
    int16_t vh = (int16_t)g.clip_limit_y();
    if (py < 0) {
        rows += py;                                                // 36378 add ax, dx
        if (rows <= 0) return false;                               // 36379 jle loc_1CE75
        // orig 36380: jmp loc_1CE58 — no bottom clip on this path
    } else {
        if (py >= vh) return false;                                // 36384-36385
        uint16_t bx = (uint16_t)py << 1;                           // 36386-36387
        fs_off += (int16_t)g.word((uint16_t)(bx - LUT_ROW_BASE)); // 36388 add si, [bx-7098h]
        int16_t overflow = py + rows - vh;                         // 36392-36394
        if (overflow > 0) rows -= overflow;                        // 36395-36396
    }

    // loc_1CE58 (orig 36400-36415): scan the clipped rectangle for a dirty
    // tile. row_skip returns the cursor from row end to next row start.
    int16_t row_skip = ((int16_t)g.clip_limit_x() - width) * 2;
    int16_t scan = fs_off * 2;                                     // 36403 add si, si
    const V2Seg fs(g, g.eng.mem.reg_fs);
    do {                                                           // loc_1CE62 (both counters stepped behind the body, as sub_1CD7D's)
        uint16_t cols_left = (uint16_t)width;                      // mov cx, bp
        do {                                                       // loc_1CE64
            if (RenderWord{fs.word((uint16_t)scan)}.marked())      // 36409 test fs:[si], 1
                return true;                                       // 36410 jnz locret_1CE77
            scan += 2;                                             // 36411 add si, 2
        } while (--cols_left != 0);                                // loop loc_1CE64
        scan += row_skip;                                          // 36413 add si, dx
    } while (--rows != 0);                                         // 36414 dec ax / jnz loc_1CE62
    return false;                                                  // 36419 xor ax, ax (ZF)
}

// Type-1 sprite pass, orig seg003_648_proc @0E25:0648 (lines 36433-36451,
// exit 36722): fixed 8×8 sprite. The early gates guarantee full visibility —
// no partial clip exists for type 1 (word_1C830 stays FFFF → mask 0xFF).
// The page lists (v2_render_funcs.h): what the type handler just painted — nothing (a window gate
// returned), or the sprite with this column mask and these top/bottom strip clips. Filled
// by the three handlers, read by the sub_1DD9C mirror right after the dispatch.
// (It is the engine's draw_clip, engine/engine.h.)
// The strip stream a type handler paints from: the n bytes its engine walks from seg:start — the masks at [si-1], the
// data at [si+k], `add si, 9` — each where the original's memory has it (v2_far_read, engine/memory.h: the offset
// wraps at 64K, the address runs on past the segment's allocation). A sprite whose data offset [slot+84Dh] is 0
// starts at offset FFFFh: its first mask is a byte of what lies behind the sprite segment, the rest is the head of
// the first bank. Sub-sprites stand so from their creation until an animation command gives them data, when their
// object's class names no sprite bank: sub_12F82 answers bank id FFFFh / FFFEh with base 0, sub_13E52 stores it,
// sub_13DD6 hands it on. The original paints that, and so does this. test mode compares the bytes with the
// original's (the listener of v2_watch_sprite_strips: v2_verify_sprite_stream; v2_judge_fault is the compare's own
// test).
static const uint8_t* v2_sprite_strips(GameState& g, int16_t slot, uint16_t seg, uint16_t start, uint32_t n) {
    static std::vector<uint8_t> gathered;
    if (gathered.size() < n) gathered.resize(n);
    const uint8_t* strips = v2_far_read(seg, start, n, gathered.data(), g);
    v2_watch_sprite_strips(slot, seg, start, n, strips);
    return strips;
}
static void v2_draw_type1_1ce78(GameState& g, int16_t slot) {
    int16_t px = (int16_t)g.obj_at((uint16_t)slot).spr_x();
    int16_t py = (int16_t)g.obj_at((uint16_t)slot).spr_y();
    // cs:word_1C830=0xFFFF, cs:word_1C834=0, cs:word_1C832=0
    // Viewport gates (orig 36436-36449): fully out → loc_1D154:
    // set mode=2 (orig 36722), done.
    int16_t edge = (int16_t)g.viewport_x() + (int16_t)g.eng.view_w;       // 36436-36437 (0x140 = W)
    if (px >= edge)        { g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return; }   // 36439
    edge -= (int16_t)(g.eng.view_w + 7);                                  // 36440 (0x147 = W + 7)
    if (px <= edge)        { g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return; }   // 36442
    edge = (int16_t)g.viewport_y() + g.eng.view_h;                    // 36443-36444 (0xB0; 224 on LVX_TALL224)
    if (py >= edge)        { g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return; }   // 36446
    edge -= (int16_t)(g.eng.view_h + 7);                              // 36447 (0xB7)
    if (py < edge)         { g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return; }   // 36449
    // In viewport → sub_1CD7B(si=2)
    v2_sprite_draw_1cd7d(g, px, py, 2, 2);                         // 36450-36451
    g.eng.draw_clip.drawn = 1; g.eng.draw_clip.mand = 0xFF; g.eng.draw_clip.clip_top = 0; g.eng.draw_clip.clip_bot = 0;   // the page lists: whole sprite
    // shadow-VGA: exact type-1 VGA render (seg003 eips 0x698..0x704 +
    // hflip 0x945..0x95B).
    uint16_t y = g.obj_at((uint16_t)slot).spr_y();            // + word_1C834(=0)
    uint16_t ylow = g.word((uint16_t)(((y & 7) * 2) - 0x71A8));
    uint16_t prow_idx = (uint16_t)(((uint16_t)(y & 0xFFF8) >> 2)
                       + g.page_shown());
    uint16_t prow = g.word((uint16_t)(prow_idx - 0x7608));
    uint16_t xw = (uint16_t)(g.obj_at((uint16_t)slot).spr_x() + 0x20);
    uint16_t di_vga = (uint16_t)(ylow + prow + (xw >> 2));
    int pan = xw & 3;
    // src: seg [94D] offset [84D] + cs:[word_1C834*2 + 0x3D] (=cs:[0x3D])
    uint16_t spr_seg = g.obj_at((uint16_t)slot).spr_seg();
    uint16_t spr_off = g.obj_at((uint16_t)slot).spr_off();
    uint16_t cs3d = v2_exe_word(V2_SEG_BLITS, 0x3D);
    if (spr_seg) {
        int hflip = (g.obj_at((uint16_t)slot).spr_flags() & SPRF_HFLIP) ? 1 : 0;
        // engine mask sits at [si-1]; [84D] is the 1-based data
        // offset (si), so the strip stream starts at si-1: 4 plane passes of 2 strips, 9 bytes each.
        v2_vga_sprite8(v2_sprite_strips(g, slot, spr_seg, (uint16_t)(spr_off + cs3d - 1), 72), di_vga, pan, hflip, 0xFF);
    }
}

// Type-2 sprite pass, orig loc_1D8A8 @0E25:1078 (lines 37487-37781): variable-
// height 32px-wide sprite. Four edge gates (right/left/bottom/top): fully out
// → mode=2 + return; within the 0x1F margin → mode=2 + partial-clip state
// (word_1C830 column mask from the 1379/138B LUTs, word_1C832/34 row clips).
static void v2_draw_type2_1d8a8(GameState& g, int16_t slot) {
    int16_t px = (int16_t)g.obj_at((uint16_t)slot).spr_x();   // 37490
    int16_t py = (int16_t)g.obj_at((uint16_t)slot).spr_y();   // 37491
    uint16_t col_mask = 0xFFFF, clip_bot = 0, clip_top = 0;        // 37492-37494 word_1C830/32/34
    int16_t edge;

    // X right edge: viewport_X + 0x140 (orig 37495-37508).
    edge = (int16_t)g.viewport_x() + (int16_t)g.eng.view_w;           // 0x140 = W
    if (px >= edge) {                                              // 37498 jge loc_1DB98
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return;                      // 37777
    }
    edge -= 0x1F;                                                  // 37499
    if (px >= edge) {                                              // 37501 (margin zone)
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2));                              // 37502
        uint16_t idx = (uint16_t)((uint16_t)(px - edge) >> 2) << 1; // 37503-37506
        col_mask = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x1379 + idx)); // 37507-37508
    }
    // X left edge: −0x140 (orig 37511-37523).
    edge -= (int16_t)g.eng.view_w;                                    // 37511 (0x140 = W)
    if (px <= edge) {                                              // 37513 jle loc_1DB98
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return;
    }
    edge += 0x1F;                                                  // 37514
    if (px < edge) {                                               // 37516 (margin zone)
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2));                              // 37517
        uint16_t idx = (uint16_t)((uint16_t)(edge - px) >> 2) << 1; // 37518-37521
        col_mask = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x138B + idx)); // 37522-37523
    }
    // Y bottom edge: viewport_Y + 0xB0 (orig 37526-37535); 224 on an LVX_TALL224 level.
    edge = (int16_t)g.viewport_y() + g.eng.view_h;
    if (py >= edge) {                                              // 37529 jge loc_1DB98
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return;
    }
    edge -= 0x1F;                                                  // 37530
    if (py >= edge) {                                              // 37532 (margin zone)
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2));                              // 37533
        clip_bot = (uint16_t)(py - edge);                          // 37534-37535 bottom rows clipped
    }
    // Y top edge: −0xB0 (orig 37538-37546).
    edge -= (int16_t)g.eng.view_h;                                // 37538
    if (py < edge) {                                               // 37540 jl loc_1DB98
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return;
    }
    edge += 0x1F;                                                  // 37541
    if (py <= edge) {                                              // 37543 (margin zone)
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2));                              // 37544
        clip_top = (uint16_t)(edge - py);                          // 37545-37546 top rows clipped
    }

    // loc_1D95B: all bounds passed → sub_1CD7D + VGA render.
    {
        int16_t size = (int16_t)((g.obj_at((uint16_t)slot).spr_strips() >> 3) + 1); // 37550-37552
        v2_sprite_draw_1cd7d(g, px, py, size, 5);                  // 37549: bp=5, 37553: call sub_1CD7D
    }
    // shadow-VGA: exact type-2 VGA render (seg003 eips 0x1139..0x11B8 + row
    // engine jpt_1DA02 / hflip loc_1DBCD). Table ground truth: jpt image
    // locations jpt_1da02=0e25:2570, jpt_1d514=0e25:2170, jpt_1d703=0e25:2370,
    // jpt_1dbfe=0e25:2770 (src/_data.h; the m2c case COMMENTS belong to
    // overlapping tables — do not trust).
    {
        uint16_t y = (uint16_t)(g.obj_at((uint16_t)slot).spr_y() + clip_top); // 37554-37555
        uint16_t ylow = g.word((uint16_t)(((y & 7) * 2) - 0x71A8));  // 37556-37562
        uint16_t prow_idx = (uint16_t)(((uint16_t)(y & 0xFFF8) >> 2)
                           + g.page_shown());                        // 37558-37560
        uint16_t prow = g.word((uint16_t)(prow_idx - 0x7608));       // 37563
        uint16_t xw = (uint16_t)(g.obj_at((uint16_t)slot).spr_x() + 0x20); // 37564-37565
        uint16_t di_vga = (uint16_t)(ylow + prow + (xw >> 2));                 // 37569-37570
        int pan = xw & 3;                                                       // 37566-37568
        uint16_t spr_off = g.obj_at((uint16_t)slot).spr_off();            // 37571
        uint16_t skip_top = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x3D + clip_top * 2)); // 37572-37574
        uint16_t rows = (uint16_t)(g.obj_at((uint16_t)slot).spr_strips()
                        - clip_top - clip_bot);                                 // 37578-37580
        uint16_t skip_tail = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x3D + (clip_bot + clip_top) * 2));               // 37617-37620
        uint16_t spr_seg = g.obj_at((uint16_t)slot).spr_seg();
        if (spr_seg && (int16_t)rows > 0) {
            int hflip = (g.obj_at((uint16_t)slot).spr_flags() & SPRF_HFLIP) ? 1 : 0; // 37582
            // normal engine: AND word_1C830, 0xFF (low byte);
            // hflip variant: SHR word_1C830, 8 (high byte holds the
            // mirrored clip mask — the 1379/138B LUT words carry both).
            uint8_t mand = hflip ? (uint8_t)(col_mask >> 8) : (uint8_t)(col_mask & 0xFF);
            g.eng.draw_clip.drawn = 1; g.eng.draw_clip.mand = mand; g.eng.draw_clip.clip_top = (uint8_t)clip_top; g.eng.draw_clip.clip_bot = (uint8_t)clip_bot;   // the page lists
            // 4 plane passes of `rows` strips, skip_tail between the passes
            v2_vga_sprite32_type2(v2_sprite_strips(g, slot, spr_seg, (uint16_t)(spr_off + skip_top - 1), 4u * rows * 9u + 3u * skip_tail),
                                  di_vga, pan, hflip, mand, rows, skip_tail);
        }
    }
}

// Type-4 sprite pass, orig @0E25:0B82 (lines 36965-37271): fixed 16×16
// sprite. Same four-gate scheme as type 2 with a 0x0F margin; the row clips
// count in half-units (bottom >>1, top &~1 rows → later >>1).
static void v2_draw_type4_1d3b2(GameState& g, int16_t slot) {
    int16_t px = (int16_t)g.obj_at((uint16_t)slot).spr_x();   // 36968
    int16_t py = (int16_t)g.obj_at((uint16_t)slot).spr_y();   // 36969
    uint16_t col_mask = 0xFFFF, clip_bot = 0, clip_top = 0;        // word_1C830/32/34
    int16_t edge;

    // X right edge (orig 36973-36986).
    edge = (int16_t)g.viewport_x() + (int16_t)g.eng.view_w;           // 0x140 = W
    if (px >= edge) {                                              // 36976 jge loc_1D6B1
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return;                      // 37267
    }
    edge -= 0x0F;                                                  // 36977
    if (px >= edge) {                                              // 36979 (margin zone)
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2));                              // 36980
        uint16_t idx = (uint16_t)((uint16_t)(px - edge) >> 2) << 1; // 36981-36984
        col_mask = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x0E92 + idx)); // 36985-36986
    }
    // X left edge (orig 36989-37001).
    edge -= (int16_t)g.eng.view_w;                                    // 36989 (0x140 = W)
    if (px <= edge) {                                              // 36991 jle loc_1D6B1
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return;
    }
    edge += 0x0F;                                                  // 36992
    if (px < edge) {                                               // 36994 (margin zone)
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2));                              // 36995
        uint16_t idx = (uint16_t)((uint16_t)(edge - px) >> 2) << 1; // 36996-36999
        col_mask = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x0E9A + idx)); // 37000-37001
    }
    // Y bottom edge (orig 37004-37014); 224 on an LVX_TALL224 level.
    edge = (int16_t)g.viewport_y() + g.eng.view_h;
    if (py >= edge) {                                              // 37007 jge loc_1D6B1
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return;
    }
    edge -= 0x0F;                                                  // 37008
    if (py >= edge) {                                              // 37010 (margin zone)
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2));                              // 37011
        clip_bot = (uint16_t)((uint16_t)(py - edge) >> 1);         // 37012-37014 rows→units
    }
    // Y top edge (orig 37017-37026).
    edge -= (int16_t)g.eng.view_h;                                // 37017
    if (py < edge) {                                               // 37019 jl loc_1D6B1
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2)); return;
    }
    edge += 0x0F;                                                  // 37020
    if (py <= edge) {                                              // 37022 (margin zone)
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(2));                              // 37023
        clip_top = (uint16_t)((uint16_t)(edge - py) & 0xFFFE);     // 37024-37026 even ROWS here
    }

    // loc_1D471: all bounds passed → sub_1CD7B(si=3, bp=3).
    v2_sprite_draw_1cd7d(g, px, py, 3, 3);                         // 37029-37030
    // shadow-VGA: exact type-4 VGA render (seg003 eips 0xC47..0xCCA).
    {
        uint16_t y = (uint16_t)(g.obj_at((uint16_t)slot).spr_y() + clip_top); // 37031-37032 (rows)
        clip_top >>= 1;                                                             // 37033 rows → units
        uint16_t ylow = g.word((uint16_t)(((y & 7) * 2) - 0x71A8));      // 37034-37040
        uint16_t prow_idx = (uint16_t)(((uint16_t)(y & 0xFFF8) >> 2)
                           + g.page_shown());                                   // 37036-37038
        uint16_t prow = g.word((uint16_t)(prow_idx - 0x7608));                  // 37041
        uint16_t xw = (uint16_t)(g.obj_at((uint16_t)slot).spr_x() + 0x20); // 37042-37043
        uint16_t di_vga = (uint16_t)(ylow + prow + (xw >> 2));                  // 37047-37048
        int pan = xw & 3;                                                        // 37044-37046
        uint16_t spr_off = g.obj_at((uint16_t)slot).spr_off();  // 37049
        uint16_t skip_top = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x3D + clip_top * 2)); // 37050-37052
        uint16_t units = (uint16_t)(8 - clip_top - clip_bot);                   // 37056-37058
        uint16_t skip_tail = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x3D + (clip_bot + clip_top) * 2));                // 37095-37098
        uint16_t spr_seg = g.obj_at((uint16_t)slot).spr_seg();
        if (spr_seg && (int16_t)units > 0) {
            int hflip = (g.obj_at((uint16_t)slot).spr_flags() & SPRF_HFLIP) ? 1 : 0; // 37060
            uint8_t mand = hflip ? (uint8_t)(col_mask >> 8) : (uint8_t)(col_mask & 0xFF);
            g.eng.draw_clip.drawn = 1; g.eng.draw_clip.mand = mand; g.eng.draw_clip.clip_top = (uint8_t)clip_top; g.eng.draw_clip.clip_bot = (uint8_t)clip_bot;   // the page lists (units)
            // 4 plane passes of `units` strips, skip_tail between the passes
            v2_vga_sprite16_type4(v2_sprite_strips(g, slot, spr_seg, (uint16_t)(spr_off + skip_top - 1), 4u * units * 9u + 3u * skip_tail),
                                  di_vga, pan, hflip, mand, units, skip_tail);
        }
    }
}

// sub_1DD9C (seg003 37997-38035): late sprite pass — draw every active sprite
// whose tiles were touched this frame.
//
// For each object slot 0xFE..0 (step −2):
//   * skip unless flags bit15 (active) and not bits13-14 (priority skip);
//   * unless the force flag [9568] or a pending mode [slot+114D] shortcuts
//     it, run the sub_1CDEF visibility test; visible → mode=3;
//   * decrement mode, clamping negative to 0 (orig 38016-38018 DEC/JNS);
//   * dispatch by sprite type (flags&7) through the cs:[bp+15CBh] table —
//     verified: [0]=0000 [1]=0648 [2]=1078 [3]=0000 [4]=0B82 [5-7]=0000;
//     the type handlers live above (v2_draw_type1/2/4_*); handler 0 = NOP;
//   * latch the just-drawn position: [0D4Dh]←[64Dh], [0E4Dh]←[74Dh].
// Finally clear the force flag [9568] (orig 38034).
//
// Exact replica of the orig DS side effects; the handlers replay the VGA
// renders into the shadow VGA.
void v2_late_sprites_1dd9c(GameState& g) {
    v2_cc_v2_hit(10);   // M1 call-parity CC_1DD9C
    v2_late_list_begin();   // the display list: this pass's late set, reported as it is decided (v2_render_funcs.h)
    for (int16_t slot = 0xFE; slot >= 0; slot -= 2) {              // 37999/38032-38033
        uint16_t flags = g.obj_at((uint16_t)slot).spr_flags();
        if (!(flags & SPRF_ACTIVE)) continue;                      // 38002-38003 not active
        if (flags & SPRF_UNSEEN) continue;                         // 38004-38005 hidden, by the blink or by a script

        bool force_render = (g.sprite_force_b() != 0);             // 38006-38007 test ds:9568h
        bool mode_pending = (g.obj_at((uint16_t)slot).spr_dirty_lob() != 0);  // 38008-38009 test [di+114Dh]
        if (!force_render && !mode_pending) {
            if (!v2_sprite_visible_1cdef(g, slot)) continue;       // 38010-38011 call sub_1CDEF; jz
            g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(3));                          // 38012 mov byte [di+114Dh], 3
        }

        // loc_1DDC7 (orig 38016-38018): DEC mode, clamp negative to 0.
        g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(g.obj_at((uint16_t)slot).spr_dirty_lob() - 1));
        if ((int8_t)g.obj_at((uint16_t)slot).spr_dirty_lob() < 0)
            g.obj_at((uint16_t)slot).spr_dirty_lob((uint8_t)(0));

        // loc_1DDD2 (orig 38021-38024): dispatch cs:[(flags&7)*2 + 15CBh].
        {
            uint16_t sprite_type = g.obj_at((uint16_t)slot).spr_flags() & SPRF_TYPE;
            uint16_t handler = v2_exe_word(V2_SEG_BLITS, (uint16_t)(0x15CB + sprite_type * 2));
            if (handler == 0x0648 || handler == 0x1078 || handler == 0x0B82)
                v2_late_list_add((uint16_t)slot);   // the display list: this object is drawn by the late layer
            g.eng.draw_clip.drawn = 0;                  // the page lists: the handler reports what it paints
            if      (handler == 0x0648) v2_draw_type1_1ce78(g, slot);
            else if (handler == 0x1078) v2_draw_type2_1d8a8(g, slot);
            else if (handler == 0x0B82) v2_draw_type4_1d3b2(g, slot);
            if (g.eng.draw_clip.drawn) {
                // The page lists (v2_render_funcs.h): the handler painted this object on page
                // es=[92F9] — record the draw with the fields the layer's rasterizer uses
                // and the handler's window clip (column mask, top/bottom strips).
                V2DrawCmd c = {};   // (every field has a value: the record is stored as it lies in memory)
                c.slot = (uint16_t)slot;
                c.flags = g.obj_at((uint16_t)slot).spr_flags();
                c.x = (int16_t)g.obj_at((uint16_t)slot).spr_x();
                c.y = (int16_t)g.obj_at((uint16_t)slot).spr_y();
                c.seg = g.obj_at((uint16_t)slot).spr_seg();
                c.off = g.obj_at((uint16_t)slot).spr_off();
                c.strips = g.obj_at((uint16_t)slot).spr_strips();
                c.late = 1;
                c.type = (uint8_t)sprite_type;
                c.mand = g.eng.draw_clip.mand;
                c.clip_top = g.eng.draw_clip.clip_top;
                c.clip_bot = g.eng.draw_clip.clip_bot;
                v2_pl_trace_ds(force_render ? "1DD9C-draw(force)" : (mode_pending ? "1DD9C-draw(114D)" : "1DD9C-draw(scan)"), g, slot);
                v2_page_list_draw(g.word(0x92F9), c);
            } else
                v2_pl_trace_ds("1DD9C-out", g, slot);
            if (handler != 0 && handler != 0x0648 && handler != 0x1078 && handler != 0x0B82) {   // the dispatch chain's last leg
                // Unknown non-zero handler — not implemented, fatal
                fprintf(stderr, "FATAL: unknown render handler 0x%04X for type %d slot %d flags=%04X\n",
                    handler, sprite_type, slot, g.obj_at((uint16_t)slot).spr_flags());
                v2_leave_running(1);
            }
            // handler=0 (types 0,3,5,6,7): NOP — no render, no DS writes
        }

        // Save current position as "last rendered" (orig 38025-38028).
        g.obj_at((uint16_t)slot).spr_cur_x(g.obj_at((uint16_t)slot).spr_x());
        g.obj_at((uint16_t)slot).spr_cur_y(g.obj_at((uint16_t)slot).spr_y());
    }
    g.sprite_force_b(0);                                        // 38034 mov byte ds:9568h, 0
}

// sub_1DF6A: state change redraw — position copy for dirty objects.
// Part 1: for each object with byte [di+0x114E] != 0:
//   sub_1CD7D/sub_1CD7B: VGA dirty rect render — v2: skipped (full-frame render)
//   DS writes: [di+0x0F4D] ← [di+0x0D4D], [di+0x104D] ← [di+0x0E4D]
// Part 2: tile redraw via dirty page flags — VGA only, no DS side effects
//   OUT(0x3C4, 0x0F02); OUT(0x3CE, 0x0008); — VGA register setup, commented for v2
static void v2_dirty_obj_pos_1df6a(GameState& g) {
    // Part 1: position copy for dirty objects
    for (int16_t di = 0xFE; di >= 0; di -= 2) {                     // MOV di, 0FEh; loop
        if (g.obj_at((uint16_t)di).spr_dirty_hib() == 0) continue;                          // TEST byte [di+114Eh], 0FFh; JZ
        uint16_t si = (g.obj_at((uint16_t)di).spr_strips() >> 3) + 1;                 // SHR si, 3; INC si
        // sub_1CD7D/sub_1CD7B: VGA dirty rect render + set fs dirty flags
        {
            int16_t cx_v = (int16_t)g.obj_at((uint16_t)di).spr_old_x(); // old X
            int16_t dx_v = (int16_t)g.obj_at((uint16_t)di).spr_old_y(); // old Y
            int16_t bp_v = ((int16_t)si > 5) ? 5 : (int16_t)si;   // bp=5 for large, si for small
            v2_sprite_draw_1cd7d(g, cx_v, dx_v, (int16_t)si, bp_v);        // set fs dirty + VGA render (commented)
        }
        // Position copy: "last rendered" ← "current" (both paths)
        g.obj_at((uint16_t)(di)).spr_old_x(g.obj_at((uint16_t)di).spr_cur_x());  // MOV [0F4Dh], cx
        g.obj_at((uint16_t)(di)).spr_old_y(g.obj_at((uint16_t)di).spr_cur_y());  // MOV [104Dh], dx
    }
    // The page lists (v2_render_funcs.h): part 2 below copies the shown page's content into every
    // bit-1 cell of the rotated-in background page [92FB] — hooked span by span in the loop
    // (v2_page_cells_copy): the cells lose the sprites drawn there and take what [92F9] shows.
    // Part 2: tile redraw from dirty page flags — VGA rendering only.
    // shadow-VGA: exact replica of seg003 eips 0x17A0..0x1875 (loc_1DFF0..): scan the
    // visible 25x43 window for BIT1 cells, span-copy 8 rows × span bytes from the
    // SHOWN page (92F9) onto the BACKGROUND page (92FB) — fills the freshly
    // rotated-in BG page. (AND fs:[di],0xFFFF in orig is a value no-op.) On a wide
    // level the window has the view's columns (engine/camera.h v2_erase_cols): the VGA
    // copy keeps to the page's 0x2B, the page-list copy takes the span.
    {
        const uint16_t cols = (uint16_t)v2_erase_cols(g);   // 0x2B; the view's columns on a wide level (engine/camera.h v2_erase_cols)
        const uint16_t rows = (uint16_t)v2_erase_rows();   // 0x19; 0x1E on an LVX_TALL224 level (app/lvx.h v2_erase_rows)
        uint16_t cx = cols, bx = rows;
        uint16_t di_fs = g.scroll_row();
        di_fs <<= 1;
        di_fs = g.word((uint16_t)(di_fs - LUT_ROW_BASE));
        di_fs += g.scroll_col();
        di_fs <<= 1;
        int16_t bp_fs = (int16_t)g.map_bp();
        bp_fs <<= 2; bp_fs -= (int16_t)(cols * 2);          // 0x56: 2 bytes per column scanned
        v2_page_cells_copy_begin(g.page_bg(), g.page_shown(), "1DF6A");   // the page lists: this rotation's span copies [92F9] → the new background
        const V2Seg fs(g, g.eng.mem.reg_fs);
        while (bx != 0) {
            bool found = false;
            while (cx != 0) {
                if (RenderWord{fs.word(di_fs)}.bg_marked()) { found = true; break; }
                di_fs += 2; cx--;
            }
            if (!found) {
                di_fs = (uint16_t)((int16_t)di_fs + bp_fs);
                cx = cols; bx--;
                continue;
            }
            const uint16_t span_fs0 = di_fs;   // the page lists: the span's first cell (render-map offset)
            di_fs += 2;
            uint16_t dx_tl = 2;
            const uint16_t win_row = rows - bx;              // the span's row within the window
            uint16_t si_row = win_row + g.scroll_row();
            const uint16_t win_col = cols - cx;              // the span's first column within the window
            uint16_t ax_col = win_col + g.scroll_col();
            cx--;
            bool row_ended = false;
            if (cx == 0) row_ended = true;
            else {
                uint16_t rem = cx;
                while (rem != 0) {
                    if (RenderWord{fs.word(di_fs)}.bg_marked()) {
                        di_fs += 2; dx_tl += 2; rem--;
                    } else break;
                }
                cx = rem;
                if (rem == 0) row_ended = true;
            }
            if (row_ended) {
                di_fs = (uint16_t)((int16_t)di_fs + bp_fs);
                cx = cols; bx--;
            }
            // loc_1E041: span copy SHOWN → BG
            uint16_t srcrow = g.word((uint16_t)((uint16_t)(si_row * 2 + g.page_shown()) - 0x7608));
            uint16_t dstrow = g.word((uint16_t)((uint16_t)(si_row * 2 + g.page_bg())    - 0x7608));
            uint16_t offb = (uint16_t)((uint16_t)(ax_col * 2 + 8) & 0xFFFE);
            // the VGA bytes of the span's cells within the page's 0x2B columns and 0x19 rows (a
            // wing cell of a wide view, a row below 200 px of a TALL224 level has no VGA address;
            // at 320 x 200 the span is within them)
            const uint16_t vga_bytes = (win_col < 0x2B && win_row < 0x19) ? (uint16_t)((dx_tl < (0x2B - win_col) * 2) ? dx_tl : (0x2B - win_col) * 2) : 0;
            for (int r8 = 0; vga_bytes && r8 < 8; r8++)
                v2_vga_copy_span((uint16_t)(dstrow + offb + r8 * 0x56),
                                 (uint16_t)(srcrow + offb + r8 * 0x56), vga_bytes);
            // The page lists (v2_render_funcs.h): these cells of the rotated-in background page
            // [92FB] now show what the shown page [92F9] shows there.
            v2_page_cells_copy_span(span_fs0, (int)(dx_tl >> 1), (int)ax_col, (int)si_row, fs);
        }
        v2_page_cells_copy_end();   // the page lists: one copy per shown-page record with pixels in the rotation's spans
    }
}

// sub_16ded (seg000 eips 0x6ded..0x6e74): full-viewport band render — 25 tile
// rows into all three VGA pages. Row cursor trio 9305/9307/9309 (page-role
// LUT indices), per-row page VGA addresses 930D/930F/930B ([cursor-0x7608] +
// column), then sub_16dc1 (43-tile row into the DRAW page) + sub_171dc
// (copy onto the other two pages).
void v2_vga_band_16ded(GameState& g) {
    int16_t di_y = (int16_t)g.scroll_row() - 1;                    // 0x6ded/0x6df1
    if (di_y < 0) di_y = 0;                                        // JGE loc_16df7
    uint16_t di2 = (uint16_t)di_y << 1;                            // 0x6df7
    uint16_t bx = g.word((uint16_t)(di2 - LUT_ROW_BASE)); // 0x6dfb row LUT
    g.page_rowcur_2(di2 + g.page_shown());                         // 0x6dff/0x6e03
    g.page_rowcur_3(di2 + g.page_bg());                            // 0x6e08/0x6e0c
    g.page_rowcur_1(di2 + g.page_draw());                          // 0x6e11/0x6e15
    int16_t dx_x = (int16_t)g.scroll_col() - 1;                    // 0x6e19/0x6e1d
    if (dx_x < 0) dx_x = 0;                                        // JGE loc_16e23
    bx += (uint16_t)dx_x;                                          // 0x6e23
    bx <<= 1;                                                      // 0x6e25
    uint16_t dx2 = ((uint16_t)dx_x << 1) + 8;                      // 0x6e27/0x6e29
    for (int cx = 0; cx < 0x19; cx++) {                            // 0x6e2c loc_16e2f
        uint16_t p2 = g.page_rowcur_2();
        g.page_vga_3(g.word((uint16_t)(p2 - 0x7608)) + dx2); // 930D
        uint16_t p3 = g.page_rowcur_3();
        g.page_vga_1(g.word((uint16_t)(p3 - 0x7608)) + dx2); // 930F
        uint16_t p1 = g.page_rowcur_1();
        g.page_vga_2(g.word((uint16_t)(p1 - 0x7608)) + dx2); // 930B
        v2_tile_row_16dc1(g, bx, 1);         // CALL sub_16DC1 (43-tile row, di = ds:930B)
        v2_page_copy_col_171dc(g);           // CALL sub_171DC
        bx += g.fs_page_stride();                 // 0x6e5f
        g.page_rowcur_2((uint16_t)(g.page_rowcur_2() + (2)));                   // 0x6e63
        g.page_rowcur_3((uint16_t)(g.page_rowcur_3() + (2)));                   // 0x6e68
        g.page_rowcur_1((uint16_t)(g.page_rowcur_1() + (2)));                   // 0x6e6d
    }
    // The page lists (v2_render_funcs.h): on an LVX_TALL224 level the band has the tall page's rows
    // (app/lvx.h v2_erase_rows) — the rows below the 25 painted above are fresh tiles too,
    // their records die on every page (no VGA address to paint; the composition shows the
    // map's tile where no page word was painted).
    for (int r = 0x19; r < v2_erase_rows(); r++) {
        v2_page_lists_erase_cells_all(bx, v2_erase_cols(g), 2, "16DED-tall");
        bx += g.fs_page_stride();
    }
}

// sub_16e75 (seg000 eips 0x6e75..0x6f5e): scroll-left band — one fresh tile
// COLUMN at the left viewport edge into the DRAW page + split page-copy
// bookkeeping (9311-931D), then sub_16dd9 + sub_1712b. The column index is
// [92EF]-1 with a JL bail-out that skips the render calls (the 9311-931D
// fields are already written by then — orig does the same).
void v2_vga_scroll_col_left_16e75(GameState& g) {
    uint16_t di_r = g.scroll_disp_y();                               // 0x6e75 di=[92F1]
    if ((int16_t)di_r > 0) di_r--; else di_r = 0;                    // 0x6e79 DEC/JGE
    di_r <<= 1;                                                      // 0x6e7f
    uint16_t bx_r = g.word((uint16_t)(di_r - LUT_ROW_BASE)); // 0x6e83
    uint16_t di_pg1 = di_r + g.page_shown();                         // 0x6e87 +[92F9]
    uint8_t cl_v = 0x9C;                                             // 0x6e8d
    g.page_split_1a_b(cl_v - (uint8_t)(di_pg1 % cl_v));              // 0x6e8f DIV/SUB -> 9311
    g.page_copy_dst1(g.word((uint16_t)(di_pg1 - 0x7608)));           // 0x6e97 -> 9317
    if (g.page_split_1a_b() < 0x32) {                                // 0x6e9f JNC
        g.page_split_1b_b(0x32 - g.page_split_1a_b());               // 0x6ea6 -> 9312
        g.page_split_1a_b((uint8_t)(g.page_split_1a_b() << 2)); g.page_split_1b_b((uint8_t)(g.page_split_1b_b() << 2));        // 0x6eb0/0x6eb5
        g.page_copy_src2(g.word(LUT_PAGE_ROW)); // 0x6eba -> 9319
    } else { g.page_split_1a_b(0xC8); g.page_split_1b_b(0); }  // loc_16ec4
    uint16_t di_pg2 = di_r + g.page_bg();                            // loc_16ece +[92FB]
    g.page_split_2a_b(cl_v - (uint8_t)(di_pg2 % cl_v));              // 0x6ed5 -> 9313
    g.page_copy_dst2(g.word((uint16_t)(di_pg2 - 0x7608)));           // 0x6edf -> 931B
    if (g.page_split_2a_b() < 0x32) {                                // 0x6ee7
        g.page_split_2b_b(0x32 - g.page_split_2a_b());               // 0x6eee -> 9314
        g.page_split_2a_b((uint8_t)(g.page_split_2a_b() << 2)); g.page_split_2b_b((uint8_t)(g.page_split_2b_b() << 2));        // 0x6ef8/0x6efd
        g.page_copy_src3(g.word(LUT_PAGE_ROW)); // 0x6f02 -> 931D
    } else { g.page_split_2a_b(0xC8); g.page_split_2b_b(0); }  // loc_16f0c
    uint16_t di_pg3 = di_r + g.page_draw();                          // loc_16f16 +[92F7]
    uint16_t di_vga3 = g.word((uint16_t)(di_pg3 - 0x7608)); // 0x6f1b
    uint16_t ax_col = g.scroll_disp_x();                             // 0x6f1f ax=[92EF]
    if ((int16_t)ax_col > 0) ax_col--;                               // 0x6f22 DEC
    else return;                                                     // 0x6f23 JL locret_16f5e
    bx_r += ax_col; bx_r <<= 1;                                      // 0x6f25/0x6f27
    ax_col <<= 1;                                                    // 0x6f29
    di_vga3 += ax_col + 8;                                           // 0x6f2b/0x6f2d
    g.page_copy_dst1((uint16_t)(g.page_copy_dst1() + (ax_col + 8)));               // 0x6f30/0x6f34
    g.page_copy_src2((uint16_t)(g.page_copy_src2() + (ax_col + 8)));               // 0x6f39/0x6f3d
    g.page_copy_dst2((uint16_t)(g.page_copy_dst2() + (ax_col + 8)));               // 0x6f42/0x6f46
    g.page_copy_src3((uint16_t)(g.page_copy_src3() + (ax_col + 8)));               // 0x6f4b/0x6f4f
    g.page_copy_src1(di_vga3);                                       // 0x6f54 -> 9315
    v2_tile_col_16dd9(g, bx_r);                                      // 0x6f58 CALL sub_16DD9
    v2_page_copy_row_1712b(g);                                       // 0x6f5b CALL sub_1712B
}

// sub_16f5f (seg000 eips 0x6f5f..0x7048): scroll-right band — same shape as
// 16e75 but the column is [92EF]+0x29 (right viewport edge, no bail-out) and
// page phase 1 uses [92F9], phase 2 [92FB], render target [92F7].
void v2_vga_scroll_col_right_16f5f(GameState& g) {
    uint16_t di_r = g.scroll_disp_y();                               // 0x6f5f di=[92F1]
    if ((int16_t)di_r > 0) di_r--; else di_r = 0;                    // 0x6f63 DEC/JGE
    di_r <<= 1;                                                      // 0x6f69
    uint16_t bx_r = g.word((uint16_t)(di_r - LUT_ROW_BASE)); // 0x6f6d
    uint16_t di_pg1 = di_r + g.page_shown();                         // 0x6f71 +[92F9]
    uint8_t cl_v = 0x9C;                                             // 0x6f77
    g.page_split_1a_b(cl_v - (uint8_t)(di_pg1 % cl_v));              // 0x6f79 -> 9311
    g.page_copy_dst1(g.word((uint16_t)(di_pg1 - 0x7608)));           // 0x6f81 -> 9317
    if (g.page_split_1a_b() < 0x32) {                                // 0x6f89
        g.page_split_1b_b(0x32 - g.page_split_1a_b());               // 0x6f90 -> 9312
        g.page_split_1a_b((uint8_t)(g.page_split_1a_b() << 2)); g.page_split_1b_b((uint8_t)(g.page_split_1b_b() << 2));        // 0x6f9a/0x6f9f
        g.page_copy_src2(g.word(LUT_PAGE_ROW)); // 0x6fa4 -> 9319
    } else { g.page_split_1a_b(0xC8); g.page_split_1b_b(0); }  // loc_16fae
    uint16_t di_pg2 = di_r + g.page_bg();                            // loc_16fb8 +[92FB]
    g.page_split_2a_b(cl_v - (uint8_t)(di_pg2 % cl_v));              // 0x6fc1 -> 9313
    g.page_copy_dst2(g.word((uint16_t)(di_pg2 - 0x7608)));           // 0x6fc9 -> 931B
    if (g.page_split_2a_b() < 0x32) {                                // 0x6fd1
        g.page_split_2b_b(0x32 - g.page_split_2a_b());               // 0x6fd8 -> 9314
        g.page_split_2a_b((uint8_t)(g.page_split_2a_b() << 2)); g.page_split_2b_b((uint8_t)(g.page_split_2b_b() << 2));        // 0x6fe2/0x6fe7
        g.page_copy_src3(g.word(LUT_PAGE_ROW)); // -> 931D
    } else { g.page_split_2a_b(0xC8); g.page_split_2b_b(0); }
    uint16_t di_pg3 = di_r + g.page_draw();         // +[92F7]
    uint16_t di_vga3 = g.word((uint16_t)(di_pg3 - 0x7608));
    uint16_t ax_col = g.scroll_disp_x() + 0x29;     // ax=[92EF]+0x29
    bx_r += ax_col; bx_r <<= 1;
    ax_col <<= 1;
    di_vga3 += ax_col + 8;
    g.page_copy_dst1((uint16_t)(g.page_copy_dst1() + (ax_col + 8)));
    g.page_copy_src2((uint16_t)(g.page_copy_src2() + (ax_col + 8)));
    g.page_copy_dst2((uint16_t)(g.page_copy_dst2() + (ax_col + 8)));
    g.page_copy_src3((uint16_t)(g.page_copy_src3() + (ax_col + 8)));
    g.page_copy_src1(di_vga3);                   // -> 9315
    v2_tile_col_16dd9(g, bx_r);                                      // CALL sub_16DD9
    v2_page_copy_row_1712b(g);                                       // CALL sub_1712B
    // The page lists (v2_render_funcs.h): on a wide level the column entering the VIEW at its right
    // edge lies beyond the page's column painted above — [92EF] + 0x29 plus the wing's cells
    // (engine/camera.h v2_erase_cols) — and is fresh tiles too: its records die on every page
    // (a sprite drawn there on an earlier visit of the camera; the composition shows the
    // map's tile for a wing cell, there is nothing to paint).
    if (v2_erase_cols(g) > 0x2B) {
        uint16_t bx_w = g.word((uint16_t)(di_r - LUT_ROW_BASE));
        bx_w = (uint16_t)((uint16_t)(bx_w + (uint16_t)(g.scroll_disp_x() + 0x29 + (v2_erase_cols(g) - 0x2B))) << 1);
        v2_page_lists_erase_cells_all(bx_w, v2_erase_rows(), g.fs_page_stride(), "16F5F-wing");
    }
}

// sub_17049 (seg000 eips 0x7049..0x7048+): scroll-top band — one fresh tile
// ROW at the top viewport edge; the single-row half of the 16ded shape:
// cursor trio 9305/9307/9309 + page VGA words 930D/930F/930B, then
// sub_16dc1 + sub_171dc (JMP tail).
void v2_vga_scroll_row_top_17049(GameState& g) {
    uint16_t di_r = g.scroll_disp_y();                               // 0x7049 di=[92F1]
    if ((int16_t)di_r > 0) di_r--; else di_r = 0;                    // 0x704d DEC/JGE
    di_r <<= 1;                                                      // 0x7053
    uint16_t bx_r = g.word((uint16_t)(di_r - LUT_ROW_BASE)); // 0x7057
    g.page_rowcur_2(di_r + g.page_shown()); // 0x705b -> 9305
    g.page_rowcur_3(di_r + g.page_bg());    // 0x7064 -> 9307
    g.page_rowcur_1(di_r + g.page_draw());  // 0x706d -> 9309
    uint16_t dx_col = g.scroll_disp_x();                             // 0x7075 dx=[92EF]
    if ((int16_t)dx_col > 0) dx_col--; else dx_col = 0;              // 0x7079 DEC/JGE
    bx_r += dx_col; bx_r <<= 1;                                      // 0x707f/0x7081
    dx_col = dx_col * 2 + 8;                                         // 0x7083/0x7085
    uint16_t pg1 = g.page_rowcur_2();                                // 0x7088
    g.page_vga_3(g.word((uint16_t)(pg1 - 0x7608)) + dx_col); // 930D
    uint16_t pg2 = g.page_rowcur_3();                                // 0x7096
    g.page_vga_1(g.word((uint16_t)(pg2 - 0x7608)) + dx_col); // 930F
    uint16_t pg3 = g.page_rowcur_1();                                // 0x70a4
    g.page_vga_2(g.word((uint16_t)(pg3 - 0x7608)) + dx_col); // 930B
    v2_tile_row_16dc1(g, bx_r, 0);                                   // 0x70b2 CALL sub_16DC1
    v2_page_copy_col_171dc(g);                                       // 0x70b5 JMP sub_171DC
}

// sub_170b9 (seg000 eips 0x70b9..0x7127): scroll-bottom band — same shape,
// row = [92F1]+0x17 (bottom viewport edge).
void v2_vga_scroll_row_bottom_170b9(GameState& g) {
    // 0x70bd ADD di,17h; 0x70c0 JGE: taken when the TRUE (un-truncated) sum
    // is >= 0 (SF==OF after ADD) — int32 model, not the sign of the wrapped
    // result (divergence #35 class: differs only for [92F1] >= 0x7FE9).
    int32_t sum = (int32_t)(int16_t)g.scroll_disp_y() + 0x17;
    uint16_t di_r = (sum >= 0) ? (uint16_t)sum : 0;                  // JGE / MOV di,0
    di_r <<= 1;                                                      // 0x70c5
    uint16_t bx_r = g.word((uint16_t)(di_r - LUT_ROW_BASE)); // 0x70c9
    g.page_rowcur_2(di_r + g.page_shown()); // 0x70cd -> 9305
    g.page_rowcur_3(di_r + g.page_bg());    // 0x70d6 -> 9307
    g.page_rowcur_1(di_r + g.page_draw());  // 0x70df -> 9309
    uint16_t dx_col = g.scroll_disp_x();                             // 0x70e7 dx=[92EF]
    if ((int16_t)dx_col > 0) dx_col--; else dx_col = 0;              // 0x70eb DEC/JGE
    bx_r += dx_col; bx_r <<= 1;                                      // 0x70f1/0x70f3
    dx_col = dx_col * 2 + 8;                                         // 0x70f5/0x70f7
    uint16_t pg1 = g.page_rowcur_2();                                // 0x70fa
    g.page_vga_3(g.word((uint16_t)(pg1 - 0x7608)) + dx_col); // 930D
    uint16_t pg2 = g.page_rowcur_3();                                // 0x7108
    g.page_vga_1(g.word((uint16_t)(pg2 - 0x7608)) + dx_col); // 930F
    uint16_t pg3 = g.page_rowcur_1();                                // 0x7116
    g.page_vga_2(g.word((uint16_t)(pg3 - 0x7608)) + dx_col); // 930B
    v2_tile_row_16dc1(g, bx_r, 0);                                   // 0x7124 CALL sub_16DC1
    v2_page_copy_col_171dc(g);                                       // 0x7127 JMP sub_171DC
    // The page lists (v2_render_funcs.h): on an LVX_TALL224 level the row entering the VIEW at its
    // bottom lies below the page's row painted above — [92F1] + 0x17 plus the tall page's
    // extra rows (app/lvx.h v2_erase_rows) — and is fresh tiles too: its records die on
    // every page (the composition shows the map's tile where no page word was painted).
    if (v2_erase_rows() > 0x19) {
        int32_t sum_t = (int32_t)(int16_t)g.scroll_disp_y() + 0x17 + (v2_erase_rows() - 0x19);
        uint16_t di_t = (uint16_t)((sum_t >= 0 ? (uint16_t)sum_t : 0) << 1);
        uint16_t bx_t = g.word((uint16_t)(di_t - LUT_ROW_BASE));
        uint16_t dx_t = g.scroll_disp_x();
        if ((int16_t)dx_t > 0) dx_t--; else dx_t = 0;
        bx_t = (uint16_t)((uint16_t)(bx_t + dx_t) << 1);
        v2_page_lists_erase_cells_all(bx_t, v2_erase_cols(g), 2, "170B9-tall");
    }
}

// sub_16880: clear VGA pages. Clears ALL 64KB of VGA memory (viewport + HUD + all 3 pages).
// Original: OUT(0x3C4, 0x0F02) enable all planes; REP STOSW ax=0, cx=0x8000, es=0xA000.
// Also: drawPixel(j, i, 0) for SDL surface (clears all 4 planes × 0x8000 offsets).
// V2: clear all render buffers + viewport chunk overlay (the latter acts as a persistent
// "overlay" in v2 — orig has no such persistence since orig directly writes pixels to VGA
// which gets blanked here).
void v2_clear_pages_16880(GameState& g) {
    // OUT(0x3C4, 0x0F02); // VGA sequencer: enable all 4 planes
    // REP STOSW ax=0, cx=0x8000 words (64KB) to es:0 (VGA 0xA000)
    memset(g.eng.frame.render_buf, 0, 320 * 240);
    memset(g.eng.frame.hud_buf, 0, 320 * 64);
    v2_page_lists_black();       // the page lists (v2_render_funcs.h): the wiped pages are black, they hold no sprites
    // shadow-VGA: mirror the m2c-port drawBuffer hook, NOT the DOS STOSW. The orig
    // REP STOSW (cx=0x8000 words) wipes the full 64K VGA segment, but the port
    // hook is `for (i=0; i<0x8000; i++) drawPixel(j, i, (dw)0)` — and the dw
    // OVERLOAD writes TWO bytes (i and i+1), so the covered range is
    // 0..0x8000 INCLUSIVE (0x8001 bytes per plane; №43, caught by the K3
    // unit: diffs exactly at addr 0x8000 × 4 planes). Parity target is THIS
    // binary (1712b `i <= cx` quirk class); bytes 0x8001..0xFFFF keep their
    // previous content across level init (band-scroll leftovers of the
    // previous scene survive there — verified vs real at 0x2B→0x2C).
    v2_vga_fill_span(0, 0x8001u, 0);
    // Invalidate chunk_bg backup — old level's static pixels (with old palette)
    // must NOT be restored against new level's palette → would cause wrong colors
    // (green/red flicker). New chunk_bg saved later by v2_draw_viewport_chunk if
    // the new level is intro-type.
    g.eng.frame.chunk_bg_valid = false;
}

// sub_167ff / sub_16807: VGA Mode X initialization.
// Original: INT 10h mode 13h, Mode X register setup, CRTC table load, clear VGA memory.
// DS writes: ds:0x9300 = previous video mode, ds:0x92FF = 1 (VGA initialized flag).
// VGA page address tables (ds:0x89F8 etc.) are STATIC data from EXE, already in DS.
void v2_vga_modex_init_167ff(GameState& g) {
    // INT 10h/0Fh: get current video mode → ds:0x9300
    // Original saves current mode before switching to Mode X.
    // v2 standalone: no VGA, write 0x03 (text mode, expected diff)
    g.vga_mode_byte_b(0x00);       // INT 10h/0Fh returns 0 in SDL wrapper (no real VGA mode)

    // sub_16807: set VGA Mode X. Verified with seg000 lines 14223-14309.
    // INT(0x10, ax=0x13);         // Set video mode 13h (320x200 256-color)
    // sub_1106f: clear VGA DAC palette
    // OUT(0x3C8, 0x00);           // DAC write address = 0
    // for (i=0; i<768; i++) OUT(0x3C9, 0x00);  // all 256 colors to black
    // OUT(0x3C4, 0x0604);         // Sequencer: memory mode (chain-4 off, odd/even off)
    // OUT(0x3C4, 0x0100);         // Sequencer: synchronous reset
    // OUT(0x3C2, 0xE3);           // Misc output: clock select, sync polarity
    // OUT(0x3C4, 0x0300);         // Sequencer: character map select (end reset)
    // CRTC table (14 entries at ds:0x89DC):
    //   for (i=0; i<14; i++) OUT(0x3D4, ds:[0x89DC + i*2]);  // CRT controller registers
    // IN(0x3DA);                  // Read status to reset attribute flip-flop
    // OUT(0x3C0, 0x30);           // Attribute controller: mode control
    // OUT(0x3C0, 0x61);           // Attribute controller: value (overscan)
    // OUT(0x3C4, 0x0F02);         // Sequencer: enable all 4 planes
    // REP STOSW: clear 64KB VGA memory (es=0xA000, di=0, cx=0x8000, ax=0)
    memset(g.eng.frame.render_buf, 0, 320 * 240);
    memset(g.eng.frame.hud_buf, 0, 320 * 64);
    // shadow-VGA: mirror the m2c-port drawBuffer hook (0x8000 BYTE addresses, not
    // the DOS STOSW's 0x8000 words) — same port quirk as v2_clear_pages_16880.
    {
        v2_vga_fill_span(0, 0x8000u, 0);
    }

    // ds:0x92FF = 1 (VGA mode initialized flag)
    g.vga_page_flag_b(1);
}

// sub_165aa standalone — VGA page rotation state machine.
// Extracted from v2_game_loop_post_render so callsites that only need sub_165aa
// (orig loc_12758 eip 0x2782 / 0x27A2 — cmd_type=2 dialog dispatch) can call it
// directly without the extra sub_16661 (object create/destroy on scroll) that
// v2_game_loop_post_render also runs. Bit-exact match to orig.
void v2_page_rotate_165aa(GameState& g) {
    v2_cc_v2_hit(13);   // M1 call-parity CC_165AA
        uint16_t ax = g.page_shown();   // 0x65aa
        g.page_draw(ax);                // 0x65ad
        uint16_t dx = g.page_bg();
        uint16_t si = (g.viewport_y() & 0xFFF8) >> 2;

        if (ax == 0) {
            // loc_165ef: state 0 → next pair (0x34, 0x68)
            g.page_shown(0x34);
            g.page_bg(0x68);
            uint16_t a = g.word((uint16_t)(si - 0x75D6));
            uint16_t b = g.word((uint16_t)(si - 0x75A4));
            if (a >= b) {
                g.page_shown(0x68);
                g.page_bg(0x34);
            }
        } else if (ax == 0x34) {
            // loc_16620: state 0x34 → next pair (0x68, 0)
            g.page_shown(0x68);
            g.page_bg(0);
            uint16_t a = g.word((uint16_t)(si - 0x75A2));
            uint16_t b = g.word((uint16_t)(si - 0x7570));
            if (a >= b) {
                g.page_shown(0);
                g.page_bg(0x68);
            }
        } else {
            // default: state other → next pair (0, 0x34)
            g.page_shown(0);
            g.page_bg(0x34);
            uint16_t a = g.word((uint16_t)(si - 0x760A));
            uint16_t b = g.word((uint16_t)(si - 0x75D8));
            if (a >= b) {
                g.page_shown(0x34);
                g.page_bg(0);
            }
        }
        // loc_1664f: if page changed → call sub_1df6a + flag dirty
        if (dx != g.page_bg()) {
            // Original: CALLF sub_1DF6A (position copy + VGA redraw)
            v2_dirty_obj_pos_1df6a(g);
            // Original: MOV byte ptr ds:9568h, 1
            g.sprite_force_b(1);
        }
        // ds:0x9568 is cleared by v2_late_sprites_1dd9c (via s[0x9568] = 0 at end of loop)
        // Do NOT clear it here — it must persist until sub_1DD9C reads it.
}

// sub_166e8 (seg000 eips 0x66e8..0x670f): mark the sprites that are drawn dirty
// when their X is right of the viewport left edge (fresh column scrolled in).
// Descending slot walk di=0xFE..0 (SUB di,2 / JNS).
void v2_mark_dirty_left_166e8(GameState& g) {
    uint16_t dx_vp = g.viewport_x();                 // 0x66eb dx=[44]
    for (int16_t di = 0xFE; di >= 0; di -= 2) {                       // 0x66e8 / 0x670a
        if (!(g.obj_at((uint16_t)di).spr_flags() & SPRF_ACTIVE)) continue;  // 0x66ef
        if (g.obj_at((uint16_t)di).spr_flags() & SPRF_UNSEEN) continue;  // 0x66f7
        if ((int16_t)dx_vp >= (int16_t)g.obj_at((uint16_t)di).spr_x()) continue; // 0x66ff JGE
        g.obj_at((uint16_t)di).spr_dirty_lob((uint8_t)(2));                           // 0x6705 byte
    }
}
// sub_16710 (eips 0x6710..0x673b): same, X right of viewport+0x121 (JLE skip).
void v2_mark_dirty_right_16710(GameState& g) {
    uint16_t dx_vp = g.viewport_x() + (uint16_t)(g.eng.view_w - 0x1F);   // 0x6713/0x6717 (0x121 = W - 0x1F)
    for (int16_t di = 0xFE; di >= 0; di -= 2) {
        if (!(g.obj_at((uint16_t)di).spr_flags() & SPRF_ACTIVE)) continue;
        if (g.obj_at((uint16_t)di).spr_flags() & SPRF_UNSEEN) continue;
        if ((int16_t)dx_vp <= (int16_t)g.word((uint16_t)(di + OBJ_SPRITE_Y - 0x100))) continue; // 0x672b JLE, [di+64D]
        g.obj_at((uint16_t)di).spr_dirty_lob((uint8_t)(2));                               // 0x6731
    }
}
// loc_16694 / loc_166bc (Y twins inside sub_16661): viewport_Y and
// viewport_Y+0x91 against [di+74D].
void v2_mark_dirty_top_16694(GameState& g) {
    uint16_t dx_vp = g.viewport_y();                 // 0x6697 dx=[46]
    for (int16_t di = 0xFE; di >= 0; di -= 2) {
        if (!(g.obj_at((uint16_t)di).spr_flags() & SPRF_ACTIVE)) continue;
        if (g.obj_at((uint16_t)di).spr_flags() & SPRF_UNSEEN) continue;
        if ((int16_t)dx_vp >= (int16_t)g.obj_at((uint16_t)di).spr_y()) continue; // 0x66ab JGE
        g.obj_at((uint16_t)di).spr_dirty_lob((uint8_t)(2));                           // 0x66b1
    }
}
void v2_mark_dirty_bottom_166bc(GameState& g) {
    uint16_t dx_vp = g.viewport_y() + 0x91;          // 0x66bf/0x66c3
    for (int16_t di = 0xFE; di >= 0; di -= 2) {
        if (!(g.obj_at((uint16_t)di).spr_flags() & SPRF_ACTIVE)) continue;
        if (g.obj_at((uint16_t)di).spr_flags() & SPRF_UNSEEN) continue;
        if ((int16_t)dx_vp <= (int16_t)g.obj_at((uint16_t)di).spr_y()) continue; // 0x66db JLE
        g.obj_at((uint16_t)di).spr_dirty_lob((uint8_t)(2));                           // 0x66dd
    }
}

// v2 full frame render helper — callable from anywhere in game loop.
// Reads from shadow DS/tilemap/sprites — no real DS dependency.

void v2_do_render(GameState& g) {
    V2CoopExecGuard _coop_render(g.eng.coop, 0xFFFF);   // co-op: rendering is never on behalf of an object (the op 41 wait loop renders from inside the talker's execution)
    v2_draw_tiles();
    v2_pixwatch_stage("p1-tiles");
    v2_draw_sprites();
    v2_pixwatch_stage("p1-sprites");
    v2_glyph_flush_1e0c7(g);                // CALLF sub_1E0C7 (DS side effects before UI render)
    v2_draw_ui();

    v2_probe_render_count();                // the first five passes, then every 120th up to 3600
}

// ======================================================================
// sub_16775: VGA page flip (eip 0x6775-0x67FE)
// ======================================================================
// Original: compute VGA CRTC start address from viewport + scroll + page offset.
// Write CRTC registers (OUT 0x3D4), save viewport/scroll state, set word_3287C=1.
// sub_1797b (render callback) fires from VGA vsync: pixel panning + DEC word_3287C + palette.
// v2: word_3287C=1 triggers dispatch in next v2_vsync_wait_10130 call.
// ======================================================================
void v2_page_flip_16775(GameState& g) {
    v2_cc_v2_hit(1);   // M1 call-parity CC_16775
    v2_probe_frame_sum();                   // V2_FRAMESUM=1: a CRC of the frame at every page flip
    v2_probe_flip(g, __builtin_return_address(0));   // V2_FLIPTRACE: every flip with its context and the loop that flipped
    {
        // Groove trap: always record (user decision 2026-07-22 — keep the
        // trap armed so a rare anomalous run leaves its trace on disk).
        // the engine's game_frame: engine/engine.h
        v2_flipring_push(1, (uint16_t)g.eng.game_frame,
                         g.vsync_count(), g.level(),
                         __builtin_return_address(0));
    }
    g.eng.pageflip_count++;
    // shadow-VGA: v2 CRTC — the exact sub_16775 computation on SHADOW DS at this
    // phase point (seg000 eips 0x6775..: y/x eff clamp, flat page LUT, +8).
    {
        uint16_t y_disp = g.viewport_y(), y_some = g.shake_y();
        uint16_t y_lvl  = g.scroll_limit_y();
        uint16_t x_disp = g.viewport_x(), x_some = g.shake_x();
        uint16_t x_lvl  = g.scroll_limit_x();
        uint16_t page   = g.page_shown();
        uint16_t y_off = (uint16_t)(y_disp + y_some);
        if (y_off > y_lvl) y_off = (uint16_t)(y_disp - y_some);
        uint16_t x_off = (uint16_t)(x_disp + x_some);
        if (x_off > x_lvl) x_off = (uint16_t)(x_disp - x_some);
        uint16_t y_hi = g.word((uint16_t)(LUT_PAGE_ROW + page + ((y_off >> 3) * 2)));
        uint16_t y_lo = g.word((uint16_t)(LUT_SUBROW + (y_off & 7) * 2));
        g.eng.video.crtc = (uint16_t)(y_lo + y_hi + (x_off >> 2) + 8);
        g.eng.video.pan  = (uint8_t)(x_off & 3);
    }
    // VGA page flip registers:
    // PUSHF; CLI;
    // OUT(0x3D4, 0x0D | (bl << 8));  // CRTC start address low
    // OUT(0x3D4, 0x0C | (bh << 8));  // CRTC start address high
    // POPF;
    // ds:0x92EE = x_low_bits * 2;  // pixel panning value
    // sub_1797b (render callback, called from vsync interrupt):
    //   OUT(0x3C0, 0x33);            // attribute controller: pixel panning register
    //   OUT(0x3C0, byte_317CE);      // pixel panning value
    // DS writes (verified from set_display_memory_addr, lines 1111-1183):
    // Pixel panning: x_offset = vp_x + scroll_x, clamp to level size, extract low 2 bits
    {
        uint16_t x_disp = g.viewport_x();
        uint16_t x_some = g.shake_x();
        uint16_t x_level_size = g.scroll_limit_x();
        uint16_t x_offset = x_disp + x_some;
        if (x_offset > x_level_size)
            x_offset = x_disp - x_some;
        uint8_t x_low_bits = x_offset & 0x3;
        g.pixel_pan_b(x_low_bits * 2);
    }
    g.vsync_count(1);                           // word_3287C = 1
    g.saved_vp_x(g.viewport_x());               // save viewport X
    g.saved_vp_y(g.viewport_y());               // save viewport Y
    g.scroll_disp_x(g.scroll_col());             // scroll row state
    g.scroll_disp_y(g.scroll_row());             // scroll col state
    // The frame of this flip = the shown page [92F9]: tiles at the camera, the page's
    // sprite list, flagged tiles, UI (v2_render_funcs.h, the page lists). Composed here, at the
    // orig's publish point, in both builds — the flips of the blocking loops included.
    v2_probe_pagelist_flip(g);              // V2_PAGELIST_TRACE=<hex slot>: the slot's words at the flip
    v2_compose_page(g.word(0x92F9));
    // VGA buffer swap (equivalent of page flip)
    v2_swap_render_buf(g);
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/video.inc"
#endif
