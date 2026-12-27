// vm_collision.inc — the function tests' wrappers over the replicas of engine/vm_collision.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of vm_collision.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
// ============================================================================
// FN-TEST exports (FN_TEST_ANALYSIS.md Phase 0) — thin wrappers so the
// fn-test module (v2_fn_test.cpp) can invoke a file's static v2 functions (each
// engine file's wrappers stand in engine/fntest/<file>.inc; engine/fntest.h lists them all).
// Test-only entry points; NOT used by the live mirror.
// The V2VM built here points BOTH ds and shadow at the test scratch buffer:
// sub_15972 touches only DS fields (all < shadow size), no es/cs access.
// ============================================================================
void v2_fntest_call_sub_15972(uint8_t* test_shadow, uint16_t ax, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    v2_vm_y_snap_tile_15972(vm, (int16_t)ax, di);
}

// sub_161a1 bbox check: returns carry (1 = collision).
int v2_fntest_call_sub_161a1(uint8_t* test_shadow, uint16_t di, uint16_t si) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_vm_bbox_check_161a1(vm, di, si) ? 1 : 0;
}

// sub_15DA8 / sub_15d6b: Y/X snap after object collision.
void v2_fntest_call_sub_15da8(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    v2_vm_y_snap_obj_15da8(vm, (int16_t)ax, si, di);
}
void v2_fntest_call_sub_15d6b(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    v2_vm_x_snap_obj_15d6b(vm, (int16_t)ax, si, di);
}
// Unit 63: sub_15911 (Y-move search dispatcher). Return packs the three v2
// outputs: bit0 = returned carry, bit1 = vm.carry, bits4+ = out_dir+1
// (0 = untouched).
int v2_fntest_call_sub_15911(uint8_t* test_shadow, uint16_t di, uint16_t si) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    uint16_t od = 0xFFFF;
    bool r = v2_tile_coll_y_15911(vm, di, si, od);
    int od_code = (od == 0xFFFF) ? 0 : (int)(od + 1);
    return (r ? 1 : 0) | (vm.carry ? 2 : 0) | (od_code << 4);
}
int v2_fntest_call_sub_15d3c(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_y_overlap_start_15d3c(vm, si, di) ? 1 : 0;
}
int v2_fntest_call_sub_15d42(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_y_overlap_end_15d42(vm, si, di) ? 1 : 0;
}

// Units 75-76: sub_15cef / sub_15cf5 — X bbox probe with Y-velocity
// adjustment (bbox check of the sub_15c37 X-vel search). CF + ds:0x32.
int v2_fntest_call_sub_15cef(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_x_bbox_vel_15cef(vm, si, di, /*use_x1=*/false) ? 1 : 0;
}
int v2_fntest_call_sub_15cf5(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_x_bbox_vel_15cef(vm, si, di, /*use_x1=*/true) ? 1 : 0;
}
// Units 77-78: sub_15de5 / sub_15df2 — X-axis object search (shared core
// loc_15dfd). DS: 0x34=filter, 0x36=probe X, 0x3A slot cursor, on hit
// 0x3B2=[si+17DD] full word + 0x3B4=slot. CF.
// Both run through the engine's entries (ds:34h = the filter, then the probe X = [di+0x1535] - 1 / [di+0x155D] + 1
// are their lines: the wrappers used to compute the probe themselves and call the core, and the unit never entered
// the functions the opcodes and the generated code call).
int v2_fntest_call_sub_15de5(uint8_t* test_shadow, uint16_t filter, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_vm_obj_search_left_15de5(vm, filter, di) ? 1 : 0;
}
int v2_fntest_call_sub_15df2(uint8_t* test_shadow, uint16_t filter, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_vm_obj_search_right_15df2(vm, filter, di) ? 1 : 0;
}
// Units 79-80: sub_15fb1 / sub_15fbe — Y-axis object search (shared core
// loc_15fc9; X overlap gates are the JS class — bit 15 of the wrapped diff).
// Both run through the engine's entries (probe Y = [di+0x14E5] - 1 / [di+0x150D] + 1 are their lines; the wrappers
// used to compute the probe themselves and call the core).
int v2_fntest_call_sub_15fb1(uint8_t* test_shadow, uint16_t filter, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_vm_obj_search_up_15fb1(vm, filter, di) ? 1 : 0;
}
int v2_fntest_call_sub_15fbe(uint8_t* test_shadow, uint16_t filter, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_vm_obj_search_down_15fbe(vm, filter, di) ? 1 : 0;
}
// Units 102-103: sub_16235 (partner stash) / sub_16243 (partner fetch) — the engine's two replicas, the ones the
// collision checks 155d6 / 156c0 call.
void v2_fntest_call_sub_16235(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    v2_vm_partner_stash_16235(vm, si, di);
}
uint16_t v2_fntest_call_sub_16243(uint8_t* test_shadow, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_vm_partner_fetch_16243(vm, di);
}
// Unit 81: sub_1603e — flip-aware single-point object search (own prologue).
int v2_fntest_call_sub_1603e(uint8_t* test_shadow, uint16_t filter, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    return v2_vm_obj_probe_1603e(vm, filter, di) ? 1 : 0;
}
// Units 90-91: sub_158f5 (X-dir tile-check dispatcher) / sub_1592d (X snap).
int32_t v2_fntest_call_sub_158f5(uint8_t* test_shadow, uint16_t filter, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, test_shadow);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = di;
    FtOnOriginal on_original;
    int16_t dir = 0;
    bool cf = v2_vm_xdir_tile_check_158f5(vm, filter, di, dir);
    return ((int32_t)(uint16_t)dir << 1) | (cf ? 1 : 0);
}
void v2_fntest_call_sub_1592d(uint8_t* test_shadow, uint16_t ax, uint16_t di) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = di;
    v2_vm_xsnap_1592d(vm, di, ax);
}
// Units 94-95: sub_1555c / sub_15569 — per-object collision-VM passes.
static void v2_fntest_coll_pass_common(uint8_t* test_shadow, uint16_t si, bool full_1555c) {
    GameState w{test_shadow};
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;   // VM FATALs become soft aborts
    FtOnOriginal on_original;
    if (full_1555c) v2_coll_pass_1555c(w, si);
    else            v2_coll_pass_15569(w, si);
    v2_fntest_vm_soft = saved_soft;
}

static int v2_fntest_coll_check_common(uint8_t* test_shadow, uint16_t pc, bool d6) {
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = V2Seg(w, 0x4000 /*FT_VM_TESTSEG*/);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = v2gs(test_shadow).cur_obj();
    vm.pc = pc; vm.running = true; vm.carry = false;
    bool cf = d6 ? v2_vm_collision_check_155d6(vm)
                 : v2_vm_collision_check_156c0(vm);
    int out = ((int)vm.pc << 1) | (cf ? 1 : 0);
    v2_fntest_vm_soft = saved_soft;
    return out;
}

// Unit 104: sub_16390 wrapper.
int16_t v2_fntest_call_sub_16390(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    return v2_slope_diff_16390(w, ax, si, di);
}

// Unit 113: sub_15788 — X-direction full collision op (triage skeleton).
int32_t v2_fntest_call_sub_15788(uint8_t* test_shadow, uint16_t pc) {
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = V2Seg(w, 0x4000);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = v2gs(test_shadow).cur_obj();
    vm.pc = pc; vm.running = true; vm.carry = false;
    bool cf = v2_vm_collision_check_15788(vm);
    int32_t out = ((int32_t)vm.pc << 1) | (cf ? 1 : 0);
    v2_fntest_vm_soft = saved_soft;
    return out;
}

// Unit 105: sub_163ac — platform/step probe (three-level tile checks).
int v2_fntest_call_sub_163ac(uint8_t* test_shadow) {
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.obj = v2gs(test_shadow).cur_obj();
    bool cf = v2_vm_platform_check_163ac(vm);
    return cf ? 1 : 0;
}

int v2_fntest_call_sub_1584e(uint8_t* test_shadow, uint16_t pc) {
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = V2Seg(w, 0x4000 /*FT_VM_TESTSEG*/);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = v2gs(test_shadow).cur_obj();
    vm.pc = pc; vm.running = true; vm.carry = false;
    bool cf = v2_vm_collision_check_1584e(vm);
    int out = ((int)vm.pc << 1) | (cf ? 1 : 0);
    v2_fntest_vm_soft = saved_soft;
    return out;
}
int v2_fntest_call_sub_157eb(uint8_t* test_shadow, uint16_t pc) {
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = V2Seg(w, 0x4000 /*FT_VM_TESTSEG*/);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = v2gs(test_shadow).cur_obj();
    vm.pc = pc; vm.running = true; vm.carry = false;
    bool cf = v2_vm_collision_check_157eb(vm);
    int out = ((int)vm.pc << 1) | (cf ? 1 : 0);
    v2_fntest_vm_soft = saved_soft;
    return out;
}
int v2_fntest_call_sub_155d6(uint8_t* test_shadow, uint16_t pc) {
    return v2_fntest_coll_check_common(test_shadow, pc, true);
}
int v2_fntest_call_sub_156c0(uint8_t* test_shadow, uint16_t pc) {
    return v2_fntest_coll_check_common(test_shadow, pc, false);
}
void v2_fntest_call_sub_15530(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    v2_coll_sweep_15530(w);
    v2_fntest_vm_soft = saved_soft;
}
void v2_fntest_call_sub_15546(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_vm_init_table();
    int saved_soft = v2_fntest_vm_soft;
    v2_fntest_vm_soft = 1;
    FtOnOriginal on_original;
    v2_clear_coll_run_vm_15546(w);
    v2_fntest_vm_soft = saved_soft;
}
void v2_fntest_call_sub_1555c(uint8_t* test_shadow, uint16_t si) {
    v2_fntest_coll_pass_common(test_shadow, si, true);
}
void v2_fntest_call_sub_15569(uint8_t* test_shadow, uint16_t si) {
    v2_fntest_coll_pass_common(test_shadow, si, false);
}

// Anim-search family (sub_158aa..sub_158e6 mirrors). A minimal V2VM over the
// case image; segment parity via v2_replay_verify_active (tile reads resolve
// [ds:0x2E63] linearly into m2c::m, same as the oracle's raddr).
// Returns carry (compared against the oracle's CF).
int v2_fntest_call_search(uint8_t* test_shadow, int which,
                                     uint16_t filter, uint16_t obj) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, test_shadow);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = obj; vm.pc = 0; vm.running = true; vm.carry = false;
    vm.slot = obj / 2;
    FtOnOriginal on_original;
    switch (which) {
    case 0: v2_vm_probe_left_158aa(vm, filter, obj); break;
    case 1: v2_vm_probe_right_158b9(vm, filter, obj); break;
    case 2: v2_vm_probe_up_158c8(vm, filter, obj); break;
    case 3: v2_vm_probe_down_158d7(vm, filter, obj); break;
    case 5: vm.carry = v2_vm_tile_at_pos_15ae9(vm, filter); break;   // unit 83
    case 6: vm.carry = v2_vm_obj_at_pos_160cf(vm, filter); break;    // unit 82
    case 7: v2_vm_probe_at_pos_1589b(vm, filter); break;             // unit 84
    case 8:  vm.carry = v2_vm_tile_scan_x_159f6(vm, filter, obj,     // unit 85: sub_159c6
                 (uint16_t)(ld16u(test_shadow + (uint16_t)(obj + OBJ_BBOX_X0)) - 1)); break;
    case 9:  vm.carry = v2_vm_tile_scan_x_159f6(vm, filter, obj,     // unit 86: sub_159d3
                 ld16u(test_shadow + (uint16_t)(obj + OBJ_BBOX_X0))); break;
    case 10: vm.carry = v2_vm_tile_search_right_159df(vm, filter, obj); break; // unit 87
    case 11: vm.carry = v2_vm_tile_search_up_15a57(vm, filter, obj); break;    // unit 88
    case 12: vm.carry = v2_vm_tile_probe_15ac4(vm, filter, obj); break;        // unit 89
    default: v2_vm_probe_front_158e6(vm, filter, obj); break;
    }
    return vm.carry ? 1 : 0;
}

// Vel/collision scan family (units 27-30). Same minimal-V2VM setup as the
// search wrapper. Returns -1 on CLC; on STC returns the 16-bit AX the orig
// leaves: sub_1614e → 0, sub_15c37/sub_15c93 → direction (1=cef/left-or-d3c,
// 0=cf5/right-or-d42), sub_15afd → tile snap value (0x8000|x or 0).
int32_t v2_fntest_call_scan(uint8_t* test_shadow, int which,
                                       uint16_t filter, uint16_t obj) {
    GameState w{test_shadow};
    V2VM vm{w};
    vm.es = v2_fntest_seg_at(w, test_shadow);
    vm.cs_base = v2_m2c_base ? v2_m2c_base + 0x1A20 : nullptr;
    vm.obj = obj; vm.pc = 0; vm.running = true; vm.carry = false;
    vm.slot = obj / 2;
    FtOnOriginal on_original;
    int32_t r = -1;
    switch (which) {
    case 0: if (v2_vm_obj_coll_scan_1614e(vm, filter, obj)) r = 0; break;
    case 1: { int16_t dir = 0; uint16_t partner = 0;
              if (v2_vm_xvel_obj_search_15c37(vm, filter, obj, dir, partner)) r = (uint16_t)dir;
              break; }
    case 2: { uint16_t dir = 0;
              if (v2_yvel_obj_search_15c93(vm, filter, obj, dir)) r = dir;
              break; }
    default: { int16_t tile_ax = 0;
               if (v2_vm_tile_coll_down_15afd(vm, filter, obj, tile_ax)) r = (uint16_t)tile_ax;
               break; }
    }
    return r;
}
