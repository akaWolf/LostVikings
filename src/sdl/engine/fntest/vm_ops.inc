// vm_ops.inc — the function tests' wrappers over the replicas of engine/vm_ops.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of vm_ops.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// Units 110-112: sub_15473 / sub_15470 (getter dispatch) / sub_154bf (setter).
int32_t v2_fntest_call_getter(uint8_t* test_shadow, uint16_t pc, uint16_t ax_mode, int shr3) {
    v2_vm_init_table();
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = V2Seg(w, 0x4000);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = v2gs(test_shadow).cur_obj();
    vm.pc = pc; vm.running = true;
    uint8_t mode = (uint8_t)((shr3 ? (ax_mode >> 3) : ax_mode) & 7);
    bool intr = false;
    uint16_t ax = v2_vm_dispatch_30c98(vm, mode, 0xFFF0, &intr);
    int32_t out = ((int32_t)vm.pc << 1) | (intr ? 1 : 0);
    out = (out << 16) | ax;
    return out;
}
int32_t v2_fntest_call_setter(uint8_t* test_shadow, uint16_t pc, uint16_t value, uint16_t ax_mode) {
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = V2Seg(w, 0x4000);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = v2gs(test_shadow).cur_obj();
    vm.pc = pc; vm.running = true;
    v2_vm_setter_154bf(vm, value, (uint8_t)(ax_mode & 7));
    int32_t out = (int32_t)vm.pc;
    v2_fntest_vm_soft = saved_soft;
    return out;
}

// Units 106-109: bit-test core family wrappers.
static int32_t v2_fntest_bittest_common(uint8_t* test_shadow, uint16_t pc, int which) {
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = V2Seg(w, 0x4000 /*FT_VM_TESTSEG*/);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = v2gs(test_shadow).cur_obj();
    vm.pc = pc; vm.running = true;
    uint16_t ax = 0;
    switch (which) {
    case 0: ax = v2_vm_bittest_153ea(vm); break;
    case 1: ax = v2_vm_bittest_15403(vm); break;
    case 2: ax = v2_vm_bittest_1542a(vm); break;
    default: ax = v2_vm_bittest_15445(vm); break;
    }
    int32_t out = ((int32_t)vm.pc << 1) | (int32_t)(ax & 1);
    return out;
}
int32_t v2_fntest_call_bittest(uint8_t* test_shadow, uint16_t pc, int which) {
    return v2_fntest_bittest_common(test_shadow, pc, which);
}

// Wave B1b: channel getters (sub_1547e/15485/1549a/154a3 mirrors). The unit
// plants the byte stream in the FT_VM_TESTSEG zone of m2c::m; the oracle
// reads it via v2_fntest_es_override, v2 via vm.es pointed at the same zone.
void v2_fntest_call_ch_getter(int ch, uint8_t* test_shadow,
                                         uint16_t pc, uint16_t testseg,
                                         uint16_t* out_val, uint16_t* out_pc) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, v2_m2c_base ? v2_m2c_base + (uint32_t)testseg * 16 : test_shadow);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = 6; vm.pc = pc; vm.running = true; vm.carry = false; vm.slot = 3;
    uint16_t v = 0;
    switch (ch) {
    case 0: v = v2_vm_read_literal(vm); break;
    case 1: v = v2_vm_read_indexed_field(vm); break;
    case 2: v = v2_vm_read_indirect(vm); break;
    case 3: v = v2_vm_read_indexed_field_1995(vm); break;
    }
    if (out_val) *out_val = v;
    if (out_pc) *out_pc = vm.pc;
}
uint16_t v2_fntest_call_rng_12312(uint8_t* test_shadow) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, test_shadow);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = 6; vm.pc = 0; vm.running = true; vm.slot = 3;
    uint16_t v = v2_vm_read_random(vm);
    return v;
}
