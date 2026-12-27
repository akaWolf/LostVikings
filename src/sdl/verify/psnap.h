// psnap.h — what psnap.cpp gives the other files: the phase snapshots of test mode: the original's DS at every phase
// against the mirror's.
#pragma once
#include <cstdint>

// A phase snapshot of the original's DS (PSNAP; phase_idx = V2PhaseSnapIdx, below): the mirror's shadow is
// compared with it at the same phase.
void v2_record_orig_phase_snap(int phase_idx);
// The original's DS hash after step idx of the post-VM chain (0: sub_1386b, 1: sub_1625d, 2: sub_15546, 3: sub_13916,
// 4: sub_1064b); the frame of these snapshots (bumped by the idx = 0 record, once per game frame).
void v2_record_orig_post_vm_hash(int idx);
extern int v2_orig_post_vm_frame;
// The original's DS as recorded at such a step — null before the step's first record and after a level load dropped
// the records (v2_invalidate_postvm_snaps).
uint8_t* v2_orig_post_vm_bytes(int idx);
// Right after the original's sub_115d2 completes: its exact DS for the mirror's comparison (the listener of the
// level load's first frame compares and clears the flag: verify/watch.cpp).
void v2_save_115d2_snapshot(uint8_t* orig_ds);
extern uint8_t v2_115d2_snapshot[0x10000];
extern bool v2_115d2_snapshot_valid;
// The original's segments at three points of the level load (saved by seg000, compared by v2_load_level_data): FS
// after the chunk 3 decompress, the GS tile data after sub_11204, FS after sub_173c7.
extern uint8_t v2_orig_fs_after_chunk3[8192];
extern bool v2_orig_fs_after_chunk3_valid;
extern uint8_t v2_orig_gs_tiledata_snapshot[4096];
extern bool v2_orig_gs_tiledata_snapshot_valid;
extern uint8_t v2_orig_fs_after_173c7[0x6000];
extern bool v2_orig_fs_after_173c7_valid;

// The phase-snapshot (PSNAP) summary at exit.
void v2_dump_psnap_summary();

// The points of the universal phase snapshot infrastructure (verify/psnap.cpp). At the points of
// v2_level_init_render_115d2 the listener (verify/watch.cpp) calls v2_compare_phase_snap() using transition-frame
// indices V2_PSNAP_T_SF1_VM_END..V2_PSNAP_T_SF4_END.
enum V2PhaseSnapIdx {
    V2_PSNAP_FRAME_BEGIN = 0,
    V2_PSNAP_PRE_VM_END,
    V2_PSNAP_VM_END,
    V2_PSNAP_POST_VM_END,
    V2_PSNAP_RENDER1_END,
    V2_PSNAP_POST_FLIP1_END,
    V2_PSNAP_RENDER2_END,
    V2_PSNAP_POST_FLIP2_END,
    V2_PSNAP_RENDER3_END,
    V2_PSNAP_POST_FLIP3_END,
    V2_PSNAP_T_SF1_VM_END,
    V2_PSNAP_T_SF1_POSTVM_END,
    V2_PSNAP_T_SF1_PF1_END,
    V2_PSNAP_T_SF1_PF2_END,
    V2_PSNAP_T_SF2_PF_END,
    V2_PSNAP_T_SF3_PF_END,
    V2_PSNAP_T_SF4_END,
    // Main game-loop per-sub-function snapshots (POST_VM phase, between sub_1386b..sub_1064b).
    // Closes granularity gap left by removed _postvm_diverge_trap legacy: byte-level diff
    // shows exactly which of the 5 sub-functions introduced the divergence, not just
    // "happened somewhere in the 5-call sequence" (VM_END → POST_VM_END aggregate).
    V2_PSNAP_MAIN_AFTER_1386B,  // post gravity/velocity apply
    V2_PSNAP_MAIN_AFTER_1625D,  // post ground detection / Y snap
    V2_PSNAP_MAIN_AFTER_15546,  // post collision detection VM
    V2_PSNAP_MAIN_AFTER_13916,  // post collision resolution
    V2_PSNAP_MAIN_AFTER_1064B,  // post camera follow
    V2_PSNAP_COUNT
};

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
void v2_phase_diverge_trap(uint8_t* shadow, const char* label, const uint16_t* watch, size_t n, bool* found);
void v2_invalidate_postvm_snaps();
void v2_compare_phase_snap(int prev_phase_idx, const char* my_phase_name);
void v2_postvm_check_hash(uint8_t* shadow, const char* label, int idx);
