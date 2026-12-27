// coverage.cpp — the opcode coverage report and the count of what the interpreter loops still execute. Every build
// counts: the report is the VM's own (which opcodes a run executed), not a compare with the original.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include "debug/coverage.h"
#include "engine/vm_gen.h"   // V2VM + everything the generated executors (src/sdl/gen/exec_01cN.cpp) share with this file

namespace {
// Probe: count every op/cmd the INTERPRETER loops still execute when the
// gencode dispatch is on. Expectation on canon/monkey runs: 0/0 — the loop is
// then provably dead in battle builds. First 8 entry points are printed
// immediately (which pc/bx escaped the static model); totals go via atexit.
uint64_t v2_interp_fb_ops = 0, v2_interp_fb_anim = 0;
void v2_interp_fb_report() {
    fprintf(stderr, "V2-INTERP-FALLBACK: world_ops=%llu anim_cmds=%llu\n",
            (unsigned long long)v2_interp_fb_ops,
            (unsigned long long)v2_interp_fb_anim);
}
}  // namespace
void v2_interp_fallback_note(int which, uint16_t where) {
    static bool armed = false;
    if (!armed) { armed = true; atexit(v2_interp_fb_report); }
    uint64_t& c = which ? v2_interp_fb_anim : v2_interp_fb_ops;
    if (c < 8)
        fprintf(stderr, "V2-INTERP-FALLBACK[%s#%llu]: at 0x%04X\n",
                which ? "anim" : "world", (unsigned long long)c, where);
    c++;
}

// ============================================================================
// Opcode execution coverage (B5).
// Per-opcode counters bumped at every dispatch. Dumped at atexit:
//   - Top 20 most-executed opcodes (hotspots — confirm tested paths).
//   - All never-executed opcodes (coverage gaps — untested branches).
// Separate buckets: main VM (collision VM dispatcher, opcodes 0x00..0xD7) and
// anim cmds (handler-table dispatched, 0x00..0x1A).
// ============================================================================
uint64_t v2_op_main_count[256] = {0};   // main VM opcodes (via v2_vm_optable)
uint64_t v2_op_anim_count[32]  = {0};   // anim cmds (cmd <= 0x1A)

void v2_dump_opcode_coverage() {
    fprintf(stderr, "\n========== OPCODE COVERAGE REPORT ==========\n");
    {
        fprintf(stderr, "off_30C98 getter channels: 0:%llu 1:%llu 2:%llu 3:%llu 4:%llu "
                "| overlap 5:%llu 6:%llu 7:%llu\n",
                (unsigned long long)v2_ch30c98_count[0], (unsigned long long)v2_ch30c98_count[1],
                (unsigned long long)v2_ch30c98_count[2], (unsigned long long)v2_ch30c98_count[3],
                (unsigned long long)v2_ch30c98_count[4], (unsigned long long)v2_ch30c98_count[5],
                (unsigned long long)v2_ch30c98_count[6], (unsigned long long)v2_ch30c98_count[7]);
    }
    // Main VM
    {
        int never = 0, executed = 0;
        for (int i = 0; i < 0xD8; i++) {
            if (v2_op_main_count[i] == 0) never++; else executed++;
        }
        fprintf(stderr, "Main VM opcodes (0x00..0xD7): %d executed, %d never (of 216 total)\n",
                executed, never);
        // Top 20 by count
        struct Entry { uint64_t c; int op; };
        Entry sorted[256];
        for (int i = 0; i < 256; i++) { sorted[i].c = v2_op_main_count[i]; sorted[i].op = i; }
        std::sort(sorted, sorted + 256, [](const Entry& a, const Entry& b){ return a.c > b.c; });
        fprintf(stderr, "  Top 20 most-executed:\n");
        for (int i = 0; i < 20 && sorted[i].c > 0; i++) {
            fprintf(stderr, "    op_%02X: %llu\n", sorted[i].op, (unsigned long long)sorted[i].c);
        }
        // Never-executed list
        fprintf(stderr, "  Never executed (coverage gaps): ");
        int shown = 0;
        for (int i = 0; i < 0xD8; i++) {
            if (v2_op_main_count[i] != 0) continue;
            if (shown++ < 40) fprintf(stderr, "%02X ", i);
        }
        if (shown == 0) fprintf(stderr, "(all covered)");
        else if (shown > 40) fprintf(stderr, "... +%d more", shown - 40);
        fprintf(stderr, "\n");
    }
    // Anim cmds
    {
        int never = 0, executed = 0;
        for (int i = 0; i <= 0x1A; i++) {
            if (v2_op_anim_count[i] == 0) never++; else executed++;
        }
        fprintf(stderr, "Anim cmds (0x00..0x1A): %d executed, %d never (of 27 total)\n",
                executed, never);
        for (int i = 0; i <= 0x1A; i++) {
            if (v2_op_anim_count[i] > 0)
                fprintf(stderr, "    anim_%02X: %llu\n", i, (unsigned long long)v2_op_anim_count[i]);
        }
        fprintf(stderr, "  Never executed: ");
        bool any = false;
        for (int i = 0; i <= 0x1A; i++) {
            if (v2_op_anim_count[i] == 0) { fprintf(stderr, "%02X ", i); any = true; }
        }
        if (!any) fprintf(stderr, "(all covered)");
        fprintf(stderr, "\n");
    }
    fprintf(stderr, "============================================\n");
}
uint64_t v2_ch30c98_count[8] = {0};   // B5-style reachability: getter channels
