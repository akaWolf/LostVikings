// ds_hash.cpp — the hash of a DS image by which two games are compared, and the words it passes over (ds_hash.h).
#include <cstdint>
#include <cstddef>
#include "engine/ds_hash.h"
#include "v2_ds_layout.h"
#include "v2_hash_hot.h"   // (IV) -O2 island for the replay-verify hash kernels

// The words in which two games that run in step may differ: what the sound driver keeps in the DS — in the game it ticks on the
// audio device's clock —, and where the sound's chunks lie, which another card's have in another size. (The rest of the table
// is 0 in every game; it stays, because the hash of a game is compared with the hash of an older one's.)
struct DsRange { uint16_t start, end; };          // both of them inside
static const DsRange v2_ds_skip_ranges[] = {
    {0x86AC, 0x86B0},                             // the critical-error handler's vector as DOS had it: the port has none
    {0x86D0, 0x86D0},                             // the sum of the BIOS ROM: the port has none
    {0x9300, 0x9300},                             // the video mode the game was started in
    {0x9934, 0x9934},
    {0x98E4, 0x9950},                             // the driver's words
    {DS_VSYNC_COUNT, DS_VSYNC_COUNT},
    {0x2E6A, 0x2E70},                             // the segments of the sound's chunks
};

// The table as a bitmap and as the runs between its ranges, built once: v2_hash_hot.cpp (a -O2 island).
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
uint32_t v2_ds_hash(const uint8_t* ds) {
    v2_ds_skip_ensure();
    return v2h_ds_hash(ds);   // (IV) -O2 kernel, bit-identical order/polynomial
}
