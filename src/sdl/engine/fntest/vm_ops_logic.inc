// vm_ops_logic.inc — the function tests' wrappers over the replicas of engine/vm_ops_logic.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of vm_ops_logic.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// Unit 56's second pass: sub_10e99's VM form (the opcodes' own; the raw-shadow form's wrapper is in
// engine/fntest/palette.inc).
void v2_fntest_call_sub_10e99_vm(uint8_t* test_shadow) {
    GameState w{test_shadow};
    V2VM vm{w};
    v2_vm_pal_correct_10e99(vm);
}
// Unit 92: sub_15505 (resource deduct). (Unit 93, sub_15517 — velocity clear — is in engine/fntest/objects.inc.)
void v2_fntest_call_sub_15505(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    v2_vm_damage_15505(vm, si, di);
}

// Unit 120: sub_13c93 — despawn (subs clear, unlink, 372 shrink, respawn tail).
void v2_fntest_call_sub_13c93(uint8_t* test_shadow, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    v2_despawn_13c93(vm, di);
}

// Units 114-115: sub_136a0 / sub_13757 — h/v-flip bodies.
void v2_fntest_call_sub_136a0(uint8_t* test_shadow, uint16_t si) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = si;
    v2_vm_hflip_body_136a0(vm, si);
}
void v2_fntest_call_sub_13757(uint8_t* test_shadow, uint16_t si) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = si;
    v2_vm_vflip_body_13757(vm, si);
}
