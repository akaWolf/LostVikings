// video.h — what video.cpp gives the other files: the VGA side: the pages and their tiles, the scroll bands, the
// sprite engine of seg003, the glyph layer, the page flip.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState

void v2_vga_mode_restore_1686f(GameState& g);   // sub_1686f (seg000): VGA mode restore on exit.
// sub_172D3, sub_17337: the developers' prints of a word on a monochrome screen, B000:0000 (nothing calls them: the function tests do)
void v2_mono_digits_172d3(GameState& g, uint16_t ax, uint16_t dx);
void v2_mono_print_17337(GameState& g, uint16_t ax);
void v2_vga_tile_1689e(GameState& g, uint16_t tile_word, uint16_t di_vga);
void v2_dirty_tile_scan_1c8f1(GameState& g, uint16_t ax_mask);
void v2_glyph_flush_1e0c7(GameState& g);   // sub_1E0C7 (seg003): UI glyph rendering.
void v2_bg_latch_1de05(GameState& g);
bool v2_sprite_visible_1cdef(const GameState& g, int16_t slot);   // sub_1CDEF (seg003): is a marked cell under the sprite
void v2_late_sprites_1dd9c(GameState& g);
void v2_vga_band_16ded(GameState& g);
void v2_vga_scroll_col_left_16e75(GameState& g);
void v2_vga_scroll_col_right_16f5f(GameState& g);
void v2_vga_scroll_row_top_17049(GameState& g);
void v2_vga_scroll_row_bottom_170b9(GameState& g);
void v2_clear_pages_16880(GameState& g);   // sub_16880: clear VGA pages.
void v2_vga_modex_init_167ff(GameState& g);   // sub_167ff / sub_16807: VGA Mode X initialization.
void v2_page_rotate_165aa(GameState& g);   // sub_165aa standalone — VGA page rotation state machine.
void v2_mark_dirty_left_166e8(GameState& g);
// sub_16710 (eips 0x6710..0x673b): same, X right of viewport+0x121 (JLE skip).
void v2_mark_dirty_right_16710(GameState& g);
void v2_mark_dirty_top_16694(GameState& g);
void v2_mark_dirty_bottom_166bc(GameState& g);
void v2_do_render(GameState& g);
void v2_page_flip_16775(GameState& g);
