// loop.inc — the function tests' wrappers over the replicas of engine/loop.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of loop.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
// The procedures that block, whole, as the game runs them — their loops turned here, on the keys a case gives
// (v2_orig.h v2_fntest_keys): 0 sub_1047C, 1 sub_103CA, 2 sub_1041C, 3 sub_10350, 4 sub_11BA5, 5 sub_104A1,
// 6 sub_1086F, 7 sub_10138.
// Returns 1 when the game has gone the way out to DOS (loc_10E35), its DS writes done.
int v2_fntest_call_blocking(int which, uint8_t* shadow) {
    GameState w{shadow};
    FILE* const archive = g_engine.archive;       // the way out closes the engine's archive: not the units'
    g_engine.archive = nullptr;
    v2_fntest_vm_soft = 1;
    g_engine.prompt = Engine::Prompt{};
    switch (which) {
    case 0: v2_quit_prompt_1047c(w); break;
    case 1: v2_quit_prompt_103ca(w); break;
    case 2: v2_quit_prompt_1041c(w); break;
    case 3: v2_quit_keys_10350(w); break;
    case 4: v2_inventory_11ba5(w); break;
    case 5: v2_quit_prompt_104a1(w); break;
    case 6: v2_cmd_loop_1086f(w); break;
    case 7: v2_frame_flags_10138(w); break;
    }
    g_engine.archive = archive;
    const int left = v2_fntest_vm_soft == 3;
    v2_fntest_vm_soft = 0;
    return left;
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
    return (int)v2_frame_asks(w);
}

int v2_fntest_call_pw_gate(const uint8_t* shadow) {
    const GameState w{const_cast<uint8_t*>(shadow)};
    return v2_quit_prompt_wanted(w) ? 1 : 0;
}
