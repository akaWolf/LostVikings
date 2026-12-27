// ds_hash.cpp — the hash of a DS image and the set of bytes it passes over: the words that are no state of the game
// — the host's DOS and BIOS words, the sound driver's block, what the render thread writes on its own clock. The
// game takes the hash for the co-op lockstep's frame check (v2_phase_frame_end) and for its DS hash diagnostic
// (V2_DSHASH); test mode's compares with the original (verify/) share the set.
#include <cstdint>
#include <cstddef>
#include "engine/ds_hash.h"
#include "v2_ds_layout.h"
#include "v2_hash_hot.h"   // (IV) -O2 island for the replay-verify hash kernels

// ============================================================================
// Verify skip ranges — table-driven for centralization.
//
// Each entry: [start, end] inclusive byte offsets in DS to exclude from
// v2_ds_hash comparison + per-byte init verify. Reasons documented per entry.
//
// PREVIOUSLY in tasks but NOW IN-SYNC (no skip needed — fix moved to mirror):
//   ds:0x2E5C..0x2E7C DosMemAlloc seg addrs → v2_record_alloc mirrors
//   ds:0x2E6A..0x2E70 sound seg ptrs (sub_10E85) → same mechanism
//   ds:0x8638..0x863C PRNG seed → v2_vm_op_55_load_rand reads/writes shadow ds:0x8639
//   ds:0xA398..0xA39C VGA page flip counter → v2_ds_modify_mutex atomic
// These ranges DO still appear in init-time skip (v2_ds_init_extra_skips) because
// they diverge at sub_11080 init before mirror mechanisms catch up.
// ============================================================================
const VerifySkip v2_ds_skip_ranges[V2_DS_SKIP_RANGES] = {
    // DOS/BIOS system state (not VM-controlled — host environment)
    {0x86AC, 0x86B0, "DOS INT 24h vector (#94)"},
    {0x86D0, 0x86D0, "BIOS checksum (#95)"},
    // {DS_LAST_CHAR,0x028D} skip REMOVED: the letter channel is now a
    // frame-boundary snap (sdl_int9_char_pending), both DS get it at one point.
    // VGA hardware state
    {0x9300, 0x9300, "VGA mode byte (#97)"},
    // Sound system — v2 doesn't fully replicate AIL/XMI
    {0x9934, 0x9934, "XMI buffer pointer (#99 sub_10E85 normalize, not in v2)"},
    {0x98E4, 0x9950, "AIL sound driver state (#98/#100/#102 merged)"},
    // VGA page-flip / vsync counter — render-thread async update
    {DS_VSYNC_COUNT, DS_VSYNC_COUNT, "word_3287C VGA interrupt race — orig pending, v2 clears immediate"},
    // Sound segment pointers — sub_10E85 normalize results (v2 doesn't mirror)
    {0x2E6A, 0x2E70, "sound segment pointers (#93 partial — sub_10E85 result fields)"},
};

// Bitmap cache over the static skip table: the linear range scan
// cost 30% of total CPU inside v2_ds_hash (16384 dwords × ~40 ranges × 2
// hashes per opcode). The table is static const — build the byte-granular
// lookup once; every caller (dword-step hash, byte/word-step verify loops)
// gets bit-identical answers.
// (IV) bitmap + interval walk now live in v2_hash_hot.cpp (-O2 island) —
// same table, same byte-granular answers. This wrapper keeps the old name
// for every byte/word-step verify loop.
static inline void v2_ds_skip_ensure() {
    static bool built = false;
    if (built) return;
    static V2hRange rs[sizeof(v2_ds_skip_ranges) / sizeof(v2_ds_skip_ranges[0])];
    for (size_t k = 0; k < sizeof(v2_ds_skip_ranges) / sizeof(v2_ds_skip_ranges[0]); k++) {
        rs[k].start = v2_ds_skip_ranges[k].start;
        rs[k].end   = v2_ds_skip_ranges[k].end;
    }
    v2h_skip_build(rs, (int)(sizeof(rs) / sizeof(rs[0])));
    built = true;
}
bool v2_ds_hash_skip(uint32_t i) {
    v2_ds_skip_ensure();
    return v2h_ds_skip(i);
}
// The verify skip set for the V2_DSHASH=2 diagnostic (v2_render_funcs.cpp): the same
// byte-granular answers as every verify loop gets.
bool v2_ds_verify_skip(uint32_t i) { return v2_ds_hash_skip(i); }

// DS hash for per-opcode comparison.
// Skips ONLY ranges where orig has real DOS/AIL/VGA state that v2 cannot replicate
// (because it stubs those subsystems). Segment-pointer tables now match via
// DosMemAlloc replay (v2_record_alloc), so they are NOT skipped.
// v2_ds_hash_skip & v2_ds_skip_ranges stand at the top of this file; v2_vm_verify_after_init
// (verify/ds_verify.cpp) walks the table too, through engine/ds_hash.h.

uint32_t v2_ds_hash(const uint8_t* ds) {
    v2_ds_skip_ensure();
    return v2h_ds_hash(ds);   // (IV) -O2 kernel, bit-identical order/polynomial
}
