// v2_fn_test.h — what v2_fn_test.cpp gives the other modules: the function tests' report and the flag the engine
// reads while a unit runs. Test mode only (the game build has link-level stubs of the flag and of the fatal exit's
// two words in engine/vm_core.cpp).
#pragma once
#include <cstdint>

// The isolator's soft-exit flag: 1 = a VM FATAL of the mirror becomes a soft abort of the case; 2 = one fired;
// 3 = a model-gap skip (a path the oracle escapes, e.g. a DOS exit) — the runner counts those separately.
extern int v2_fntest_vm_soft;
// What the mirror's fatal exit (v2_fatal_10dba) was raised with when it came back to a runner (the flag is 3): the
// message's offset in the DS and the code — ax and bx of the original's sub_10DBA.
extern uint16_t v2_fntest_fatal_msg, v2_fntest_fatal_code;
// The FN-TEST summary (FNTEST env). Registered with atexit; the exit paths that end in _exit() call it themselves.
void v2_fntest_report(void);

// FN-TEST mode A (FN_TEST_ANALYSIS.md) — the hooks of the original's functions in seg000: the entry captures the DS
// and the registers (ds_base = raddr(ds, 0)); each RETN hands over the golden DS and runs the mirror on a copy.
void v2_fntest_pre(int id, const uint8_t* ds_base, uint16_t ax, uint16_t bx, uint16_t cx, uint16_t dx, uint16_t si, uint16_t di, uint16_t bp);
void v2_fntest_post(int id, const uint8_t* ds_base);
// FNSELFTEST=<units>: run the synthetic-diff units before the game's init; -1 = the variable is not set.
int v2_fntest_selftest_env(void);
// Shared with the original's side: the isolated-call marker; the count of escapes (an input that hits an orig-UB
// path bails out of the group, the hang watchdog bumps it too — "not a comparable case"); the watchdog's enable
// (1 in the selftest process only) and the milliseconds it gives one isolated call (2000 unless a unit sets more
// for its cases).
extern "C" int v2_fntest_isolated_active;
extern long v2_fntest_start_escapes;
extern int v2_fntest_watchdog_enable;
extern long v2_fntest_watchdog_ms;
