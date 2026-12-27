// video.inc — the function tests' wrappers over the replicas of engine/video.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of video.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
// Unit 134: sub_1712b — VGA page copy (3+1 phases, port quirk i<=cl).
void v2_fntest_call_sub_1712b(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_page_copy_row_1712b(w);
}
// Unit 135: sub_171dc — column page copy (930B -> 930D and 930B -> 930F).
void v2_fntest_call_sub_171dc(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_page_copy_col_171dc(w);
}
// Units 137-140: scroll bands (column left/right, row top/bottom).
void v2_fntest_call_sub_17049(uint8_t* test_shadow) {
    GameState w{test_shadow};
    bool saved_tv = g_engine.mem.tilegfx_valid;
    g_engine.mem.tilegfx_valid = true;   // v2 own tilegfx copy (runner-seeded)
    v2_vga_scroll_row_top_17049(w);
    g_engine.mem.tilegfx_valid = saved_tv;
}
void v2_fntest_call_sub_170b9(uint8_t* test_shadow) {
    GameState w{test_shadow};
    bool saved_tv = g_engine.mem.tilegfx_valid;
    g_engine.mem.tilegfx_valid = true;   // v2 own tilegfx copy (runner-seeded)
    v2_vga_scroll_row_bottom_170b9(w);
    g_engine.mem.tilegfx_valid = saved_tv;
}
void v2_fntest_call_sub_16e75(uint8_t* test_shadow) {
    GameState w{test_shadow};
    bool saved_tv = g_engine.mem.tilegfx_valid;
    g_engine.mem.tilegfx_valid = true;   // v2 own tilegfx copy (runner-seeded)
    v2_vga_scroll_col_left_16e75(w);
    g_engine.mem.tilegfx_valid = saved_tv;
}
void v2_fntest_call_sub_16f5f(uint8_t* test_shadow) {
    GameState w{test_shadow};
    bool saved_tv = g_engine.mem.tilegfx_valid;
    g_engine.mem.tilegfx_valid = true;   // v2 own tilegfx copy (runner-seeded)
    v2_vga_scroll_col_right_16f5f(w);
    g_engine.mem.tilegfx_valid = saved_tv;
}
// Unit 136: sub_16ded — full-viewport band render (25 rows x 43 tiles x 3 pages).
void v2_fntest_call_sub_16ded(uint8_t* test_shadow) {
    GameState w{test_shadow};
    bool saved_tv = g_engine.mem.tilegfx_valid;
    g_engine.mem.tilegfx_valid = true;   // v2 own tilegfx copy (runner-seeded)   // tilegfx resolve -> shared m2c zone
    v2_vga_band_16ded(w);
    g_engine.mem.tilegfx_valid = saved_tv;
}
// Units 132-133: sub_16dc1 (tile row ×43) / sub_16dd9 (tile column ×25).
void v2_fntest_call_sub_16dc1(uint8_t* test_shadow, uint16_t bx) {
    GameState w{test_shadow};
    bool saved_tv = g_engine.mem.tilegfx_valid;
    g_engine.mem.tilegfx_valid = true;   // v2 own tilegfx copy (runner-seeded)
    v2_tile_row_16dc1(w, bx, 0);
    g_engine.mem.tilegfx_valid = saved_tv;
}
void v2_fntest_call_sub_16dd9(uint8_t* test_shadow, uint16_t bx) {
    GameState w{test_shadow};
    bool saved_tv = g_engine.mem.tilegfx_valid;
    g_engine.mem.tilegfx_valid = true;   // v2 own tilegfx copy (runner-seeded)
    v2_tile_col_16dd9(w, bx);
    g_engine.mem.tilegfx_valid = saved_tv;
}
// Unit 131: sub_1689e — VGA tile blit (shadow-VGA channel vs oracle drawBuffer).
void v2_fntest_call_sub_1689e(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    v2_vga_tile_1689e(w, si, di);
}
// The drawing passes of 0E25h (unit level_blocks).
void v2_fntest_call_sub_1c8f1(uint8_t* test_shadow, uint16_t ax) { GameState w{test_shadow}; v2_dirty_tile_scan_1c8f1(w, ax); }
void v2_fntest_call_sub_1cd7d(uint8_t* test_shadow, uint16_t cx, uint16_t dx, uint16_t si, uint16_t bp) {
    GameState w{test_shadow};
    v2_sprite_draw_1cd7d(w, (int16_t)cx, (int16_t)dx, (int16_t)si, (int16_t)bp);
}
int v2_fntest_call_sub_1cdef(uint8_t* test_shadow, uint16_t di) { GameState w{test_shadow}; return v2_sprite_visible_1cdef(w, (int16_t)di) ? 1 : 0; }
void v2_fntest_call_sub_1de05(uint8_t* test_shadow) { GameState w{test_shadow}; v2_bg_latch_1de05(w); }
void v2_fntest_call_sub_1df6a(uint8_t* test_shadow) { GameState w{test_shadow}; v2_dirty_obj_pos_1df6a(w); }
void v2_fntest_call_sub_1e0c7(uint8_t* test_shadow) { GameState w{test_shadow}; v2_glyph_flush_1e0c7(w); }
// Units 142-145: sub_141f7/sub_141fb/sub_141ff/sub_14203 — VM PC bumps
// (ADD bx,N; RETN). The v2 mirrors are the `vm.pc += N` lines inside the
// op handlers; the unit checks the constant against the oracle's BX delta.
// Unit 146: sub_165aa — page-role rotate + loc_1664f change hook.
void v2_fntest_call_sub_165aa(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_page_rotate_165aa(w);
}
// Units 147-148: sub_166e8 / sub_16710 (sprite dirty marks). (Units 149-150, the scroll and spawn tracker
// aggregates sub_16661 and sub_1673c, are in engine/fntest/camera.inc.)
void v2_fntest_call_sub_166e8(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_mark_dirty_left_166e8(w);
}
void v2_fntest_call_sub_16710(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_mark_dirty_right_16710(w);
}
