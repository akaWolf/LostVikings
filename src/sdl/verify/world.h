// world.h — the two worlds of test mode compared whole: the original's memory and the engine's, while both programs
// stand at a place (verify/meet.h).
#pragma once
#include "engine/watch.h"

// Everything the original's program can see of its own state against the engine's: the data segment, every block DOS
// gave it, the colours of the DAC, how often each counted procedure was called. A difference ends a headless run, with
// the place and the first differing words; the windowed test build prints it and goes on.
void v2_verify_world(V2Place at);

// The far walk against the original's memory around the ends of its blocks (engine/memory.h v2_far_get), at a frame's top.
void v2_verify_far_seams();
