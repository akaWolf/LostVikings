// vm_core.inc — the function tests' wrappers over the replicas of engine/vm_core.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of vm_core.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
void v2_fntest_call_sub_14207(uint8_t* test_shadow) {
    GameState w{test_shadow};
    // Same VM environment as v2_fntest_call_vm_exec: selftest bypasses game
    // init (optable), the accumulator lives in the case image, VM FATALs are
    // soft, and segment resolution is linear for oracle parity.
    v2_vm_init_table();
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    g_engine.vm_di_track = 0;      // oracle io_regs enter with di=0
    v2_vm_pass_14207(w);
}

// Unit 127: sub_13fc2 — mark tile dirty (FS quad write + tracking arrays).
// Returns (di_track << 16) | si_track for the register channel.
uint32_t v2_fntest_call_sub_13fc2(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    v2_vm_tile_dirty_13fc2(vm, si, di, ax);
    return ((uint32_t)vm.di_track << 16) | vm.si_track;
}

// Wave B1b: tile helpers (sub_14199/141a7/141b3/141ba/141e0 mirrors).
// which: 0=141ba word, 1=141b3 low10, 2=141a7 type, 3=14199 type@pixel (the ground snap's: it follows no registers),
// 4=141e0 write (ax_in). Units point [2E63] at the game DS segment via
// v2_fntest_ds_seg_override, so reads/writes hit the scratch image.
void v2_fntest_call_tile(int which, uint8_t* test_shadow,
                                    uint16_t si, uint16_t di, uint16_t ax_in,
                                    uint16_t* out_ax) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, test_shadow);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = 6; vm.pc = 0; vm.running = true; vm.carry = false; vm.slot = 3;
    uint16_t r = ax_in;
    switch (which) {
    case 0: r = v2_vm_tile_read_141ba(vm, si, di); break;
    case 1: r = v2_vm_tile_low_141b3(vm, si, di); break;
    case 2: r = v2_vm_tile_type_141a7(vm, si, di); break;
    case 3: r = v2_tile_type_at_14199(w, si, di); break;
    case 4: v2_vm_tile_write_141e0(vm, si, di, ax_in); break;
    }
    if (out_ax) *out_ax = r;
}
// Class-B: per-object VM exec (v2_vm_execute_object, vm_core.cpp).
void v2_fntest_call_vm_exec(uint8_t* test_shadow, uint16_t si) {
    GameState w{test_shadow};
    v2_vm_init_table();      // selftest bypasses the game init that fills the optable
    // The accumulator is the word at DS:0x8A of the state the VM runs on — the case image here, so acc is part
    // of the compared DS state, exactly like the oracle (whose opcodes use ds:0x8A too).
    v2_fntest_vm_soft = 1;   // VM FATALs (op>0xD7 etc.) become soft aborts (→2)
    // Segment parity with the oracle: resolve EVERY segment linearly into
    // m2c::m (the oracle's raddr does exactly that). Without this, seg values
    // that happen to equal a zeroed shadow-segment key (e.g. es=[ds:0x2E67]=0
    // in a spawn path) would resolve to a v2 shadow buffer while the oracle
    // reads real low memory — incomparable.
    FtOnOriginal on_original;
    g_engine.vm_di_track = 0;      // oracle io_regs enter with di=0
    v2_vm_execute_object(w, si);
}
