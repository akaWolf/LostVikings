// v2_orig.h — what the original's side (the m2c translation: src/vikings.exe*.cpp, src/_data.cpp, src/runtime/)
// defines for the mirror. Test mode only: the game build links no original, and of what is declared here it has
// one link-level stub (the first declaration below).
#pragma once
#include <cstdint>

// The game's DS in the m2c image: its linear address. The verification code that reads the original's DS is compiled
// into the game build as well — its paths are gated by the verify context and never taken there — so that build
// defines a stub that returns 0 (engine/vm_core.cpp).
extern "C" uint32_t v2_fntest_game_ds_linear(void);

#ifndef V2_ONLY
#include <setjmp.h>
#ifdef _WIN32
// (VI.4) POSIX signal-jump shim: the function tests never RUN on Windows (the fork isolator refuses first), but
// their sources must compile there. Plain setjmp is enough for the dead path; the alarm plumbing becomes a no-op.
typedef jmp_buf sigjmp_buf;
#define sigsetjmp(b, save) setjmp(b)
#define siglongjmp(b, v) longjmp(b, v)
#endif

// ---------------------------------------------------------------------------------------------------------------------
// The original's memory
// ---------------------------------------------------------------------------------------------------------------------
extern "C" uint8_t* v2_m2c_arena(void);     // the m2c DOS arena (seg002), valid before v2_set_m2c_base
extern "C" void* v2_fntest_m2c_base(void);  // the same base for the function tests' scratch segments
extern uint8_t& seg001;                     // the linked seg001 data blob (op44 text)
// DS and CS words of the original the port's diagnostics and bridges read (src/_data.cpp)
extern uint16_t& word_1bbf2;   // cs:word_1BBF2 (0d4f:0122): the PIT divisor snapshot seg002 keeps for the AIL timer
extern uint16_t& word_287e2;
extern uint16_t& word_28896;
extern uint16_t& word_28898;
extern uint16_t& word_2889a;
extern uint16_t& word_288ac;
extern uint16_t& word_2a66f;
extern uint16_t& word_2b044;
extern uint16_t& word_30bba;
extern uint16_t& word_30bbc;
extern uint16_t& word_30bbe;
extern uint16_t& word_3287c;

// ---------------------------------------------------------------------------------------------------------------------
// The function tests' oracle: isolated execution of one original function (SYNTHETIC_DIFF_ANALYSIS.md) — no game,
// no SDL, no threads required
// ---------------------------------------------------------------------------------------------------------------------
// The registry of the orig near-function entry points, id-indexed (mirrors the FtId enum of v2_fn_test.cpp), and
// the isolated call on a DS image. io_regs[8]: in/out ax, bx, cx, dx, si, di, bp + [7] = CF on exit.
extern "C" void* v2_fntest_orig_fnptr(int id);
extern "C" bool v2_fntest_orig_isolated(void* fn, uint8_t* ds_image, uint16_t* io_regs);
// The direct-call isolator of the palette pair (no CALL_, no stack canaries), and the oracle's DAC shadow reset to
// a known baseline before a case.
extern "C" void v2_fntest_orig_call_pal(int which, uint8_t* ds_image);
extern "C" void v2_fntest_reset_orig_dac(void);
// A 64K copy of the game's DS in the m2c image (its linear address: v2_fntest_game_ds_linear above).
extern "C" void v2_fntest_snap_game_ds(uint8_t* out64k);

// The segment registers of the isolated call: an ES override (0 = es = ds), the ES value after the call (unit
// sub_10e85), the fs for functions that rely on a caller-loaded fs; whether the function is a far procedure
// (entered with a segment on the stack, for its RETF); ZF after the call (sub_1CDEF answers by it).
extern "C" uint16_t v2_fntest_es_override;
extern "C" uint16_t v2_fntest_last_es;
extern "C" uint16_t v2_fntest_fs_override;
extern "C" int v2_fntest_orig_far;
extern "C" uint8_t v2_fntest_last_zf;
// How often the original has been run here, and how many of the runs gave a unit anything to compare: a byte of the DS, a
// register or an exported zone changed, or an end that is not a return.
extern "C" long v2_fntest_iso_runs, v2_fntest_iso_did;
// How the last isolated call ended, and where when it did not return: cs:eip then (the last instruction the translation
// has marked). The isolator prints a line ISO-EXIT for every call that did not return.
enum V2FnExit : uint8_t {
    FT_EXIT_RETURNED = 0,
    FT_EXIT_WATCHDOG = 1,      // the watchdog stopped it (v2_fntest_watchdog_ms)
    FT_EXIT_HOST_FAULT = 2,    // a fault of the host: SIGSEGV, SIGBUS, SIGABRT
    FT_EXIT_STOPPED = 3,       // the model stopped it: INT 21h/4Ch, a heap found corrupt, a far return without its call
    FT_EXIT_RAN_AWAY = 4,      // a dispatch to a place that is none of the code's
    FT_EXIT_ASIDE = 5,         // it came back, but not by its return: a near return to a word no call has pushed, or the
                               // stack out of balance behind it
    FT_EXIT_AT_CALL = 6,       // the harness stopped it where it was told to (v2_fntest_stop_call)
};
extern "C" uint8_t v2_fntest_exit_how;
extern "C" uint32_t v2_fntest_exit_at;
extern "C" const char* v2_fntest_exit_text(uint8_t how);
// The harness's end for a call that has none of its own — a loop of the original that only a key ends: the original is
// stopped before the CALL at this offset of segment 01A2h, the so many-th time it comes to it. 0: nowhere.
extern "C" uint16_t v2_fntest_stop_call;
extern "C" int v2_fntest_stop_turn;
// The keys a unit's case gives a procedure that reads the input in a loop: the bits newly pressed at every call of
// sub_12352, on both sides, one word a call — nothing is held and nothing is pressed behind the last word; a loop that
// goes on for two hundred calls more has run away (over: the mirror's loops are left by need_quit then, the original
// by its watchdog).
struct V2FnKeys { const uint16_t* bits = nullptr; int n = 0, at = 0; bool on = false, over = false; };
extern "C" V2FnKeys v2_fntest_keys;
inline uint16_t v2_fntest_next_keys() {
    V2FnKeys& k = v2_fntest_keys;
    if (k.at < k.n) return k.bits[k.at++];
    if (++k.at > k.n + 200) k.over = true;
    return 0;
}
// cs-global word_10980 (the decompressor's stored size) — save / compare hooks; the data-file switcher (a synthetic
// LZSS fixture in place of DATA.DAT for the oracle).
extern "C" uint16_t v2_fntest_get_word_10980(void);
extern "C" void v2_fntest_put_word_10980(uint16_t v);
extern "C" int v2_fntest_set_data_file(const char* path);

// The fork isolator's export windows: a unit whose oracle writes OUTSIDE the DS image declares those channels before
// its cases — the child copies each window back to the parent. The pre-call hook runs inside the case's process
// right before the isolated body (a helper thread the oracle needs DURING the call must start there); a call of the
// original from the hook is v2_fntest_orig_in_case — the isolated call's body, in that process.
extern "C" void v2_fntest_fork_export(void* ptr, uint32_t len);
extern "C" void v2_fntest_fork_export_clear(void);
extern "C" void (*v2_fntest_child_pre_hook)(void);
extern "C" bool v2_fntest_orig_in_case(void* fn, uint8_t* ds_image, uint16_t* io_regs);

// The oracle's draw target: a scratch draw info for a selftest that runs before the game's init, its drawBuffer
// (the pixel channel of the K3 render units: linear = vga_byte_addr * 4 + plane), the whole draw state as one
// fork-export window.
extern "C" void v2_fntest_ensure_drawinfo(void);
extern "C" uint8_t* v2_fntest_drawbuffer_ptr(void);
extern "C" uint8_t* v2_fntest_drawinfo_ptr(void);
extern "C" uint32_t v2_fntest_drawinfo_size(void);

// The hardware models of the oracle (src/runtime/asm.cpp): the game port's byte, the keyboard data port's byte, the
// PIT jitter, the critical-error handler's flag at cs:128A8 ("the screen is in text mode") and a critical error
// inside INT 21h that sets it, the DOS memory chain a selftest process (which skips m2c::init) needs.
extern "C" void v2_fntest_set_in201(int v);
extern "C" void v2_fntest_set_in60(int v);
extern "C" int v2_fntest_pit_jitter;
extern "C" void v2_fntest_set_128a8(int v);
extern "C" int v2_fntest_sim_int24;
extern "C" void v2_fntest_meminit(void);

// The runners' watchdog — the same jump buffer / alarm / handlers the oracle uses, so a mirror that diverges into an
// infinite loop becomes a diagnosable FAIL. Shadow-stack ret-mismatch counter: a bump counts as an escape (orig-UB
// input, not a comparable case). FT_SS_TRACE=1: the RETN / escape routing diagnostics.
extern "C" sigjmp_buf* v2_fntest_jb(void);
extern "C" void v2_fntest_alarm_ms(long ms);
extern "C" void v2_fntest_arm_signals(void);
extern "C" long v2_fntest_ret_mismatches(void);
extern "C" int v2_fntest_ss_trace;
#endif
