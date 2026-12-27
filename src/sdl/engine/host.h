// host.h — what an engine asks of the process around it.
//
// The original's game asked its machine: the keyboard interrupt's bytes and word, the vertical retrace, the VGA's
// registers, DOS. The port's game asks the process: the window's keyboard adapters and the replay behind them
// (render.h, v2_input_recorder.h), the display's pace (v2_timing.h), the presenter (v2_render_funcs.h), the F1 menu
// and the lockstep (app/ui_service.h, v2_net.h), the run's frame budget. Every such question of the engine's code is
// one of the functions below, asked for the state it is given: the engine's files name no adapter and no device.
// (The sound driver is asked through v2_ail.h, and a flip is handed to the presenter by v2_swap_render_buf —
// v2_render_funcs.h.)
//
// The questions are answered by the process's devices for the FRONT engine — the game's own (Engine::front). For
// another engine of the process there are no devices: a question whose answer the game depends on is answered from
// the tape — what the front engine was answered, in the order of its questions — and the rest (the pace, the
// window, the menu, the frame budget) is nothing to it. That is the twin: a second engine that is given the first
// one's answers and must arrive at the first one's state (engine/loop.cpp, V2_TWIN).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
#include "v2_gamestate.h"   // GameState

// What the host answered the front engine: one record per question whose answer the game depends on, in the order
// the questions were asked. The front engine writes it when a twin follows (Engine::tape), the twin reads it.
struct V2HostTape {
    enum Kind : uint8_t { KeysLatch = 1, Key, KeyNow, Presses, KeysHeld, PadPresses, PadHeld };
    struct Rec { uint8_t kind; uint16_t arg; uint16_t value; };
    std::vector<Rec> q;
    size_t rd = 0;
    void put(Kind kind, uint16_t arg, uint16_t value) { q.push_back({(uint8_t)kind, arg, value}); }
    // The twin's next answer. The question must be the one the front engine asked there — its kind and its
    // argument: another one means the two have parted, and the run ends saying which (engine/host.cpp).
    uint16_t take(Kind kind, uint16_t arg, int frame);
    bool spent() const { return rd == q.size(); }
    void rewind() { q.clear(); rd = 0; }
};

// ---------------------------------------------------------------------------------------------------------------------
// The keyboard: the port's INT 9 (render.h) — a byte per key of the scancode table, the word of the action bits
// ---------------------------------------------------------------------------------------------------------------------
// The frame begins: the keys' bytes are latched for the frame (the replay's due events applied first), and a
// character the keyboard has pending goes into the state's [28C] (v2_mirror_int9_char).
void v2_host_keys_latch(GameState& g);
uint8_t v2_host_key(GameState& g, uint16_t spec_off);        // the latched byte of the key whose DS byte is at spec_off
uint8_t v2_host_key_now(GameState& g, uint16_t spec_off);    // that byte as it stands now, past the latch (the quit prompt's Y / N)
void v2_host_key_consumed(GameState& g, uint16_t spec_off);  // the game stored 0 into the key's byte: 0 until the next make code
// sub_12352's read in the game build, two answers in the read's order: the action bits pressed since the last read
// (the recorder counts the read and delivers what is due at it first), then the action bits held.
uint16_t v2_host_presses(GameState& g);
uint16_t v2_host_keys_held(GameState& g);
void v2_host_keys_clear(GameState& g);                       // sub_11080's clear of word_30BBE (10E5h) reaches the held bits as well
// The other players' keys and pads (v2_coop.h; player = 1, 2): the action bits the player pressed since the last
// read, and the bits he holds — asked in that order by the read of his words (v2_coop_read_inputs).
uint16_t v2_host_pad_presses(GameState& g, int player);
uint16_t v2_host_pad_held(GameState& g, int player);
// An iteration of a blocking loop (the viking switch, the pause, the prompts): the replay's events that are due
// at the loop's frame count are applied. site: the loop's mirror, for V2_DRAIN_LOG.
void v2_host_loop_keys(GameState& g, const char* site);

// ---------------------------------------------------------------------------------------------------------------------
// The display
// ---------------------------------------------------------------------------------------------------------------------
void v2_host_retrace_wait(GameState& g);                     // one turn of sub_10130's wait for the retrace: the display's pace
void v2_host_loop_wait(GameState& g);                        // one turn of a prompt's or the pause's loop: the same pace
void v2_host_delay(GameState& g, uint32_t ms);               // a loop that paces itself by the clock
void v2_host_dac(GameState& g);                              // the DAC changed inside a frame: the presenter's palette follows

// ---------------------------------------------------------------------------------------------------------------------
// The process
// ---------------------------------------------------------------------------------------------------------------------
void v2_host_service(GameState& g);                          // the F1 menu's requests and the options' changes, once a frame (v2_ui_service)
void v2_host_frame_limit(GameState& g);                      // the run's frame budget (--max-frames): the run ends here when it is spent
void v2_host_frame_hash(GameState& g);                       // the frame's end: the lockstep's proof — this client's DS hash goes to the host
