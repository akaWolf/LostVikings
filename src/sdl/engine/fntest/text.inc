// text.inc — the function tests' wrappers over the replicas of engine/text.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of text.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
void v2_fntest_call_sub_12816(uint8_t* test_shadow) { GameState w{test_shadow}; v2_glyph_list_clear_12816(w); }
void v2_fntest_call_sub_12549(uint8_t* test_shadow, uint16_t ax) { GameState w{test_shadow}; v2_text_align_12549(w, ax); }
uint16_t v2_fntest_call_sub_1241e(uint8_t* test_shadow, uint16_t al, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    uint16_t si2 = si;
    v2_glyph_put_1241e(w, (uint8_t)al, si2, di);
    return si2;
}
void v2_fntest_call_sub_12515(uint8_t* test_shadow, uint16_t ax) { GameState w{test_shadow}; v2_text_lookup_12515(w, ax); }
uint16_t v2_fntest_call_sub_12529(uint8_t* test_shadow, uint16_t bx) {
    GameState w{test_shadow};
    uint16_t bx2 = bx;
    v2_text_dims_12529(w, bx2);
    return bx2;
}

void v2_fntest_call_12388(uint8_t* shadow, uint16_t si, uint16_t di, uint16_t ax) {
    GameState w{shadow};
    v2_text_frame_12388(w, si, di, (uint8_t)ax);
}
