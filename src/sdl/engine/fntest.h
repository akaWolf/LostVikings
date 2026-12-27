// fntest.h — what the engine gives the function tests (v2_fn_test.cpp): thin exports over the static replicas and
// tables of its files. The wrappers of engine/<file>.cpp stand in engine/fntest/<file>.inc, which that file includes
// at its end in test mode only (#ifndef V2_ONLY): a wrapper reaches the file's statics, and the game is built
// without it. A wrapper runs one mirror on a test image of DS (test_shadow) with the unit's register inputs; the
// name carries the original function's address.
#pragma once
#include <cstdint>

// The unit world's switches in the engine: the interpreter loops stay allowed (bytecode in a test segment is
// outside the generated code's domain); a unit may point a segment word at the game DS segment — the mirror then
// reads and writes the unit's scratch DS (override = the segment value, ptr = the scratch image; 0 = off).
extern int v2_fntest_loop_allowed;
extern uint16_t v2_fntest_ds_seg_override;
extern uint8_t* v2_fntest_ds_seg_ptr;

// A mirror run on the original's own memory: for the life of this object every segment is linear in m2c::m, where the
// oracle's raddr has it (v2_replay_verify_active). What the mirror stores there is taken back at the end — it is the
// image every later case's oracle starts from — unless the unit compares it first: with v2_fntest_far_keep set the
// stores stay until the unit takes them back itself (v2_fntest_far_undo).
struct FtOnOriginal {
    bool was;
    FtOnOriginal();
    ~FtOnOriginal();
};
struct GameState;
struct V2Seg;
// A script's segment that is no segment of the case: `bytes` and the 64K from there on, with the sixteen behind them —
// the case's own DS image, or a zone of the original's memory.
V2Seg v2_fntest_seg_at(const GameState& w, uint8_t* bytes);
extern bool v2_fntest_far_keep;
void v2_fntest_far_undo();

int v2_fntest_set_data_file_v2(const char* path);
// The chunk readers on a unit's world, at the original's addresses: the chunk decompressed to es:di (the bytes
// stored), the raw chunk read into the segment the world's ds:2E77h names (the plane size stands in ds:2BBCh).
uint32_t v2_fntest_call_read_chunk_at(uint8_t* world, uint16_t chunk_id, uint16_t es, uint16_t di);
void v2_fntest_call_raw_chunk_at(uint8_t* world, uint16_t chunk_id);
void v2_fntest_set_current_ds(uint16_t v);
void v2_fntest_call_12352_iter(uint8_t* shadow);
void v2_fntest_call_music_dispatch(uint8_t* shadow, uint16_t off);
void v2_fntest_call_115d2(uint8_t* shadow);
int v2_fntest_call_blocking(int which, uint8_t* shadow);   // the procedures that block, whole: loop.inc has the list
void v2_fntest_call_1086f(uint8_t* shadow, int max_iters);
void v2_fntest_call_fade(uint8_t* shadow, int fade_in);
void v2_fntest_call_sub_12d2c(uint8_t* test_shadow);
uint16_t v2_fntest_call_sub_112ae(uint8_t* test_shadow, uint16_t di);
uint16_t v2_fntest_call_sub_1167a(uint8_t* test_shadow, uint16_t di);
uint16_t v2_fntest_call_sub_116ae(uint8_t* test_shadow, uint16_t di);
void v2_fntest_call_sub_11b0b(uint8_t* test_shadow);
void v2_fntest_call_sub_10813(uint8_t* test_shadow);
uint8_t* v2_fntest_sprite_shadow_win(uint32_t off);
void v2_fntest_call_sub_14207(uint8_t* test_shadow);
void v2_fntest_call_11204(uint8_t* shadow);
void v2_fntest_call_sub_15972(uint8_t* test_shadow, uint16_t ax, uint16_t di);
int v2_fntest_ds_skip(uint32_t addr);
int v2_fntest_call_sub_161a1(uint8_t* test_shadow, uint16_t di, uint16_t si);
void v2_fntest_call_sub_15da8(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di);
void v2_fntest_call_sub_15d6b(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di);
int v2_fntest_call_sub_13d68(uint8_t* test_shadow, uint16_t si);
void v2_fntest_call_sub_13c0c(uint8_t* test_shadow);
void v2_fntest_call_sub_1064b(uint8_t* test_shadow);
void v2_fntest_call_sub_10704(uint8_t* test_shadow);
void v2_fntest_call_sub_10753(uint8_t* test_shadow);
void v2_fntest_call_sub_17496(uint8_t* test_shadow, uint16_t si_speed);
void v2_fntest_call_sub_1746c(uint8_t* test_shadow, uint16_t si_speed);
void v2_fntest_call_sub_101be(uint8_t* test_shadow);
void v2_fntest_call_sub_10255(uint8_t* test_shadow, uint16_t si, uint16_t dx);
void v2_fntest_call_sub_1020f(uint8_t* test_shadow, uint16_t si, uint16_t dx);
void v2_fntest_call_sub_12fc6(uint8_t* test_shadow);
void v2_fntest_call_sub_12fcb(uint8_t* test_shadow);
void v2_fntest_call_sub_12fd0(uint8_t* test_shadow);
void v2_fntest_call_sub_11192(uint8_t* test_shadow);
void v2_fntest_call_sub_111a1(uint8_t* test_shadow);
void v2_fntest_call_sub_111df(uint8_t* test_shadow);
void v2_fntest_call_sub_11784(uint8_t* test_shadow);
void v2_fntest_call_sub_137f1(uint8_t* test_shadow);
void v2_fntest_call_sub_12fb3(uint8_t* test_shadow);
void v2_fntest_call_sub_12ca3(uint8_t* test_shadow);
void v2_fntest_call_sub_12ce4(uint8_t* test_shadow);
void v2_fntest_call_sub_108b8(uint8_t* test_shadow);
void v2_fntest_call_sub_12816(uint8_t* test_shadow);
void v2_fntest_call_sub_13ba5(uint8_t* test_shadow);
void v2_fntest_call_sub_12549(uint8_t* test_shadow, uint16_t ax);
int v2_fntest_call_sub_11cbb(uint8_t* test_shadow);
int v2_fntest_call_sub_15911(uint8_t* test_shadow, uint16_t di, uint16_t si);
void v2_fntest_call_sub_11446(uint8_t* test_shadow);
void v2_fntest_call_sub_11569(uint8_t* test_shadow, uint16_t di);
void v2_fntest_call_sub_173c7(uint8_t* test_shadow);
void v2_fntest_set_tilemap(const uint8_t* data, uint32_t len);
uint8_t* v2_fntest_tilemap_ptr(void);
void v2_fntest_set_gs_tiledata(const uint8_t* data, uint32_t len);
uint8_t* v2_fntest_fs_ptr(void);
void v2_fntest_clear_fs(uint8_t fill);
void v2_fntest_set_animdata(const uint8_t* data, uint32_t len);
void v2_fntest_call_sub_13a0e(uint8_t* test_shadow);
void v2_fntest_call_sub_1450b(uint8_t* test_shadow, uint16_t al, uint16_t si, uint16_t di);
void v2_fntest_call_sub_10e99(uint8_t* test_shadow);
void v2_fntest_call_sub_11c52(uint8_t* test_shadow);
int v2_fntest_call_sub_15d3c(uint8_t* test_shadow, uint16_t si, uint16_t di);
int v2_fntest_call_sub_15d42(uint8_t* test_shadow, uint16_t si, uint16_t di);
int v2_fntest_call_sub_15cef(uint8_t* test_shadow, uint16_t si, uint16_t di);
int v2_fntest_call_sub_15cf5(uint8_t* test_shadow, uint16_t si, uint16_t di);
int v2_fntest_call_sub_15de5(uint8_t* test_shadow, uint16_t filter, uint16_t di);
int v2_fntest_call_sub_15df2(uint8_t* test_shadow, uint16_t filter, uint16_t di);
int v2_fntest_call_sub_15fb1(uint8_t* test_shadow, uint16_t filter, uint16_t di);
int v2_fntest_call_sub_15fbe(uint8_t* test_shadow, uint16_t filter, uint16_t di);
int v2_fntest_call_sub_1603e(uint8_t* test_shadow, uint16_t filter, uint16_t di);
int32_t v2_fntest_call_sub_158f5(uint8_t* test_shadow, uint16_t filter, uint16_t di);
void v2_fntest_call_sub_1592d(uint8_t* test_shadow, uint16_t ax, uint16_t di);
void v2_fntest_call_sub_15505(uint8_t* test_shadow, uint16_t si, uint16_t di);
void v2_fntest_call_sub_15517(uint8_t* test_shadow);
int16_t v2_fntest_call_sub_16390(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di);
int v2_fntest_call_sub_13d30(uint8_t* test_shadow, uint16_t di);
int32_t v2_fntest_call_sub_13d52(uint8_t* test_shadow);
int32_t v2_fntest_call_sub_12f82(uint8_t* test_shadow, uint16_t ax);
int v2_fntest_call_sub_13e52(uint8_t* test_shadow, uint16_t si, uint16_t bx);
int32_t v2_fntest_call_sub_13809(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di);
uint32_t v2_fntest_call_sub_13fc2(uint8_t* test_shadow, uint16_t ax, uint16_t si, uint16_t di);
void v2_fntest_call_sub_1712b(uint8_t* test_shadow);
void v2_fntest_call_sub_171dc(uint8_t* test_shadow);
void v2_fntest_call_sub_17049(uint8_t* test_shadow);
void v2_fntest_call_sub_170b9(uint8_t* test_shadow);
void v2_fntest_call_sub_16e75(uint8_t* test_shadow);
void v2_fntest_call_sub_16f5f(uint8_t* test_shadow);
void v2_fntest_call_sub_16ded(uint8_t* test_shadow);
void v2_fntest_call_sub_16dc1(uint8_t* test_shadow, uint16_t bx);
void v2_fntest_call_sub_16dd9(uint8_t* test_shadow, uint16_t bx);
void v2_fntest_call_sub_1689e(uint8_t* test_shadow, uint16_t si, uint16_t di);
// The drawing passes of 0E25h (engine/fntest/video.inc), on the engine's own memory; the arguments are the
// registers the original takes them in.
void v2_fntest_call_sub_1c8f1(uint8_t* test_shadow, uint16_t ax);
void v2_fntest_call_sub_1cd7d(uint8_t* test_shadow, uint16_t cx, uint16_t dx, uint16_t si, uint16_t bp);
int v2_fntest_call_sub_1cdef(uint8_t* test_shadow, uint16_t di);
void v2_fntest_call_sub_1de05(uint8_t* test_shadow);
void v2_fntest_call_sub_1df6a(uint8_t* test_shadow);
void v2_fntest_call_sub_1e0c7(uint8_t* test_shadow);
uint8_t* v2_fntest_vga_ptr(void);
void v2_fntest_call_sub_139ef(uint8_t* test_shadow);
void v2_fntest_call_sub_13a14(uint8_t* test_shadow);
void v2_fntest_call_sub_13a34(uint8_t* test_shadow);
void v2_fntest_call_sub_165aa(uint8_t* test_shadow);
void v2_fntest_call_sub_166e8(uint8_t* test_shadow);
void v2_fntest_call_sub_16710(uint8_t* test_shadow);
void v2_fntest_call_sub_16661(uint8_t* test_shadow);
uint16_t v2_fntest_call_sub_13084(uint8_t* test_shadow, uint16_t bx, uint16_t obj);
void v2_fntest_call_sub_135cf(uint8_t* test_shadow, uint16_t di);
void v2_fntest_call_sub_1406d(uint8_t* test_shadow);
void v2_fntest_call_sub_1673c(uint8_t* test_shadow);
int v2_fntest_call_sub_13ae0(uint8_t* test_shadow, uint16_t si, uint16_t di);
int v2_fntest_call_sub_13bbd(uint8_t* test_shadow, uint16_t si, uint16_t di);
void v2_fntest_call_sub_13c93(uint8_t* test_shadow, uint16_t di);
void v2_fntest_call_sub_12fe5(uint8_t* test_shadow, uint16_t di, uint16_t bx_type);
void v2_fntest_call_sub_13916(uint8_t* test_shadow);
void v2_fntest_call_sub_1386b(uint8_t* test_shadow);
void v2_fntest_call_sub_1625d(uint8_t* test_shadow);
void v2_fntest_call_sub_136a0(uint8_t* test_shadow, uint16_t si);
void v2_fntest_call_sub_13757(uint8_t* test_shadow, uint16_t si);
int32_t v2_fntest_call_sub_15788(uint8_t* test_shadow, uint16_t pc);
int32_t v2_fntest_call_getter(uint8_t* test_shadow, uint16_t pc, uint16_t ax_mode, int shr3);
int32_t v2_fntest_call_setter(uint8_t* test_shadow, uint16_t pc, uint16_t value, uint16_t ax_mode);
int32_t v2_fntest_call_bittest(uint8_t* test_shadow, uint16_t pc, int which);
int v2_fntest_call_sub_163ac(uint8_t* test_shadow);
void v2_fntest_call_sub_16235(uint8_t* test_shadow, uint16_t si, uint16_t di);
uint16_t v2_fntest_call_sub_16243(uint8_t* test_shadow, uint16_t di);
int v2_fntest_call_sub_1584e(uint8_t* test_shadow, uint16_t pc);
int v2_fntest_call_sub_157eb(uint8_t* test_shadow, uint16_t pc);
int v2_fntest_call_sub_155d6(uint8_t* test_shadow, uint16_t pc);
int v2_fntest_call_sub_156c0(uint8_t* test_shadow, uint16_t pc);
void v2_fntest_call_sub_15530(uint8_t* test_shadow);
void v2_fntest_call_sub_15546(uint8_t* test_shadow);
void v2_fntest_call_sub_1555c(uint8_t* test_shadow, uint16_t si);
void v2_fntest_call_sub_15569(uint8_t* test_shadow, uint16_t si);
uint16_t v2_fntest_call_sub_11383(uint8_t* test_shadow);
uint16_t v2_fntest_call_sub_1133a(uint8_t* test_shadow, uint16_t di);
uint16_t v2_fntest_call_sub_1241e(uint8_t* test_shadow, uint16_t al, uint16_t si, uint16_t di);
void v2_fntest_call_sub_12515(uint8_t* test_shadow, uint16_t ax);
uint16_t v2_fntest_call_sub_12529(uint8_t* test_shadow, uint16_t bx);
void v2_fntest_call_sub_11397(uint8_t* test_shadow);
void v2_fntest_call_sub_113b0(uint8_t* test_shadow);
void v2_fntest_call_sub_113d8(uint8_t* test_shadow);
void v2_fntest_call_sub_116e3(uint8_t* test_shadow);
void v2_fntest_call_anim(uint8_t* test_shadow, uint16_t obj, int which);
void v2_fntest_call_tile(int which, uint8_t* test_shadow, uint16_t si, uint16_t di, uint16_t ax_in, uint16_t* out_ax);
uint16_t v2_fntest_call_sub_14199_raw(uint8_t* test_shadow, uint16_t x, uint16_t y);
void v2_fntest_call_ch_getter(int ch, uint8_t* test_shadow, uint16_t pc, uint16_t testseg, uint16_t* out_val, uint16_t* out_pc);
void v2_fntest_call_b3b(int which, uint8_t* test_shadow, uint16_t pc, uint16_t testseg, uint16_t si_in, uint16_t di_in, uint16_t* out_ax, uint16_t* out_pc, uint16_t* out_si, uint16_t* out_di);
void v2_fntest_call_hud(int which, uint8_t* test_shadow, uint16_t si_in, uint16_t* out_si);
void v2_fntest_call_hudvga(int which, uint8_t* shadow, uint16_t ax, uint16_t bx, uint16_t si, uint16_t di);
int v2_fntest_call_105cb(uint8_t* shadow, uint16_t* out_ax);
void v2_fntest_call_1797b(uint8_t* shadow);
void v2_fntest_call_111b1(uint8_t* shadow);
void v2_fntest_call_11439(uint8_t* shadow);
int v2_fntest_call_pw_gate(const uint8_t* shadow);
int v2_fntest_call_frame_flags(uint8_t* shadow);
int v2_fntest_call_12250(uint8_t* shadow, uint16_t di, uint16_t* out_ax);
void v2_fntest_call_12388(uint8_t* shadow, uint16_t si, uint16_t di, uint16_t ax);
int16_t v2_fntest_call_delta(int which, int16_t d);
uint16_t v2_fntest_call_rng_12312(uint8_t* test_shadow);
void v2_fntest_call_clear_12345(uint8_t* test_shadow);
int v2_fntest_call_search(uint8_t* test_shadow, int which, uint16_t filter, uint16_t obj);
int32_t v2_fntest_call_scan(uint8_t* test_shadow, int which, uint16_t filter, uint16_t obj);
void v2_fntest_call_pal(uint8_t* test_shadow, int which, uint8_t* dac_out768);
void v2_fntest_reset_v2_dac(void);
uint8_t* v2_fntest_dac_shadow_ptr(void);
void v2_fntest_call_vm_exec(uint8_t* test_shadow, uint16_t si);
void v2_fntest_call_sub_13dd6(uint8_t* test_shadow, uint16_t si);
void v2_fntest_call_sub_13e15(uint8_t* test_shadow, uint16_t si);
