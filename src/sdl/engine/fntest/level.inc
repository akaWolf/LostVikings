// level.inc — the function tests' wrappers over the replicas of engine/level.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of level.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
void v2_fntest_call_115d2(uint8_t* shadow) {
GameState w{shadow};
#ifdef V2_RENDER_FROM_SHADOW
    // unit world: the draw layer gates on the engine's frame.vm_in_frame (render thread
    // frame bracket) — arm it for the mirrored call (declared in v2_render_funcs.h).
    bool save = g_engine.frame.vm_in_frame; g_engine.frame.vm_in_frame = true;
    v2_level_init_render_115d2(w);
    g_engine.frame.vm_in_frame = save;
#else
    v2_level_init_render_115d2(w);
#endif
}

uint16_t v2_fntest_call_sub_112ae(uint8_t* test_shadow, uint16_t di) {
    GameState w{test_shadow};
    return v2_load_viking_cfg_112ae(w, di);
}

// Units 70/71: sub_1167a / sub_116ae segment-loader loops. Unit images point
// ds:0x2E73 at the FT dest zone — snapshot the sprite-shadow channel state so
// a selftest run can't disturb live resolve state.
uint16_t v2_fntest_call_sub_1167a(uint8_t* test_shadow, uint16_t di) {
    GameState w{test_shadow};
    uint32_t save_base = g_engine.mem.sprite_base;
    bool save_act = g_engine.mem.sprite_active;
    uint32_t save_end = g_engine.mem.sprite_loaded_end;
    uint16_t r = v2_load_sprites_1167a(w, di);
    g_engine.mem.sprite_base = save_base;
    g_engine.mem.sprite_active = save_act;
    g_engine.mem.sprite_loaded_end = save_end;
    return r;
}
uint16_t v2_fntest_call_sub_116ae(uint8_t* test_shadow, uint16_t di) {
    GameState w{test_shadow};
    return v2_load_anims_116ae(w, di);
}

// fn-test unit sub_11204: dispatcher mirror — 0xCC-baseline every v2 dest
// buffer the four branches can touch, then run v2_load_level_data.
void v2_fntest_call_11204(uint8_t* shadow) {
    GameState w{shadow};
    v2_load_level_data(w);
}

// K1 units (35-43): parameterless DS clear/init leaves of the sub_11080
// level-load chain — full-DS contract, no input registers.
void v2_fntest_call_sub_11192(uint8_t* test_shadow) { GameState w{test_shadow}; v2_clear_bit_flags_11192(w); }
void v2_fntest_call_sub_111a1(uint8_t* test_shadow) { GameState w{test_shadow}; v2_clear_sprite_table_111a1(w); }
void v2_fntest_call_sub_111df(uint8_t* test_shadow) { GameState w{test_shadow}; v2_clear_viking_state_111df(w); }
void v2_fntest_call_sub_137f1(uint8_t* test_shadow) { GameState w{test_shadow}; v2_clear_obj_slots_137f1(w); }
void v2_fntest_call_sub_12fb3(uint8_t* test_shadow) { GameState w{test_shadow}; v2_clear_sprite_res_12fb3(w); }
void v2_fntest_call_sub_12ce4(uint8_t* test_shadow) { GameState w{test_shadow}; v2_viking_health_init_12ce4(w); }
void v2_fntest_call_sub_11446(uint8_t* test_shadow) { GameState w{test_shadow}; v2_game_mode_init_11446(w); }
void v2_fntest_call_sub_1450b(uint8_t* test_shadow, uint16_t al, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    v2_shade_on_1450b(w, (uint8_t)al, si, di);
}
// K2a units (44-47): level-init leaves with data-directed axes.
void v2_fntest_call_sub_11397(uint8_t* test_shadow) { GameState w{test_shadow}; v2_collision_lut_init_11397(w); }
void v2_fntest_call_sub_116e3(uint8_t* test_shadow) { GameState w{test_shadow}; v2_level_desc_init_116e3(w); }
void v2_fntest_call_111b1(uint8_t* shadow) {
    GameState w{shadow};
    v2_load_template(w);
}
void v2_fntest_call_11439(uint8_t* shadow) {
    GameState w{shadow};
    bool saved_tv = g_engine.mem.tilegfx_valid;
    g_engine.mem.tilegfx_valid = true;   // v2 own tilegfx copy (runner-seeded)   // tilegfx resolve -> shared m2c zone (unit-136 channel)
    v2_render_flag_init_11439(w);
    g_engine.mem.tilegfx_valid = saved_tv;
}
