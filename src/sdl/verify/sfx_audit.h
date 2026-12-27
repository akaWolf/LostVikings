// sfx_audit.h — what sfx_audit.cpp gives the other files: every effect the original starts against every one the engine
// starts, and the exit reports of a test-mode run.
#pragma once
#include <cstdint>

// An effect starts (source 0 — the original, from inside sub_177BB behind its mute gate; 1 — the engine, from inside its
// replica): the sequence number and the object ds:42h names.
void v2_audit_log_sfx(uint8_t source, uint16_t seq, uint16_t obj);
// The two have met: what they have started since the last place must be the same effects, for the same objects, in the
// same order. A difference ends a headless run.
void v2_audit_compare();

// The exit reports of a test-mode run — the effects, the opcode coverage, the judge's counts.
void v2_exit_reports();
// They are not written by this process: it only prints what it was asked for — --help, a listing, the complaint about its
// command line — and has run nothing.
void v2_exit_reports_off();
