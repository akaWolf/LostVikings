// palette.cpp — the palette: fades, the cycling animations, the UI colours, the DAC writes.
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include "engine/palette.h"
#include "app/lvx.h"
#include "debug/probes.h"
#include "engine/engine.h"
#include "engine/fntest.h"
#include "engine/loop.h"
#include "engine/video.h"
#include "v2_callcount.h"   // M1 call-parity
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_lvx.h"
#include "v2_obj_view.h"
#include "v2_render_funcs.h"

// sub_10fe6: write full palette to VGA DAC. Reads 768 bytes from ds:0x8202 —
// the asm HARDCODES the source (0x0FEC: MOV si, 8202h); word_303E0 is only the
// source pointer of the sub_10ffc partial animation bursts, NOT of this full
// upload. (An earlier comment here claimed [word_303E0] — wrong.)
// Original: OUT 0x3C8=0 (start color), REP OUTSB 0x300 bytes to port 0x3C9, then setPalette().
// For v2: palette in shadow DS at 0x8202, applied by render callback. DS write: word_303DE=0.
void v2_pal_dac_write_10fe6(GameState& g) {
    g.pal_req(0); // word_303DE = 0 (palette write complete)
    // Original VGA DAC write:
    // OUT(0x3C8, 0);  // start at color 0
    // REP OUTSB ds:0x8202, 0x300 bytes → port 0x3C9
    // for (i=0; i<256; i++) setPalette(i, ds[0x8202+i*3+0]<<2, ds[0x8202+i*3+1]<<2, ds[0x8202+i*3+2]<<2);
    // v2 shadow DAC: full upload, source hardcoded ds:0x8202.
    memcpy(g.eng.video.dac, g.pal_out_bytes(), 768);
}

// sub_10ffc: palette animation (underwater/lava cycling). Processes 8 animation slots (bx=7→0).
// Each slot: check enable flag, copy timer, compute color range, write partial palette to VGA DAC.
// DS writes: [bx+0x258C] = timer copy, word_303DE = 0. VGA: OUT + setPalette for affected ranges.
void v2_pal_anim_10ffc(GameState& g) {
    g.pal_req(0); // word_303DE = 0
    uint16_t pal_base = g.pal_src_ptr(); // word_303E0 = palette data pointer
    for (int16_t bx = 7; bx >= 0; bx--) {
        uint8_t mask = g.byte_or_lut_bat(bx);                 // bit mask from table: [bx-6C44h]
        if (!(g.pal_anim_en_b() & mask)) continue;            // byte_2AA63: animation enable bits
        if (g.pal_anim_timer_bat(bx) != 0) continue;          // timer not zero → skip
        g.pal_anim_timer_bset(bx, g.pal_anim_reload_bat(bx)); // reset timer from reload value
        uint8_t end_color = g.pal_anim_end_bat(bx);
        uint8_t start_color = g.pal_anim_start_bat(bx);
        // Orig 0x1023: MOVZX cx,byte[259C]; SUB cl,[2594] — 8-bit SUB (CH stays 0);
        // JZ next (ZF of the BYTE) / JS loc_1104d (SF = BIT 7 of the byte result).
        // NOT an int16 model: end=0x00,start=0xFF gives diff8=0x01, SF=0 → the
        // POSITIVE path runs with count=2 and DAC index wrapping 0xFF→0x00
        // (unit-34 finding: the old int16 range sent this to the negative path).
        uint8_t diff8 = (uint8_t)(end_color - start_color);
        if (diff8 == 0) continue;
        // Both branches are pure VGA DAC writes (OUT 0x3C8/0x3C9), no DS effects:
        // bit7=0: OUT(0x3C8, start_color); count=diff8+1 (INC cx, ch=0); REP OUTSB
        //         count*3 bytes from ds:[word_303E0 + start_color*3].
        // bit7=1 (loc_1104d): NEG cl → count=(uint8)(start-end)+1; OUT(0x3C8, end);
        //         REP OUTSB count*3 bytes from ds:[word_303E0 + end_color*3]:
        //         `MOV al,[bx+259C]` overwrites AL while AH is still 0 from
        //         `MOV ax,cx` (count <= 255), so AX = end color and
        //         si = ax*3 + [303E0] = the window itself. (An earlier mirror
        //         read this as count*3 — a misread that froze the level-2 lift
        //         arrows on constant colors 4..7 instead of the rotating
        //         75..78 window.)
        // v2 shadow DAC: mirror both bursts from SHADOW data. Source can
        // be 0x7F02 (word_303E0) — NOT 0x8202 — which is why the old "screen =
        // 0x8202 snapshot" display model diverged (V2-PAL-DIVERGE idx 0x71).
        // DAC slot autoincrement wraps 8-bit; (slot*3+i)%768 is byte-exact for it
        // (768 = 256*3 keeps the 3-phase alignment).
        if (!(diff8 & 0x80)) {
            uint16_t count = (uint16_t)diff8 + 1;
            for (uint16_t i = 0; i < count * 3; i++)
                g.eng.video.dac[(start_color * 3 + i) % 768] =
                    g.byte((uint16_t)(pal_base + start_color * 3 + i));
        } else {
            uint16_t count = (uint16_t)(uint8_t)(0 - diff8) + 1;
            for (uint16_t i = 0; i < count * 3; i++)
                g.eng.video.dac[(end_color * 3 + i) % 768] =
                    g.byte((uint16_t)(pal_base + end_color * 3 + i));
        }
    }
}

// sub_10fa0: palette fade to black. Blocking render loop bx=0→0x45.
// sub_10f03: palette shading — reads ds:0x7F02 (source palette), writes ds:0x8202 (shaded palette).
// Subtracts shade bytes (ds:0x342-0x347) from each RGB component, clamps to [0, 0x3F].
static void v2_pal_shade_10f03(GameState& g) {
    uint8_t r_shade = g.pal_shade_r_b() | g.pal_shade_r2_b();
    uint8_t g_shade = g.pal_shade_g_b() | g.pal_shade_g2_b();
    uint8_t b_shade = g.pal_shade_b_b() | g.pal_shade_b2_b();
    for (int i = 0; i < 0x100; i++) {                    // the source palette's colour i → the output palette's
        int r = g.pal_src_bat(3 * i)     - r_shade; if (r < 0) r = 0; if (r >= 0x40) r = 0x3F; g.pal_out_bset(3 * i,     (uint8_t)r);
        int gr = g.pal_src_bat(3 * i + 1) - g_shade; if (gr < 0) gr = 0; if (gr >= 0x40) gr = 0x3F; g.pal_out_bset(3 * i + 1, (uint8_t)gr);
        int b = g.pal_src_bat(3 * i + 2) - b_shade; if (b < 0) b = 0; if (b >= 0x40) b = 0x3F; g.pal_out_bset(3 * i + 2, (uint8_t)b);
    }
}
void v2_pal_fade_seq_10fa0(GameState& g) {
    // Fade to black — bx from 0 up to 0x45, 70 iterations (orig 2141-2155).
    // №51: the orig-side "bx = 0x45" debug override has been REMOVED (note at
    // seg000 eip 0xFA1) — the full fade loop is the original behaviour; v2's
    // single-iteration copy was matching the stale hack (M1 call-parity).
    for (uint16_t bx = 0; bx <= 0x45; bx++) {
        g.pal_shade_r_b((uint8_t)bx); // byte_28822
        g.pal_shade_g_b((uint8_t)bx); // byte_28823
        g.pal_shade_b_b((uint8_t)bx); // byte_28824
        v2_pal_shade_10f03(g);                    // sub_10f03: palette shading → ds:0x8202
        v2_probe_ladder_req4(1);
        g.pal_req(4);       // word_303DE = 4 (request palette write)
        g.pal_src_ptr(DS_PAL_OUT);  // word_303E0 = shaded palette pointer
        // Original: CALL sub_16775; CALL sub_10130
        v2_page_flip_16775(g);                  // sub_16775: page flip DS writes
        v2_vsync_wait_10130(g);                  // sub_10130: vsync + palette dispatch (DS: DEC A39C)
    }
    g.pal_shade_r_b(0);                                                       // MOV byte_28822, 0
    g.pal_shade_g_b(0);                                                       // MOV byte_28823, 0
    g.pal_shade_b_b(0);                                                       // MOV byte_28824, 0
    g.pal_src_ptr(DS_PAL_OUT);                                                // MOV word_303E0, 8202h
}

// sub_10255 (seg000 eip 0x0255-0x02AC): rotate one 3-byte palette entry from
// cur=[si+0x259C] to end=[si+0x2594] inside the table at ds:dx. The entry at
// cur*3+dx is saved to word_309e4/byte_309e6 (ds:0x8504-0x8506), the block
// between them shifts down 3 bytes (REP MOVSB forward, DF=0, cx = end*3 -
// cur*3 wrapped uint16), the saved entry lands at end*3+dx. The byte loop IS
// the REP MOVSB model: 16-bit pointer wrap included, so orig-UB inputs
// (end < cur → huge wrapped count) replicate exactly too.
// The order of the reads and the stores is the original's: cur is read
// (0258), the entry's three bytes go to 8504h..8506h one after another — each
// read after the store before it (0269..0277) — and only then end is read
// (027C): with si = 5F70h..5F72h it is one of the bytes just stored. (Both
// indices were read at the top; nothing the game passes — si = 0..7 from
// sub_101be — tells the two orders apart.)
static void v2_pal_rotate_fwd_10255(GameState& g, uint16_t si, uint16_t dx) {
    const uint8_t cur = g.pal_anim_end_bat(si);                             // 0258 mov al, [si+259Ch]; 025C..0262: ax = al * 3
    uint16_t di = (uint16_t)((uint16_t)((uint16_t)cur * 3) + dx);           // 0265 mov di, ax / 0267 add di, dx
    g.byte_save_0_b(g.byte(di));                                            // 0269 mov al, [di]   / 026B byte ptr word_309E4   = al
    g.byte_save_1_b(g.byte((uint16_t)(di + 1)));                            // 026E mov al, [di+1] / 0271 byte ptr word_309E4+1 = al
    g.byte_save_2_b(g.byte((uint16_t)(di + 2)));                            // 0274 mov al, [di+2] / 0277 byte_309E6            = al
    const uint8_t endi = g.pal_anim_start_bat(si);                          // 027C mov al, [si+2594h]; 0280..0286: ax = al * 3
    uint16_t cx = (uint16_t)((uint16_t)((uint16_t)endi * 3 + dx) - di);     // 0289 add ax, dx / 028B mov cx, ax / 028D sub cx, di
    uint16_t src = (uint16_t)(di + 3);                                      // 0293 mov si, di / 0295 add si, 3
    // Every byte the move and the three stores put into the DS goes to the member that owns it at once: a
    // wrapped count walks the move over other fields — the saved entry at 8504h..8506h among them, which the
    // stores below read back.
    while (cx--) { g.byte(di, g.byte(src)); di++; src++; }                   // 0298 rep movsb (DF=0)
    g.byte(di, g.byte_save_0_b());                                           // 029A/029D [di]   = byte ptr word_309E4
    g.byte((uint16_t)(di + 1), g.byte_save_1_b());                           // 029F/02A2 [di+1] = byte ptr word_309E4+1
    g.byte((uint16_t)(di + 2), g.byte_save_2_b());                           // 02A5/02A8 [di+2] = byte_309E6
}

// sub_1020f (seg000 eip 0x020F-0x0254): the inverse rotate — entry at
// cur*3+dx saved (WORD read [di] → word_309e4, byte [di+2] → byte_309e6),
// block shifts up 3 bytes backwards (STD; REP MOVSB with cx = (cur-end)*3
// wrapped, si=di-1, di=di+2), then the saved entry is written at [di-2]
// (WORD) / [di] (byte) where di ended at end*3+dx+2.
// The order is the original's here too: cur is read for di (0210), the entry
// is saved — the WORD at [di] read whole and then stored whole into 8504h
// (021D/021F: with di = 8503h the second byte read is the old one, not the
// one the first store put there; at di = FFFFh its high byte is the byte
// behind the segment), then the byte — and after that cur is read AGAIN and
// end for the count (0228/022D): with si = 5F68h..5F72h they are bytes just
// stored. The saved word goes back whole as well (0248/024B).
static void v2_pal_rotate_back_1020f(GameState& g, uint16_t si, uint16_t dx) {
    const uint8_t cur = g.pal_anim_end_bat(si);                             // 0210 movzx ax, byte ptr [si+259Ch]
    const uint16_t di0 = (uint16_t)((uint16_t)((uint16_t)cur * 3) + dx);    // 0215..021B: di = ax * 3 + dx
    g.word(DS_BYTE_SAVE_0, g.word(di0));                                    // 021D mov ax, [di] / 021F mov word_309E4, ax
    g.byte_save_2_b(g.byte((uint16_t)(di0 + 2)));                           // 0222 mov al, [di+2] / 0225 mov byte_309E6, al
    const uint8_t cur2 = g.pal_anim_end_bat(si);                            // 0228 movzx cx, byte ptr [si+259Ch]
    const uint8_t endi = g.pal_anim_start_bat(si);                          // 022D movzx ax, byte ptr [si+2594h]
    uint16_t cx = (uint16_t)((uint16_t)((uint16_t)cur2 - (uint16_t)endi) * 3);   // 0232 sub cx, ax; 0234..0238: cx = cx * 3
    uint16_t sp = (uint16_t)(di0 - 1);                                      // 023C mov si, di / 0241 sub si, 1
    uint16_t dp = (uint16_t)(di0 + 2);                                      // 023E add di, 2
    // The stores go to the members at once, as in v2_pal_rotate_fwd_10255.
    while (cx--) { g.byte(dp, g.byte(sp)); dp--; sp--; }                    // 0244 std / 0245 rep movsb / 0247 cld
    g.word((uint16_t)(dp - 2), g.word(DS_BYTE_SAVE_0));                     // 0248 mov ax, word_309E4 / 024B mov [di-2], ax
    g.byte(dp, g.byte_save_2_b());                                          // 024E mov al, byte_309E6 / 0251 mov [di], al
}

// sub_101be (seg000): Palette cycling for UI elements.
// Verified with seg000 lines 2086-2148.
// Iterates 8 palette channels (si=7 down to 0).
// For each: checks mask (byte_2AA63 at ds:0x2583), counter at [si+0x258C].
// If counter reaches 0: rotates 3-byte palette entries (sub_10255 for cur<end:
// block shifts down, saved entry lands at end; sub_1020f for cur>end: the reverse).
// DS writes: DEC [si+0x258C], word_303DE=2, palette buffer rotations at ds:0x8202+ area.
// UX stage 1 tail (2026-09-05): the console's palette-animation timers tick
// once per 3 frames (20 Hz) — 60 fps Mednafen recordings of the attract
// scenes: Prehistoria grass (reload 2) steps every 6 frames in 32256 of 32256
// intervals, Egypt torches (reload 2) every 6, the Factory letter light
// (reload 1) every 3 — while sub_101be decrements them every 70 Hz tick. LVX
// slots flagged LVX_PALTICK3 (the five Genesis scenes) run the decrement on a
// time-true accumulator: +2 per tick, one console tick at 7 (= 3.5 ticks =
// 3 frames at 60 Hz), the same model as the autoscroll layer; non-tick
// frames do nothing, like the console's. Canonical slots carry no flag —
// their behaviour is byte-identical to before. Reset on level load.
// (The accumulator is the engine's pal_tick_acc, engine/engine.h: it is the world's state as much as the timers it
// paces, and travels with the state image.)
void v2_pal_ui_cycle_101be(GameState& g) {
    if (v2_lvx_flags(g.level()) & LVX_PALTICK3) {
        g.eng.pal_tick_acc = (uint8_t)(g.eng.pal_tick_acc + 2);
        if (g.eng.pal_tick_acc < 7) return;
        g.eng.pal_tick_acc = (uint8_t)(g.eng.pal_tick_acc - 7);
    }
    v2_probe_ladder_cycle_enable(g);                                // V2_LADDER_TRACE: every change of the pal_anim enable mask
    if (g.pal_anim_en_b() == 0)                                     // TEST byte_2AA63, 0FFh; JZ loc_1020b
        return;                                                     // early exit — NO word_303DE write
    for (int16_t si = 7; si >= 0; si--) {                           // si=7; DEC si; JNS
        uint8_t mask = g.pal_anim_en_b();                           // byte_2AA63
        if (!(g.byte_or_lut_bat(si) & mask)) continue;              // TEST [si-6C44h], al; JZ
        if (g.pal_anim_timer_bat(si) == 0) continue;                // TEST [si+258Ch]; JZ
        g.pal_anim_timer_bset(si, (uint8_t)(g.pal_anim_timer_bat(si) - 1));   // DEC [si+258Ch]
        if (g.pal_anim_timer_bat(si) != 0) continue;                // JNZ skip
        // Counter reached 0: rotate palette entries
        uint8_t cur_idx = g.pal_anim_end_bat(si);                             // [si+259Ch] = current
        uint8_t end_idx = g.pal_anim_start_bat(si);                           // [si+2594h] = end
        v2_probe_ladder_cycle_rot(g, si, cur_idx, end_idx);                   // V2_LADDER_TRACE: every slot rotation
        // word_309e4 is at linear 0x309E4 = ds:0x8504 (NOT 0x7944).
        if (cur_idx < end_idx) {
            // orig: mov dx,8202h; call sub_10255; mov dx,7F02h; call sub_10255
            v2_pal_rotate_fwd_10255(g, (uint16_t)si, DS_PAL_OUT);
            v2_pal_rotate_fwd_10255(g, (uint16_t)si, DS_PAL_SRC);
        } else {
            // orig: mov dx,8202h; call sub_1020F; mov dx,7F02h; call sub_1020F
            v2_pal_rotate_back_1020f(g, (uint16_t)si, DS_PAL_OUT);
            v2_pal_rotate_back_1020f(g, (uint16_t)si, DS_PAL_SRC);
        }
        // (The rotates store every byte into the member that owns it: nothing is refreshed after them.)
    }
    g.pal_req(2);                                        // word_303DE = 2
}

// sub_1C8F1 (seg003): flagged tile rendering — FS side effects only.
// Original: seg003 lines 27-64 (eip 0x00C1..0x0108).
// Iterates viewport tiles (0x2B×0x19), checks fs:[di] for bits 9 and 1.
// If both set: AND fs:[di], ax (caller passes ax=0xFFFE, clears bit 0).
// sub_10e99: Palette color correction.
// Copies ds:0x7F02 → ds:0x8202 (256×3 bytes = 768 bytes) with color offset adjustment.
// Color offsets: R = ds:0x342 | ds:0x345, G = ds:0x343 | ds:0x346, B = ds:0x344 | ds:0x347.
// First 16 colors: 3 corrected + 45 raw bytes. Remaining 240 colors: 3 corrected each.
// Exact replica of seg000 sub_10e99 (eip 0x0E99..0x0F5C).
void v2_pal_correct_10e99(GameState& g) {
    // Exact replica of seg000 sub_10e99 (lines 1961-2034).
    // Color 0: 3 corrected bytes. Colors 1-15: 45 raw bytes. Colors 16-255: 240×3 corrected.
    uint8_t r_off = g.pal_shade_r_b() | g.pal_shade_r2_b();
    uint8_t g_off = g.pal_shade_g_b() | g.pal_shade_g2_b();
    uint8_t b_off = g.pal_shade_b_b() | g.pal_shade_b2_b();

    uint32_t at = 0;   // the byte of both palettes the copy stands at: the source's (ds:7F02h) read, the output's (ds:8202h) stored

    // Color 0: corrected. Exact 8086 model (unit 56, div #23): SUB al,off is
    // 8-BIT; JNS clamps on the sign of the WRAPPED result (bit 7), then
    // TEST al,0x40 saturates on bit 6 — NOT a true-difference clamp (differs
    // when source/offset exceed 0x3F; live DAC data never does).
    {
        uint8_t d = (uint8_t)(g.pal_src_bat(at) - r_off);
        if (d & 0x80) d = 0;
        if (d & 0x40) d = 0x3F;
        g.pal_out_bset(at, d);
        d = (uint8_t)(g.pal_src_bat(at + 1) - g_off);
        if (d & 0x80) d = 0;
        if (d & 0x40) d = 0x3F;
        g.pal_out_bset(at + 1, d);
        d = (uint8_t)(g.pal_src_bat(at + 2) - b_off);
        if (d & 0x80) d = 0;
        if (d & 0x40) d = 0x3F;
        g.pal_out_bset(at + 2, d);
    }
    // Colors 1-15: 45 raw bytes (CMP cx, 0xF1 → MOV cx, 0x2D → LODSB/STOSB loop)
    for (uint32_t i = 0; i < 0x2D; i++) g.pal_out_bset(at + 3 + i, g.pal_src_bat(at + 3 + i));
    at += 3 + 0x2D;

    // Colors 16-254: 239 corrected (MOV cx, 0xF0 → LOOP: DEC cx first, 239 iterations)
    // Color 255 is NOT processed in original (LOOP exits at cx=0 before body runs).
    for (int i = 0; i < 239; i++) {
        uint8_t d = (uint8_t)(g.pal_src_bat(at) - r_off);   // 8-bit SUB + JNS/TEST 0x40 (see color 0)
        if (d & 0x80) d = 0;
        if (d & 0x40) d = 0x3F;
        g.pal_out_bset(at, d);

        d = (uint8_t)(g.pal_src_bat(at + 1) - g_off);
        if (d & 0x80) d = 0;
        if (d & 0x40) d = 0x3F;
        g.pal_out_bset(at + 1, d);

        d = (uint8_t)(g.pal_src_bat(at + 2) - b_off);
        if (d & 0x80) d = 0;
        if (d & 0x40) d = 0x3F;
        g.pal_out_bset(at + 2, d);

        at += 3;
    }
    // OUT(0x3C8, 0); OUT(0x3C9, palette[0..767]); — VGA palette write, commented for v2
}

// sub_1450b (450B..452F): the first shade on: al, si, di — red, green, blue — doubled into ds:342h..344h, the palette asked
// for anew, from the shaded copy.
void v2_shade_on_1450b(GameState& g, uint8_t al, uint16_t si, uint16_t di) {
    v2_cc_v2_hit(CC_1450B);   // M1 wave-2
    g.pal_shade_r_b((uint8_t)(al << 1));                                // SHL al, 1; MOV ds:342h, al
    g.pal_shade_g_b((uint8_t)((uint8_t)si << 1));                       // SHL al, 1; MOV ds:343h, al
    g.pal_shade_b_b((uint8_t)((uint8_t)di << 1));                       // SHL al, 1; MOV ds:344h, al
    g.pal_flags_b(g.pal_flags_b() | PALF_SHADE);                        // OR byte ptr ds:7EFDh, 1
    v2_probe_ladder_req4(2);
    g.pal_req(4);                                                       // MOV word ptr ds:7EFEh, 4
    g.pal_src_ptr(DS_PAL_OUT);                                          // MOV word ptr ds:7F00h, 8202h
    v2_pal_correct_10e99(g);                                            // JMP sub_10E99: 768 bytes to ds:8202h
}

// sub_14590 (4590..45B2): the first shade off again; with the second one off too the DAC goes back to the palette as it
// is. (Behind the question whether to give up, where sub_1450b put it on, and the scripts' opcode 3Eh.)
void v2_shade_off_14590(GameState& g) {
    v2_cc_v2_hit(CC_14590);   // M1 wave-2
    g.pal_shade_r_b(0);                                                 // MOV byte ptr ds:342h, 0
    g.pal_shade_g_b(0);                                                 // MOV byte ptr ds:343h, 0
    g.pal_shade_b_b(0);                                                 // MOV byte ptr ds:344h, 0
    g.pal_flags_b(g.pal_flags_b() & (uint8_t)~PALF_SHADE);              // AND byte ptr ds:7EFDh, 0FEh
    if (g.pal_flags_b() == 0) g.pal_src_ptr(DS_PAL_SRC);                // JNZ; MOV word ptr ds:7F00h, 7F02h
    v2_probe_ladder_req4(4);
    g.pal_req(4);                                                       // MOV word ptr ds:7EFEh, 4
    v2_pal_correct_10e99(g);                                            // JMP sub_10E99
}

// sub_10f5d (eips 0xF5D..0xF9F): palette fade-in — bx from 0x46 down to 0
// (71 steps): shade bytes [342/343/344] = bl -> sub_10F03 -> PAL_REQ=4 +
// SRC_PTR=0x8202 -> sub_16775 -> sub_10130 (the vsync DECs 0xA39C AND
// dispatches the palette write). After the loop: shade = 0 and [303E0] =
// 0x7F02 (normal palette mode). №51: the full 71-iteration loop is the orig
// behaviour — the seg000-side "bx = 0" debug override has been removed.
void v2_pal_fade_in_10f5d(GameState& g) {
    for (int16_t bx = 0x46; bx >= 0; bx--) {
        g.pal_shade_r_b((uint8_t)bx);
        g.pal_shade_g_b((uint8_t)bx);
        g.pal_shade_b_b((uint8_t)bx);
        v2_pal_shade_10f03(g);                       // sub_10F03: shade -> ds:0x8202
        v2_probe_ladder_req4(3);
        g.pal_req(4);            // word_303DE = 4 (request)
        g.pal_src_ptr(DS_PAL_OUT); // word_303E0 = 0x8202
        v2_page_flip_16775(g);
        v2_vsync_wait_10130(g);
    }
    g.pal_shade_r_b(0);
    g.pal_shade_g_b(0);
    g.pal_shade_b_b(0);
    g.pal_src_ptr(DS_PAL_SRC);   // word_303E0 = 0x7F02 (normal)
}

// The function tests' wrappers over this file's replicas (engine/fntest.h): compiled in test mode only.
#ifndef V2_ONLY
#include "engine/fntest/palette.inc"
#endif
