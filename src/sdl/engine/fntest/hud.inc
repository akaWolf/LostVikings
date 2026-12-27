// hud.inc — the function tests' wrappers over the replicas of engine/hud.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of hud.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
void v2_fntest_call_sub_12d2c(uint8_t* test_shadow) { GameState w{test_shadow}; v2_flash_timers_12d2c(w); }
// Unit 72: sub_11b0b DS effects (render is a no-op in the selftest process —
// the engine's frame.vm_in_frame=false gates v2_draw_hud_portrait; pixels are covered by A2).
void v2_fntest_call_sub_11b0b(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_portrait_sync_11b0b(w);
}
// Unit 73: sub_10813 (+loc_107A2 tail) — viking blink, pure DS effects.
void v2_fntest_call_sub_10813(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_viking_blink_10813(w);
}

void v2_fntest_call_sub_11784(uint8_t* test_shadow) { GameState w{test_shadow}; v2_active_viking_init_11784(w); }
int v2_fntest_call_sub_11cbb(uint8_t* test_shadow) { GameState w{test_shadow}; return v2_pause_items_11cbb(w) ? 1 : 0; }
void v2_fntest_call_sub_11c52(uint8_t* test_shadow) { GameState w{test_shadow}; v2_selector_blink_11c52(w); }
uint16_t v2_fntest_call_sub_1133a(uint8_t* test_shadow, uint16_t di) { GameState w{test_shadow}; return v2_hud_init_1133a(w, di); }

void v2_fntest_call_hud(int which, uint8_t* test_shadow, uint16_t si_in,
                                   uint16_t* out_si) {
    GameState w{test_shadow};
    uint16_t r = si_in;
    switch (which) {
    case 0: v2_hud_status_120ff(w); break;
    case 1: v2_hud_item_sync_12199(w); break;
    case 2: r = v2_hud_selectors_120d1(w); break;
    case 3: v2_viking_death_next_12e16(w); break;
    case 4: r = v2_viking_death_scan_12e2d(w, si_in); break;
    case 5: v2_viking_cycle_12e79(w); break;
    case 6: v2_viking_cycle_12e84(w); break;
    case 7: v2_hud_items_full_1201d(w); break;
    case 8: r = v2_item_place_11f93(w) ? 1 : 0; break;   // CF via out_si
    case 9: v2_item_take_next_121f6(w, si_in); break;
    case 10: v2_item_pop_121b9(w); break;
    case 11: v2_pw_blink_10555(w); break;
    case 12: v2_transition_kick_102ad(w); break;
    case 13: v2_text_print_1265b(w, si_in & 0xFF, (uint16_t)(si_in >> 8), 0x0F); break;
    case 14: v2_cmd_text_12709(w, si_in); break;
    case 15: v2_demo_input_12d72(w); break;
    case 16: r = v2_viking_pick_next_12e2d(w, si_in); break;   // sub_12e2d's second form, the frame loop's
    }
    if (out_si) *out_si = r;
}

void v2_fntest_call_hudvga(int which, uint8_t* shadow, uint16_t ax,
                                      uint16_t bx, uint16_t si, uint16_t di) {
    GameState w{shadow};
    switch (which) {
    case 0:   // sub_117ad: HUD full reinit chain
        v2_hud_full_reinit_117ad(w);
        break;
    case 1:
        v2_draw_hud_healthbar(v2_current_ds_val, ax, bx, di);
        v2_vga_healthbar_117d0(w, ax, bx, di);
        break;
    case 2:
        v2_draw_hud_item(v2_current_ds_val, di, ax);
        v2_vga_hud_item_1183d(w, di, ax);
        break;
    case 3:
        v2_draw_hud_selector(v2_current_ds_val, di);
        v2_vga_selector_118ad(w, di);
        break;
    case 4:
        v2_draw_hud_portrait(v2_current_ds_val, di, si);
        v2_vga_portrait_11aa4(w, si, di);
        break;
    case 5: v2_hud_reset_1200a(w); break;
    case 6: v2_hud_reset_12034(w); break;
    case 7: v2_clear_pages_16880(w); break;
    case 8: v2_hud_update_11792(w); break;
    case 9: v2_viking_proximity_11f47(w); break;
    case 10:   // sub_103ca: quit-prompt path — force the F10 spec key
        w.key_f10_b(1); w.key_alt_b(0);
        v2_pw_pre_loop(w);
        break;
    case 11:   // sub_1047c: pause-prompt path — no quit keys
        w.key_f10_b(0); w.key_alt_b(0);
        w.key_x_b(0); w.key_q_b(0);
        v2_pw_pre_loop(w);
        break;
    }
}

int v2_fntest_call_12250(uint8_t* shadow, uint16_t di, uint16_t* out_ax) {
    GameState w{shadow};
    uint16_t ax = 0;
    bool cf = v2_hud_cat_probe_12250(w, di, ax);
    if (out_ax) *out_ax = ax;
    return cf ? 1 : 0;
}
