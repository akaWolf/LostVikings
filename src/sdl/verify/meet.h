// meet.h — the meetings of test mode's two programs: the original's translation (src/vikings.exe_seg000.cpp) and the
// engine run one game, each on a memory of its own and in a thread of its own, and pass the same places in the same
// order (engine/watch.h, V2Place).
#pragma once
#include "engine/watch.h"

// The original's side: it has come to the place and stands there until the engine, run up to the same place, has been
// compared with it. Passed by while there is no engine to meet — a unit's call, the original's start-up chain.
void v2_orig_at(V2Place at);
// The start the original's last flip has given to the CRT controller (sub_16775, 67CDh..67DAh; 0 — no flip yet).
uint32_t v2_orig_crtc_start(void);

// The engine's side (engine/loop.cpp). The meetings are open before its thread is started: the original stops at its
// next place. The thread joins them — it returns when the original stands somewhere. They are closed for good when the
// process is about to end: nobody waits any more, and the engine's thread is not seen again.
void v2_meet_open(void);
void v2_meet_join(void);
void v2_meet_close(void);

const char* v2_place_name(int place);            // "VM_PASS"; "-" for no place
uint16_t v2_place_offset(int place);             // the original's offset of it
int v2_place_next(void);                         // the place the two stand at or, while they run, the original has come to last; -1 before the first
