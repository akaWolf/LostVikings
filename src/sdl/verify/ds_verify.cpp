// ds_verify.cpp — the sound slots of both sides: the words of ds:990Eh..991Eh, which the skip set of the whole compare
// (engine/ds_hash.cpp) passes over.
#include <cstdint>
#include <cstdio>
#include "verify/ds_verify.h"
#include "engine/ds_hash.h"
#include "engine/fntest.h"
#include "engine/words.h"
#include "headless/headless_dump.h"
#include "verify/judge.h"

static const uint16_t v2_audio_slot_h_off[4] = {0x990E, 0x9910, 0x9912, 0x9914};
static const uint16_t v2_audio_slot_s_off[4] = {0x9918, 0x991A, 0x991C, 0x991E};

// v2_verify_audio_slots (SDL-pool leak checker) removed with the pools —
// the native driver owns slot lifecycle; the DS-vs-DS symmetry check remains.

// Symmetry verify: orig + v2 DS slot tables must show the same handles for the same effects in the same slots. (An
// effect that has ended by itself leaves its handle in the slot on both sides: the driver's status is asked when the slot
// is wanted, sub_177BB.) Called once a frame, both programs standing at its top. Only meaningful in test mode. Caller
// passes both pointers.
void v2_verify_audio_slots_symmetry(uint8_t* real_ds, uint8_t* shadow_ds, int frame) {
    if (!real_ds || !shadow_ds) return;
    v2_judge_add(V2_JS_AUDIO_SLOTS);
    for (int i = 0; i < 4; i++) {
        uint16_t r_h = ld16u(real_ds   + v2_audio_slot_h_off[i]);
        uint16_t s_h = ld16u(shadow_ds + v2_audio_slot_h_off[i]);
        uint16_t r_s = ld16u(real_ds   + v2_audio_slot_s_off[i]);
        uint16_t s_s = ld16u(shadow_ds + v2_audio_slot_s_off[i]);
        if (r_h != s_h || r_s != s_s) {
            static bool _logged[4] = {false};
            if (!_logged[i]) {
                _logged[i] = true;
                fprintf(stderr, "V2-AUDIO-ASYMMETRY[f%d]: slot=%d real(h=%04X,s=%04X) != shadow(h=%04X,s=%04X)\n",
                    frame, i, r_h, r_s, s_h, s_s);
#ifdef HEADLESS
                char buf[128];
                snprintf(buf, sizeof(buf), "slot=%d real(h=%04X,s=%04X) shadow(h=%04X,s=%04X)", i, r_h, r_s, s_h, s_s);
                headless_dump_divergence("audio-sym", frame, buf);
#endif
            }
        }
    }
}
int v2_fntest_ds_skip(uint32_t addr) {
    return v2_ds_hash_skip(addr) ? 1 : 0;
}
