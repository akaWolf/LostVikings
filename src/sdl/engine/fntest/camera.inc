// camera.inc — the function tests' wrappers over the replicas of engine/camera.cpp (v2_fn_test.cpp calls them; engine/fntest.h
// declares them). A part of camera.cpp's translation unit in test mode: the file includes this one at its end under
// #ifndef V2_ONLY — the wrappers reach its static replicas, and the game is built without them.

// Camera/scroll cluster (functions defined near v2_camera_follow_1064b in camera.cpp).
// (A wrapper takes the case's image and hands the replica its state: the carrier is bound to that image by the
// harness, v2_fn_test.cpp's ft_world_bind.)
void v2_fntest_call_sub_1064b(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_camera_follow_1064b(w);
}
void v2_fntest_call_sub_10704(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_scroll_step1_10704(w);
}
void v2_fntest_call_sub_10753(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_scroll_step2_10753(w);
}
void v2_fntest_call_sub_17496(uint8_t* test_shadow, uint16_t si_speed) {
    GameState w{test_shadow};
    v2_scroll_left_17496(w, (int16_t)si_speed);
}
void v2_fntest_call_sub_1746c(uint8_t* test_shadow, uint16_t si_speed) {
    GameState w{test_shadow};
    v2_scroll_right_1746c(w, (int16_t)si_speed);
}
// Unit 66 (sub_173c7 FS builder): shadow-zone helpers.
void v2_fntest_call_sub_173c7(uint8_t* test_shadow) { GameState w{test_shadow}; v2_scroll_init_173c7(w); }
// Units 128-130: sub_139ef (viewport bounds leaf) / sub_13a14 / sub_13a34
// (scroll-band spawn scans).
void v2_fntest_call_sub_139ef(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_viewport_bounds_139ef(w);
}
void v2_fntest_call_sub_13a14(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_scroll_spawn_up_13a14(w);
}
void v2_fntest_call_sub_13a34(uint8_t* test_shadow) {
    GameState w{test_shadow};
    v2_scroll_spawn_down_13a34(w);
}
// Units 149-150: sub_16661 (scroll tracker aggregate), sub_1673c (spawn tracker aggregate). (Units 147-148,
// the sprite dirty marks, are in engine/fntest/video.inc.)
void v2_fntest_call_sub_16661(uint8_t* test_shadow) {
    FtOnOriginal on_original;   // band tilegfx resolve
    GameState w{test_shadow};
    v2_scroll_tracker_16661(w);
}
void v2_fntest_call_sub_1673c(uint8_t* test_shadow) {
    FtOnOriginal on_original;   // 13809 template resolve
    GameState w{test_shadow};
    v2_scroll_spawn_tracker_1673c(w);
}
void v2_fntest_call_sub_113b0(uint8_t* test_shadow) { GameState w{test_shadow}; v2_scroll_limits_113b0(w); }
void v2_fntest_call_sub_113d8(uint8_t* test_shadow) { GameState w{test_shadow}; v2_viewport_init_113d8(w); }
