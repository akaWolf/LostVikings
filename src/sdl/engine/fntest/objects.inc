// objects.inc — the function tests' wrappers over the replicas of engine/objects.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of objects.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
// sub_13d68 family: extracted raw-shadow helpers (defined before v2_spawn_object_13809 in objects.cpp).
int v2_fntest_call_sub_13d68(uint8_t* test_shadow, uint16_t si) {
    GameState w{test_shadow};
    return v2_slot_alloc_13d68(w, si) ? 1 : 0;
}
void v2_fntest_call_sub_13c0c(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_despawn_bounds_13c0c(w);
}
void v2_fntest_call_sub_12fc6(uint8_t* test_shadow) { GameState w{test_shadow}; v2_subsprite_walk_12fc6(w); }
void v2_fntest_call_sub_12fcb(uint8_t* test_shadow) { GameState w{test_shadow}; v2_subsprite_walk_12fcb(w); }
void v2_fntest_call_sub_12fd0(uint8_t* test_shadow) { GameState w{test_shadow}; v2_subsprite_walk_12fd0(w); }
// Unit 54 (spawn family): install a synthetic object-template block as the
// v2 animdata shadow — pairs with the oracle reading the same bytes via
// es=[2E67] pointed at the shared test segment.
void v2_fntest_call_sub_13ba5(uint8_t* test_shadow) { GameState w{test_shadow}; v2_spawn_table_13ba5(w); }
void v2_fntest_call_sub_11569(uint8_t* test_shadow, uint16_t di) { GameState w{test_shadow}; v2_spawn_vikings_11569(w, di); }
// K3a units (54-59): viewport bounds, save-header+fade, DAC fade compare,
// bbox CF twins, tab-blink.
void v2_fntest_call_sub_13a0e(uint8_t* test_shadow) { GameState w{test_shadow}; v2_spawn_visible_13a0e(w); }
// The second pass of sub_14199's unit: the raw-shadow form, the one the engine calls (the VM form's wrapper is
// v2_fntest_call_tile in engine/fntest/vm_core.inc).
uint16_t v2_fntest_call_sub_14199_raw(uint8_t* test_shadow, uint16_t x, uint16_t y) {
    GameState w{test_shadow};
    return v2_tile_type_at_14199(w, x, y);
}
// Unit 93: sub_15517 (velocity clear). (Unit 92, sub_15505 — resource deduct — is in engine/fntest/vm_ops_logic.inc.)
void v2_fntest_call_sub_15517(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_clear_velocities_15517(w);
}
// Units 121-122: sub_13d30 (spawn gate) / sub_13d52 (free-slot probe).
int v2_fntest_call_sub_13d30(uint8_t* test_shadow, uint16_t di) {
    GameState w{test_shadow};
    return v2_spawn_gate_13d30(w, di) ? 1 : 0;
}
int32_t v2_fntest_call_sub_13d52(uint8_t* test_shadow) {
    GameState w{test_shadow};
    return v2_spawn_slot_13d52(w);
}
// Units 123-125: sub_12f82 (sprite res lookup) / sub_13e52 (template init) /
// sub_13809 (spawn object).
int32_t v2_fntest_call_sub_12f82(uint8_t* test_shadow, uint16_t ax) {
    GameState w{test_shadow};
    uint16_t base = 0;
    bool cf = v2_sprite_res_lookup_12f82(w, ax, &base);
    uint16_t ax_out = cf ? ax : base;   // orig keeps AX = chunk_id on the STC path
    return ((int32_t)ax_out << 1) | (cf ? 1 : 0);
}
int v2_fntest_call_sub_13e52(uint8_t* test_shadow, uint16_t si, uint16_t bx) {
    GameState w{test_shadow};
    // Same segment channel as the oracle: verify-active resolve maps the
    // ds:2E67 word (FT_VM_TESTSEG) onto the shared m2c zone.
    FtOnOriginal on_original;
    int cf = v2_obj_template_init_13e52(w, si, bx) ? 1 : 0;
    return cf;
}
int32_t v2_fntest_call_sub_13809(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    FtOnOriginal on_original;
    int32_t slot = v2_spawn_object_13809(w, ax, di, si);
    return slot;
}
// Unit 151: sub_1406d — animation queue quadrant redraw.
void v2_fntest_call_sub_1406d(uint8_t* test_shadow) {
    GameState w{test_shadow};
    FtOnOriginal on_original;   // 1689e tilegfx resolve
    v2_anim_queue_1406d(w);
}
// Unit 141: sub_13ae0 (visible spawn entry) — direct unit for the former
// transitive (13d68/13dd6/13e15 already have direct units 4-6).
int v2_fntest_call_sub_13ae0(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    FtOnOriginal on_original;   // 13809 -> 13e52 template resolve
    int cf = v2_spawn_visible_entry_13ae0(w, si, di) ? 1 : 0;
    return cf;
}
// Unit 126: sub_13bbd — spawn one permanent spawn-table entry.
int v2_fntest_call_sub_13bbd(uint8_t* test_shadow, uint16_t si, uint16_t di) {
    GameState w{test_shadow};
    FtOnOriginal on_original;
    int cf = v2_spawn_permanent_entry_13bbd(w, si, di) ? 1 : 0;
    return cf;
}

// Unit 119: sub_12fe5 — per-object sub-sprite catch-up (delta-fn via bx).
void v2_fntest_call_sub_12fe5(uint8_t* test_shadow, uint16_t di, uint16_t bx_type) {
    GameState w{test_shadow};
    v2_subsprite_catchup_12fe5(w, di, (int)(bx_type / 2));
}

// Unit 118: sub_13916 — collision resolve sweep.
void v2_fntest_call_sub_13916(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_collision_resolve_13916(w);
}

// Units 116-117: sub_1386b (velocity apply sweep) / sub_1625d (ground snap).
void v2_fntest_call_sub_1386b(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_apply_velocity_1386b(w);
}
void v2_fntest_call_sub_1625d(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_ground_snap_1625d(w);
}
// K2b units (48-53): spawn-table parsers, glyph writer, seg001 text config.
uint16_t v2_fntest_call_sub_11383(uint8_t* test_shadow) { GameState w{test_shadow}; return v2_spawn_table_end_11383(w); }

// Wave B3a: pure helpers. Delta scalers are plain int16 functions; RNG runs
// over the scratch DS; sub_12345 is the input-pair clear ([3B6]/[3B8]).
int16_t v2_fntest_call_delta(int which, int16_t d) {
    return which == 0 ? v2_delta_1227e(d)
         : which == 1 ? v2_delta_122c0(d) : v2_delta_122f3(d);
}
// Units 33-36: spawn/despawn slot family — pure DS leaf mirrors, no VM state.
// which: 0=sub_13c0c (despawn cull), 1=sub_13d68 (slot run alloc, returns CF),
//        2=sub_13dd6 (slot init), 3=sub_13e15 (slot size/type init).
int32_t v2_fntest_call_snapfam(uint8_t* test_shadow, int which, uint16_t si) {
    GameState w{test_shadow};
    switch (which) {
    case 0: v2_despawn_bounds_13c0c(w); return -1;
    case 1: return v2_slot_alloc_13d68(w, si) ? 1 : 0;
    case 2: v2_slot_init_13dd6(w, si); return -1;
    default: v2_slot_size_init_13e15(w, si); return -1;
    }
}
void v2_fntest_call_sub_13dd6(uint8_t* test_shadow, uint16_t si) {
    GameState w{test_shadow};
    v2_slot_init_13dd6(w, si);
}
void v2_fntest_call_sub_13e15(uint8_t* test_shadow, uint16_t si) {
    GameState w{test_shadow};
    v2_slot_size_init_13e15(w, si);
}
