// sfx_audit.h — what sfx_audit.cpp gives the other files: the SFX audit of test mode: every effect start of the
// original against the mirror's.
#pragma once
#include <cstdint>

// The SFX audit: an event into the audit ring (source 0 = the original, 1 = the mirror) and the final dump at exit.
void v2_audit_log_sfx(uint8_t source, uint16_t seq, uint16_t obj);
void v2_audit_dump_final();
// The exit reports of a test-mode run (the PSNAP summary with the judge's counts, the opcode coverage, the audit's
// dump) are not written by this process: it only prints what it was asked for — --help, a listing, the complaint
// about its command line — and has run nothing.
void v2_exit_reports_off();

// ---------------------------------------------------------------------------------------------------------------------
// Between the engine's files
// ---------------------------------------------------------------------------------------------------------------------
void v2_audit_check_frame_end();
void v2_audit_periodic();
