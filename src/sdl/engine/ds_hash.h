// ds_hash.h — what ds_hash.cpp gives the other files: the hash of a DS image and the set of bytes it passes over.
#pragma once
#include <cstdint>

// A range of the verify skip set: [start, end] inclusive byte offsets in DS, and why it is no state to compare.
struct VerifySkip {
    uint16_t start;
    uint16_t end;       // inclusive
    const char* reason;
};
enum { V2_DS_SKIP_RANGES = 7 };
extern const VerifySkip v2_ds_skip_ranges[V2_DS_SKIP_RANGES];

// Byte i of the DS lies in the skip set (the hash's dword walk and the byte / word steps of the compares get the
// same answers); the same under the name the V2_DSHASH=2 diagnostic asks by.
bool v2_ds_hash_skip(uint32_t i);
bool v2_ds_verify_skip(uint32_t i);

// The hash of a DS image without the skip set.
uint32_t v2_ds_hash(const uint8_t* ds);
