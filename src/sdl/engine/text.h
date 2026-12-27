// text.h — what text.cpp gives the other files: text boxes and the dialogue command queue.
#pragma once
#include <cstdint>
#include "v2_gamestate.h"   // GameState

// sub_1241e: write single glyph to glyph buffer.
void v2_glyph_put_1241e(GameState& g, uint8_t ch, uint16_t& si_col, uint16_t di_row);
// sub_12515: lookup text string pointer from seg001 index table.
void v2_text_lookup_12515(GameState& g, uint16_t ax);
void v2_text_dims_12529(GameState& g, uint16_t& bx);   // sub_12529: read text dimensions from seg001.
void v2_text_align_12549(GameState& g, uint16_t ax);   // sub_12549: set text alignment offsets based on parameter.
// sub_12388: draw text box frame to glyph buffer.
void v2_text_frame_12388(GameState& g, uint16_t si, uint16_t di, uint8_t align);
void v2_text_render_124c5(GameState& g, uint16_t si, uint16_t di, uint16_t bx);
void v2_text_box_124a9(GameState& g, uint16_t ax, uint16_t si, uint16_t di);   // loc_124A9: a text in its box
void v2_glyph_list_clear_12816(GameState& g);
bool v2_cmd_turn(GameState& g);           // one turn of sub_1086F; false — the queue is empty
void v2_cmd_loop_1086f(GameState& g);
void v2_cmd_text_12709(GameState& g, uint16_t bx_read);
void v2_text_print_1265b(GameState& g, uint16_t ax, uint16_t si, uint16_t di);
