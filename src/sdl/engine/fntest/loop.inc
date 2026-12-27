// loop.inc — the function tests' wrappers over the replicas of engine/loop.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of loop.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
// (wave 5) pw-family pair: bare-entry + (input-iter + pw-iter)* + post.
int v2_fntest_call_104a1(uint8_t* shadow, int max_iters) {
    GameState w{shadow};
    // BARE sub_104a1 entry (eip 0x4A1-0x4C0): blink=0x11, quit_active=1,
    // glyph-dirty=1, DAC color 3 = white (0x3F triplet). The full prelude
    // (1450b save + QUIT? prints) belongs to the 1047C/103CA callers —
    // v2_pw_pre_loop mirrors THAT and is not part of this pair.
    w.quit_blink(0x11);          // word_28925
    w.quit_active(1);     // word_28923
    w.glyph_dirty_b(1);          // byte_31A4B
    // DAC color 3 = white: OUT-only in the orig entry (no DS bytes; the
    // [7F0B]-mirror writes belong to the 1041C/10389 callers).
    g_engine.video.dac[9] = 0x3F; g_engine.video.dac[10] = 0x3F; g_engine.video.dac[11] = 0x3F;
    g_engine.pw_did_save_1450b = false;           // post-loop 14590 tail gated off
    int it = 0;
    while (it++ < max_iters) {
        v2_read_input_12352_iter(w);
        if (v2_pw_iter_body(w)) break;
    }
    // orig exit path (eip 0x4F1): one more sub_12352 — the edge killer.
    // Post-exit the key is gone, so the latch feed for this call is 0.
    v2_input_snapshot = 0;
    g_last_sub12352_new_keydowns = 0;
    v2_read_input_12352_iter(w);
    v2_pw_post_loop(w);
    return it;
}

int v2_fntest_call_105cb(uint8_t* shadow, uint16_t* out_ax) {
    GameState w{shadow};
    return v2_pw_exit_check_105cb(w, out_ax) ? 1 : 0;
}

void v2_fntest_call_1797b(uint8_t* shadow) {
    GameState w{shadow};
    v2_render_callback(w);
}

int v2_fntest_call_frame_flags(uint8_t* shadow) {     // 0 nothing, 1 the wait, 2 the level's load
    GameState w{shadow};
    return (int)v2_frame_flags_10138(w);
}

int v2_fntest_call_pw_gate(const uint8_t* shadow) {
    const GameState w{const_cast<uint8_t*>(shadow)};
    return v2_pw_gate_1041c(w) ? 1 : 0;
}
