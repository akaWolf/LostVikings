// input.h — what input.cpp gives the other files: the input words: the read of sub_12352, the keyboard's mirror on
// the shadow DS, the demo input.
#pragma once
#include <cstdint>
#include "engine/engine.h"  // Engine::IntroKeys
#include "v2_gamestate.h"   // GameState

extern uint16_t v2_input_snapshot;   // input_keys as the original's sub_12352 took it (test mode: seg000 stores it for the mirror's read)
// The render thread writes the original's word_30bbe (ds:0x86DE) directly — the DOS INT 9 ISR's semantics: an atomic
// OR / AND-NOT — and reports the same to the mirror: every stored phase snapshot is patched in lockstep, and the
// shadow word takes the bit when the game thread applies what was reported (at each phase's start).
void v2_shadow_input_or(uint16_t bit);
void v2_shadow_input_and_not(uint16_t bit);
void v2_shadow_input_apply(GameState& g);   // the game thread: the reported key bits into the state's keyboard word, in their order
// The shadow word_288AC (the intro mode flag), read by the render thread's KEYDOWN handler for the mirror of the
// INT 9 ISR's intro dispatch (eip 0x6458).
uint16_t v2_shadow_word_288ac();
// The INT 9 letter channel on the shadow: the character of a DOS scan code through the original's own
// table in DS, into [28C].
void v2_mirror_int9_char(GameState& g, uint8_t dos_scan);
// The SDL replacement for the orig int 9 ISR's effect on word_30bbe in INTRO mode (word_288ac == 0x8000: a non-spec
// key sets the word to 0xFFFF, the any-key edge; movement keys do not leak into the game) — applied to the OR'd ax
// at the read point, by the original's sub_12352 (test mode) and by the mirror's read (game build).
uint16_t v2_input_intro_mask(Engine::IntroKeys& ik, uint16_t prev_ax_or, uint16_t word_288ac, uint16_t input);
extern Engine::IntroKeys v2_orig_intro_keys;   // test mode: the handler's state of the original's world (seg000's sub_12352 hands it in)
// The mirror of the spec-key OR-ins of the original's sub_10350 on the shadow, synchronously on the game thread
// BEFORE the original's F10 detection runs (the prompt's entry signal inside the same frame reads them).
void v2_quit_keys_taken(GameState& g);   // F10, Alt, X, Q: the bytes sub_10350 looks at

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
uint16_t v2_input_or(GameState& g, uint16_t ax_prev);
void v2_input_clear_12345(GameState& g);   // sub_12345 (eips 0x2345..0x2351): input state clear.
void v2_read_input_12352_iter(GameState& g);   // Helper: replicate orig sub_12352 input read into shadow DS.
void v2_demo_input_12d72(GameState& g);   // sub_12d72: demo input record/replay tick.
