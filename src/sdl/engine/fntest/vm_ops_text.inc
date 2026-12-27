// vm_ops_text.inc — the function tests' wrappers over the replicas of engine/vm_ops_text.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of vm_ops_text.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// Wave B3b: text-engine channel wrappers. Each builds a minimal V2VM over
// the scratch DS with vm.es at the FT_VM_TESTSEG zone (same bytes the oracle
// reads via es_override) and returns the register outcomes for comparison.
void v2_fntest_call_b3b(int which, uint8_t* test_shadow, uint16_t pc,
                                   uint16_t testseg, uint16_t si_in, uint16_t di_in,
                                   uint16_t* out_ax, uint16_t* out_pc,
                                   uint16_t* out_si, uint16_t* out_di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, v2_m2c_base ? v2_m2c_base + (uint32_t)testseg * 16 : test_shadow);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = 6; vm.pc = pc; vm.running = true; vm.slot = 3;
    int soft_save = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    uint16_t ax = 0, si = si_in, di = di_in;
    switch (which) {
    case 0: {                                   // sub_1250b (+12515 tail)
        uint8_t mode = 0;
        v2_vm_ch_dispatch_1250b(vm, mode);
        ax = vm.ds_read(DS_TEXT_IDX);           // tail leaves [2A] in bx path; ax≈dispatch result unused
        break;
    }
    case 1: {                                   // sub_12543: Y-dispatch from [32]
        bool intr = false;
        ax = v2_vm_dispatch_30c98(vm, (uint8_t)(vm.ds_read(DS_MODE_WORD) >> 3), 0x2546, &intr);
        break;
    }
    case 2: {                                   // sub_125a3: X/Y position pair
        uint16_t so = 0, dio = 0;
        if (v2_vm_ch_escape_125a3(vm, so, dio)) {
            // Y-site live escape: the orig RETNs through with the
            // setter's registers — mirrored in si/di_track. (X-site escapes
            // raise the soft guard; the unit case is skipped.)
            si = vm.si_track; di = vm.di_track;
        } else { si = so; di = dio; }
        break;
    }
    case 3: {                                   // sub_125fa mirror
        (void)v2_vm_text_xy_125fa(vm, si, di);
        break;
    }
    case 4: {                                   // sub_12613 mirror
        si = si_in; di = di_in;
        v2_vm_glyph_clamp_12613(vm, si, di);
        break;
    }
    }
    v2_fntest_vm_soft = soft_save;
    if (out_ax) *out_ax = ax;
    if (out_pc) *out_pc = vm.pc;
    if (out_si) *out_si = si;
    if (out_di) *out_di = di;
}
