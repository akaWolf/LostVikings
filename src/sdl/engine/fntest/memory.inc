// memory.inc — the function tests' wrappers over the replicas of engine/memory.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of memory.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// A key is delivered to the two worlds (engine/input.cpp) where the original's data segment is known to lie: test mode's
// start says so (v2_set_m2c_base), and the units that press keys do.
void v2_fntest_orig_ds_known() { v2_vm_real_ds_ptr = v2_m2c_base + (uint32_t)V2_SEG_DATA * 16u; }
// Sprite-shadow window for unit 70's dest-content compare (loop writes from
// offset 0; also lets the runner 0xCC-baseline / porch-corrupt the window).
uint8_t* v2_fntest_sprite_shadow_win(uint32_t off) {
    return (off < V2_SPRITE_SHADOW_SIZE) ? g_engine.mem.sprite + off : nullptr;
}

void v2_fntest_set_tilemap(const uint8_t* data, uint32_t len) {
    if (len > V2_TILEMAP_SHADOW_SIZE) len = V2_TILEMAP_SHADOW_SIZE;
    memset(g_engine.mem.tilemap, 0, V2_TILEMAP_SHADOW_SIZE);
    memcpy(g_engine.mem.tilemap, data, len);
}
uint8_t* v2_fntest_tilemap_ptr(void) { return g_engine.mem.tilemap; }
void v2_fntest_set_gs_tiledata(const uint8_t* data, uint32_t len) {
    if (len > V2_GS_TILEDATA_SIZE) len = V2_GS_TILEDATA_SIZE;
    memset(g_engine.mem.gs_tiledata, 0, V2_GS_TILEDATA_SIZE);
    memcpy(g_engine.mem.gs_tiledata, data, len);
}
uint8_t* v2_fntest_fs_ptr(void) { return g_engine.mem.fs; }
V2Seg v2_fntest_seg_at(const GameState& w, uint8_t* bytes) {
    V2Seg s;
    s.g = &w; s.base = bytes; s.own = s.held = V2_DS_IMAGE_SIZE;
    return s;
}
bool v2_fntest_far_keep = false;
void v2_fntest_far_undo() {
    for (size_t i = g_far_undo.size(); i-- > 0; ) *g_far_undo[i].at = g_far_undo[i].was;
    g_far_undo.clear();
}
FtOnOriginal::FtOnOriginal() : was(v2_replay_verify_active) { v2_replay_verify_active = true; }
FtOnOriginal::~FtOnOriginal() {
    v2_replay_verify_active = was;
    if (!v2_fntest_far_keep) v2_fntest_far_undo();
}
void v2_fntest_clear_fs(uint8_t fill) { memset(g_engine.mem.fs, fill, 0x10000); }
void v2_fntest_set_animdata(const uint8_t* data, uint32_t len) {
    if (len > V2_ANIMDATA_SHADOW_SIZE) len = V2_ANIMDATA_SHADOW_SIZE;
    memset(g_engine.mem.animdata, 0, V2_ANIMDATA_SHADOW_SIZE);
    memcpy(g_engine.mem.animdata, data, len);
    g_engine.mem.animdata_valid = true;
}
uint8_t* v2_fntest_vga_ptr(void) {
    return g_engine.video.vga;
}

void v2_fntest_reset_v2_dac(void) { memset(g_engine.video.dac, 0, 768); }
uint8_t* v2_fntest_dac_shadow_ptr(void) { return g_engine.video.dac; }
