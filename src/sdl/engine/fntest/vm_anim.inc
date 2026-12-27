// vm_anim.inc — the function tests' wrappers over the replicas of engine/vm_anim.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of vm_anim.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// Units 152-153: sub_13084 (anim command interpreter core) / sub_135cf
// (anim velocity tail).
uint16_t v2_fntest_call_sub_13084(uint8_t* test_shadow, uint16_t bx, uint16_t obj) {
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, test_shadow);            // oracle runs with es == ds (script in DS image)
    vm.obj = obj;
    uint16_t anim_bx = bx;
    v2_vm_run_anim_frame(vm, anim_bx);
    v2_fntest_vm_soft = saved_soft;
    return anim_bx;
}
void v2_fntest_call_sub_135cf(uint8_t* test_shadow, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    v2_vm_anim_tail_135cf(vm);
}
// Anim frame interpreter units: sub_1303a (cmd loop core) / sub_13031
// (+ sub_135cf tail). The anim script lives INSIDE the DS image (the
// oracle enters with es==ds), so vm.es = the case image too.
void v2_fntest_call_anim(uint8_t* test_shadow, uint16_t obj, int which) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, test_shadow);
    // anim cmds read constant tables from the CS segment (e.g. cmd 0x15's
    // sprite-type table at cs:0x32D7) — point at real seg000 like the game.
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = obj; vm.pc = 0; vm.running = true; vm.carry = false;
    vm.slot = obj / 2;
    FtOnOriginal on_original;
    v2_fntest_vm_soft = 1;
    v2_vm_anim_interp_1303a(vm);
    if (which) v2_vm_anim_tail_135cf(vm);
}
