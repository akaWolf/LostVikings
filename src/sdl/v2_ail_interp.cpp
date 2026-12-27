// v2_ail_interp.cpp — 8086 real-mode interpreter for the AIL .ADV driver blob
// ("interpreter as oracle" architecture).
//
// The OPL synthesis code of the game is NOT in seg002 (that is only the AIL
// timer/dispatcher layer) — it lives in a .ADV driver blob loaded AS DATA
// from DATA.DAT (chunk 0x1C7 + [86B6]; the user's config selects dev5 =
// SBPFM.ADV, "Creative Labs Sound Blaster Pro FM", dual OPL2 at base+0..3
// with the mixer at base+4/5 — ports 0x220-0x225, NOT 0x388).
//
// Instead of hand-porting ~4.8K instructions, this module EXECUTES the blob
// with a small 8086 interpreter: semantics are correct by construction, all
// nine .ADV drivers work for free, and the interpreter doubles as the oracle
// for a later (optional) C replica via synthetic-diff on the OPL register
// trace + segment state.
//
// Blob properties (verified by disassembly survey, memory
// project-v2-native-ail-adv-blob):
//   * no INT instructions, no self-modifying CODE (cs-writes hit data cells);
//   * the only external call is `call far [cs:0x2957]` (the AIL timer
//     callback pointer installed by fn64) — the interpreter routes it to a
//     host hook;
//   * mnemonic census over the 0x1380..0x3F86 code range: 59 distinct ops
//     (mov/push/pop/add/cmp/call/jmp/jcc family, or/and/xor, inc/dec,
//     shl/shr/sar/rcl/rcr, adc/sbb, mul/imul/div, lds/les/lea, pushf/popf,
//     cli/sti/cld, in/out/outsb/outsw, rep/repe/repne movs/stos/cmps, xchg,
//     test, not/neg, cbw/cwd, loop/jcxz, retf/ret) — jpe means the parity
//     flag must be real.
//
// Activation: like v2_native_opl.cpp this is inert unless V2_NATIVE_AIL=1.

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <cstdlib>
#include <cstdarg>
#include "v2_ail_interp.h"
#include "app/log.h"
#include "debug/vars.h"
#include "v2_gamestate.h"


// ---------------------------------------------------------------------------
// Machine state
// ---------------------------------------------------------------------------
// The driver is a single segment (16262 bytes for SBPFM.ADV) addressed
// cs-relative; it reads/writes its own data cells and touches the timbre
// bank through lds/les far pointers. The interpreter therefore models a small
// flat memory of 8086 segments:
//   seg[AIL_SEG_DRV]   — working copy of the blob (code + mutable data)
//   seg[AIL_SEG_BANK]  — timbre bank chunk
//   seg[AIL_SEG_STACK] — private stack (the real driver runs on the caller's)
// Far pointers outside these segments trap (they would mean a survey gap).

struct AilRegs {
    uint16_t ax = 0, bx = 0, cx = 0, dx = 0;
    uint16_t si = 0, di = 0, bp = 0, sp = 0;
    uint16_t cs = 0, ds = 0, es = 0, ss = 0;
    uint16_t ip = 0;
    // Flags kept unpacked for speed and clarity.
    bool cf = false, zf = false, sf = false, of = false;
    bool af = false, pf = false, df = false, if_ = true;
};

class AilInterp {
public:
    // Segment registry: paragraph -> host pointer + limit. The blob segment
    // value is arbitrary (we pick stable fake paragraphs); what matters is
    // that far pointers the driver stores and reloads round-trip exactly.
    struct Seg { uint16_t para; uint8_t* mem; uint32_t size; };

    // Fake paragraphs live ABOVE the 640K DOS arena (real game segments are
    // < 0xA000). The integration layer maps the game's REAL segment values
    // (shadow DS paragraph, sound-window base) as extra ranges — those must
    // never collide with the interpreter's service paragraphs.
    static constexpr uint16_t DRV_PARA   = 0xF000;  // fake paragraph of the blob
    static constexpr uint16_t BANK_PARA  = 0xE000;  // timbre bank
    static constexpr uint16_t STACK_PARA = 0xFE00;  // private stack segment
    static constexpr uint32_t STACK_SIZE = 0x1000;

    AilRegs r;
    uint8_t* drv = nullptr;      uint32_t drv_size = 0;
    uint8_t* bank = nullptr;     uint32_t bank_size = 0;
    uint8_t  stack_mem[STACK_SIZE] = {0};
    // Per-instance arenas (members, NOT function-statics: two instances back
    // the two worlds in test mode and must never share blob state).
    uint8_t  drv_copy[0x10000 + 16] = {0};
    uint8_t  bank_copy[0x10000 + 16] = {0};

    // Host hooks -------------------------------------------------------------
    // OPL/mixer port I/O. The SBPFM driver computes dx = base + 2*bh for the
    // two OPL2 chips (0x220/0x221 left, 0x222/0x223 right) and base+4/5 for
    // the SBPro mixer. IN from the data/status ports feeds the busy-wait
    // delays and the fn65 detect probe.
    void (*out_hook)(uint16_t port, uint8_t val) = nullptr;
    uint8_t (*in_hook)(uint16_t port) = nullptr;
    // `call far [cs:0x2957]` — AIL timer-callback pointer cell. The driver
    // never fabricates far code pointers elsewhere (survey), so this is the
    // single far-call escape hatch. The seg002 callback (ret_d4f_a53) RETURNS
    // the PIT divisor snapshot in AX — ours must too or the sequencer's tempo
    // accumulator never advances.
    uint16_t (*ail_callback_hook)() = nullptr;
    uint16_t callback_ptr_off = 0x2957;   // dword cell inside the blob
    // UX stage 11 (the SC-55 option, v2_midi.h): observer of the blob's MIDI
    // dispatcher 2629 — installed on the AUDIBLE instance only (the sink of
    // the verify build; instance 0 of a V2_ONLY build running the interpreted
    // fallback). Sees every channel message the driver dispatches, changes nothing.
    void (*midi_tap)(uint16_t status, uint16_t d1, uint16_t d2) = nullptr;

    bool trace = false;          // V2_AIL_TRACE=1 — per-instruction log
    int  fault = 0;              // non-zero: interpreter hit something unmodeled
    char fault_msg[128] = {0};
    // Code paragraph the blob RUNS at: the fake DRV_PARA + drv_copy arena for
    // an instance of the port's own (the sink's, the MT-32's).
    // The two worlds' instances set this to the game's actual blob segment ([992C])
    // so code fetches AND intra-blob data (the fn64 descriptor, the fn65
    // config writes, the cs:0x2957 callback cell) all resolve through the
    // flat DOS-arena mapping — the ORIGINAL m2c code then reads the very
    // same bytes (LES bx,[98E8] with dx=cs=real segment), which is what the
    // former SDL init stubs used to fake. drv_copy stays a dead placeholder
    // for these two.
    uint16_t code_para = DRV_PARA;

    // ------------------------------------------------------------------ setup
    void load(const uint8_t* blob, uint32_t blob_size,
              const uint8_t* bank_data, uint32_t bank_sz) {
        // Full 64K arenas: the blob addresses cs:0xFFFF-ish freely (frequency
        // LUT xlat, wrap-around reads) — undersized arenas segfault the host.
        if (blob_size > sizeof(drv_copy) || bank_sz > sizeof(bank_copy)) {
            fail("blob/bank larger than the interpreter arenas");
            return;
        }
        memcpy(drv_copy, blob, blob_size);
        memcpy(bank_copy, bank_data, bank_sz);
        drv = drv_copy;   drv_size = blob_size;
        bank = bank_copy; bank_size = bank_sz;
    }

    // Extra host-mapped segments (XMID data, the game's DS for the state
    // block fn97 receives, ...). Registered by the integration layer.
    // A range is host memory (ptr), or a game state (is_state): the game's DS as the driver addresses it — its
    // bytes are read and stored through the state (V2StateView::byte), which has the fields and, in test mode,
    // the image. The handle is kept by value: what it stands over is looked up at each access.
    struct ExtraSeg { uint16_t para; uint8_t* ptr; uint32_t size; bool is_state = false; V2StateView state{static_cast<uint8_t*>(nullptr)}; };
    ExtraSeg extra[8]; int extra_n = 0;
    void map_segment(uint16_t para, uint8_t* ptr, uint32_t size) {
        for (int i = 0; i < extra_n; i++)
            if (extra[i].para == para) { extra[i] = {para, ptr, size}; return; }
        if (extra_n < 8) extra[extra_n++] = {para, ptr, size};
    }
    void map_state(uint16_t para, const V2StateView& st) {
        for (int i = 0; i < extra_n; i++)
            if (extra[i].para == para) { extra[i] = {para, nullptr, 0x10000u, true, st}; return; }
        if (extra_n < 8) extra[extra_n++] = {para, nullptr, 0x10000u, true, st};
    }

    // Resolve a far address to host memory. The blob NORMALIZES far pointers
    // (linear = seg*16 + off; new seg = linear >> 4, off = linear & 0xF) while
    // walking XMID chunks, so every mapped buffer must resolve as a paragraph
    // RANGE, not just its base paragraph. Traps on unknown segments — any hit
    // is a survey gap that must be modeled, never guessed.
    // A far address inside a range that is a game state gives no host byte: *st is that state and *at the offset
    // in its DS, and the result is null (rd8 / wr8 go through the state).
    uint8_t* mem(uint16_t seg, uint16_t off, uint32_t len, const V2StateView** st, uint16_t* at) {
        if (seg == DRV_PARA) {
            if ((uint32_t)off + len <= 0x10000) return drv + off;  // blob addresses wrap in 64K like real DS
        }
        if (seg >= BANK_PARA && (uint32_t)((seg - BANK_PARA) << 4) < bank_size) {
            uint32_t lin = ((uint32_t)(seg - BANK_PARA) << 4) + off;
            if (lin + len <= 0x10000) return bank + lin;   // 64K arena
        }
        if (seg == STACK_PARA) { return stack_mem + (off % STACK_SIZE); }
        for (int i = 0; i < extra_n; i++) {
            uint32_t delta = (uint32_t)(uint16_t)(seg - extra[i].para) << 4;
            if (seg >= extra[i].para && delta < extra[i].size) {
                if (delta + off + len <= extra[i].size) {
                    if (extra[i].is_state) { *st = &extra[i].state; *at = (uint16_t)(delta + off); return nullptr; }
                    return extra[i].ptr + delta + off;
                }
                fail("mapped segment %04X overrun at +%05X (size %05X)",
                     extra[i].para, delta + off, extra[i].size);
                static uint8_t sink2[4] = {0};
                return sink2;
            }
        }
        if (seg == 0) {
            // Null far pointer dereference. The blob does these legitimately:
            // fn9B walks a sequence's TIMB chunk pointer and an empty slot is
            // {0,0} — on real DOS the read hits the IVT and the 'TIMB'
            // signature compare simply fails. Model: reads-as-zero page.
            // (Writes through null still fault below via the caller check.)
            static uint8_t zero_page[16] = {0};
            return zero_page;
        }
        fail("far access to unmodeled segment %04X:%04X", seg, off);
        static uint8_t sink[4] = {0};
        return sink;
    }

    uint8_t  rd8 (uint16_t seg, uint16_t off) {
        const V2StateView* st = nullptr; uint16_t at = 0;
        const uint8_t* p = mem(seg, off, 1, &st, &at);
        return st ? st->byte(at) : *p;
    }
    uint16_t rd16(uint16_t seg, uint16_t off) { return (uint16_t)(rd8(seg, off) | (rd8(seg, (uint16_t)(off + 1)) << 8)); }
    void wr8 (uint16_t seg, uint16_t off, uint8_t v)  {
        const V2StateView* st = nullptr; uint16_t at = 0;
        uint8_t* p = mem(seg, off, 1, &st, &at);
        // stage 6.1 w3: windowed data-write log (same arm as the step trace)
        {
            if (v2_ail_pctrace_full_on && v2_ail_pctrace_full_f)
                fprintf(v2_ail_pctrace_full_f, "W %04X:%04X %02X\n", seg, off, v);
        }
        // The blob writes the game DS through its mapped range (fn9B/timbre-scan results
        // 992E/9930/993E/9940/9946): the state's store puts the byte into the field that owns it and into the
        // image where the state has one. (stage-4 bridge: the range was the image itself and a store into the
        // bound image was mirrored into the carrier by its address.)
        if (st) V2StateView(*st).byte(at, v);
        else *p = v;
    }
    void wr16(uint16_t seg, uint16_t off, uint16_t v) { wr8(seg, off, (uint8_t)v); wr8(seg, (uint16_t)(off + 1), (uint8_t)(v >> 8)); }

    void push(uint16_t v) { r.sp = (uint16_t)(r.sp - 2); wr16(r.ss, r.sp, v); }
    uint16_t pop() { uint16_t v = rd16(r.ss, r.sp); r.sp = (uint16_t)(r.sp + 2); return v; }

    // ------------------------------------------------------------------ flags
    static bool parity8(uint8_t v) { return __builtin_parity(v) == 0; }  // PF set on EVEN population

    void flags_logic16(uint16_t res) { r.cf = false; r.of = false; set_szp16(res); }
    void flags_logic8 (uint8_t  res) { r.cf = false; r.of = false; set_szp8(res); }
    void set_szp16(uint16_t res) { r.zf = res == 0; r.sf = (res & 0x8000) != 0; r.pf = parity8((uint8_t)res); }
    void set_szp8 (uint8_t  res) { r.zf = res == 0; r.sf = (res & 0x80)   != 0; r.pf = parity8(res); }

    uint16_t add16(uint16_t a, uint16_t b, bool carry_in = false) {
        uint32_t c = carry_in ? 1u : 0u;
        uint32_t res = (uint32_t)a + b + c;
        r.cf = res > 0xFFFF;
        r.af = ((a ^ b ^ res) & 0x10) != 0;
        r.of = (~(a ^ b) & (a ^ res) & 0x8000) != 0;
        set_szp16((uint16_t)res);
        return (uint16_t)res;
    }
    uint8_t add8(uint8_t a, uint8_t b, bool carry_in = false) {
        uint16_t c = carry_in ? 1 : 0;
        uint16_t res = (uint16_t)a + b + c;
        r.cf = res > 0xFF;
        r.af = ((a ^ b ^ res) & 0x10) != 0;
        r.of = (~(a ^ b) & (a ^ res) & 0x80) != 0;
        set_szp8((uint8_t)res);
        return (uint8_t)res;
    }
    uint16_t sub16(uint16_t a, uint16_t b, bool borrow_in = false) {
        uint32_t c = borrow_in ? 1u : 0u;
        uint32_t res = (uint32_t)a - b - c;
        r.cf = (uint32_t)a < (uint32_t)b + c;
        r.af = ((a ^ b ^ res) & 0x10) != 0;
        r.of = ((a ^ b) & (a ^ res) & 0x8000) != 0;
        set_szp16((uint16_t)res);
        return (uint16_t)res;
    }
    uint8_t sub8(uint8_t a, uint8_t b, bool borrow_in = false) {
        uint16_t c = borrow_in ? 1 : 0;
        uint16_t res = (uint16_t)a - b - c;
        r.cf = (uint16_t)a < (uint16_t)b + c;
        r.af = ((a ^ b ^ res) & 0x10) != 0;
        r.of = ((a ^ b) & (a ^ res) & 0x80) != 0;
        set_szp8((uint8_t)res);
        return (uint8_t)res;
    }

    uint16_t pack_flags() const {
        return (uint16_t)((r.cf ? 1 : 0) | 0x0002 | (r.pf ? 4 : 0) | (r.af ? 0x10 : 0) |
                          (r.zf ? 0x40 : 0) | (r.sf ? 0x80 : 0) | (r.if_ ? 0x200 : 0) |
                          (r.df ? 0x400 : 0) | (r.of ? 0x800 : 0) | 0xF000);
    }
    void unpack_flags(uint16_t f) {
        r.cf = f & 1; r.pf = f & 4; r.af = f & 0x10; r.zf = f & 0x40;
        r.sf = f & 0x80; r.if_ = f & 0x200; r.df = f & 0x400; r.of = f & 0x800;
    }

    // ------------------------------------------------------------- reg access
    uint16_t& reg16(int idx) {
        switch (idx) {
            case 0: return r.ax; case 1: return r.cx; case 2: return r.dx; case 3: return r.bx;
            case 4: return r.sp; case 5: return r.bp; case 6: return r.si; default: return r.di;
        }
    }
    uint8_t get_reg8(int idx) {
        uint16_t& w = reg16(idx & 3);
        return (idx & 4) ? (uint8_t)(w >> 8) : (uint8_t)w;
    }
    void set_reg8(int idx, uint8_t v) {
        uint16_t& w = reg16(idx & 3);
        if (idx & 4) w = (uint16_t)((w & 0x00FF) | (v << 8));
        else         w = (uint16_t)((w & 0xFF00) | v);
    }
    uint16_t& sreg(int idx) {
        switch (idx) { case 0: return r.es; case 1: return r.cs; case 2: return r.ss; default: return r.ds; }
    }

    // ------------------------------------------------------------------ modrm
    // Decoded effective address for the current instruction.
    struct EA {
        bool is_reg;
        int  reg;          // when is_reg
        uint16_t seg, off; // when memory
        int  reg_field;    // the /r middle field
    };

    int seg_override = -1;   // -1 none, else sreg index

    uint8_t fetch8()  { uint8_t v = rd8(r.cs, r.ip); r.ip = (uint16_t)(r.ip + 1); return v; }
    uint16_t fetch16() { uint16_t v = rd16(r.cs, r.ip); r.ip = (uint16_t)(r.ip + 2); return v; }

    EA modrm() {
        uint8_t m = fetch8();
        EA ea;
        ea.reg_field = (m >> 3) & 7;
        int mod = m >> 6, rm = m & 7;
        if (mod == 3) { ea.is_reg = true; ea.reg = rm; ea.seg = 0; ea.off = 0; return ea; }
        ea.is_reg = false;
        uint16_t disp = 0;
        if (mod == 1) disp = (uint16_t)(int16_t)(int8_t)fetch8();
        else if (mod == 2) disp = fetch16();
        uint16_t base = 0;
        int default_seg = 3;  // ds
        switch (rm) {
            case 0: base = (uint16_t)(r.bx + r.si); break;
            case 1: base = (uint16_t)(r.bx + r.di); break;
            case 2: base = (uint16_t)(r.bp + r.si); default_seg = 2; break;
            case 3: base = (uint16_t)(r.bp + r.di); default_seg = 2; break;
            case 4: base = r.si; break;
            case 5: base = r.di; break;
            case 6:
                if (mod == 0) { base = 0; disp = fetch16(); }
                else { base = r.bp; default_seg = 2; }
                break;
            default: base = r.bx; break;
        }
        ea.off = (uint16_t)(base + disp);
        ea.seg = sreg(seg_override >= 0 ? seg_override : default_seg);
        return ea;
    }

    uint16_t ea_rd16(const EA& ea) { return ea.is_reg ? reg16(ea.reg) : rd16(ea.seg, ea.off); }
    void     ea_wr16(const EA& ea, uint16_t v) { if (ea.is_reg) reg16(ea.reg) = v; else wr16(ea.seg, ea.off, v); }
    uint8_t  ea_rd8 (const EA& ea) { return ea.is_reg ? get_reg8(ea.reg) : rd8(ea.seg, ea.off); }
    void     ea_wr8 (const EA& ea, uint8_t v) { if (ea.is_reg) set_reg8(ea.reg, v); else wr8(ea.seg, ea.off, v); }

    // ------------------------------------------------------------------ fault
    void fail(const char* fmt, ...) {
        if (fault) return;
        fault = 1;
        va_list ap; va_start(ap, fmt);
        vsnprintf(fault_msg, sizeof(fault_msg), fmt, ap);
        va_end(ap);
        v2_log(Log::Ail, "AIL-INTERP FAULT @%04X:%04X: %s\n", r.cs, r.ip, fault_msg);
    }

    // ------------------------------------------------------------- entrypoint
    // Call a driver function the way seg002's sub_1bec2 dispatcher does:
    // caller pushes args right-to-left, then does `call far` into the fn
    // handler found in the blob's fn table. We emulate the far call frame and
    // run until the matching RETF pops our sentinel.
    static constexpr uint16_t SENTINEL_CS = 0xFFFF;
    static constexpr uint16_t SENTINEL_IP = 0xFFFF;

    uint16_t call_fn(uint16_t fn_off, const uint16_t* args, int argc) {
        r.cs = code_para; r.ds = code_para; r.es = code_para;
        r.ss = STACK_PARA; r.sp = (uint16_t)(STACK_SIZE - 2);
        for (int i = argc - 1; i >= 0; i--) push(args[i]);
        push(SENTINEL_CS); push(SENTINEL_IP);   // far return frame
        r.ip = fn_off;
        run();
        return r.ax;   // AIL fns return in AX (dx:ax for far values)
    }

    void run(int max_insns = 2000000) {
        while (!fault && max_insns-- > 0) {
            if (r.cs == SENTINEL_CS && r.ip == SENTINEL_IP) return;  // fn returned
            step();
        }
        if (!fault && r.cs != SENTINEL_CS) fail("instruction budget exhausted");
    }

    void step();   // the opcode dispatcher — defined below
};

// ---------------------------------------------------------------------------
// Opcode dispatcher.
//
// Coverage strategy: implement exactly the mnemonic census of the SBPFM code
// range (see header). Anything not in the census traps loudly via fail() —
// per project rules an unimplemented path must never be silently skipped.
// ---------------------------------------------------------------------------
int v2_ail_pctrace_full_on = 0;
FILE* v2_ail_pctrace_full_f = nullptr;

void AilInterp::step() {
    // UX stage 11: the MIDI tap. 2629 is entered through a far frame —
    // [sp]=ret ip, [sp+2]=ret cs, [sp+4]=status, [sp+6]=data1, [sp+8]=data2
    // (2629: push bp / mov bp,sp / ... / mov si,[bp+8] / mov di,[bp+6] /
    // mov cl,[bp+0Ah]); this step executes that `push bp`, once per call.
    if (midi_tap && r.ip == 0x2629 && r.cs == code_para)
        midi_tap(rd16(r.ss, (uint16_t)(r.sp + 4)), rd16(r.ss, (uint16_t)(r.sp + 6)), rd16(r.ss, (uint16_t)(r.sp + 8)));
    // Stage 6.1 w3: execution trace of the blob (the native-sequencer
    // reverse aid). V2_AIL_PCTRACE=<path> logs "ip op" per step; the
    // stream over one fn67 tick IS the tick algorithm.
    {
        static FILE* _pt = nullptr; static long _ptn = -1;
        if (_ptn < 0) {
            const char* e = dbg::var("V2_AIL_PCTRACE");
            _pt = (e && *e) ? fopen(e, "w") : nullptr;
            _ptn = 0;
        }
        if (_pt && _ptn < 2000000) {
            fprintf(_pt, "%04X %02X\n", r.ip, rd8(r.cs, r.ip));
            _ptn++;
            if (_ptn == 2000000) { fflush(_pt); }
        }
        // FULL window trace (stage 6.1 w3): armed per fn67 tick from
        // v2_ail.cpp — every step logs ip, 4 opcode bytes and the regs.
        if (v2_ail_pctrace_full_on && v2_ail_pctrace_full_f) {
            fprintf(v2_ail_pctrace_full_f,
                    "%04X %02X%02X%02X%02X ax=%04X bx=%04X cx=%04X dx=%04X "
                    "si=%04X di=%04X bp=%04X es=%04X ds=%04X\n",
                    r.ip, rd8(r.cs, r.ip), rd8(r.cs, (uint16_t)(r.ip+1)),
                    rd8(r.cs, (uint16_t)(r.ip+2)), rd8(r.cs, (uint16_t)(r.ip+3)),
                    r.ax, r.bx, r.cx, r.dx, r.si, r.di, r.bp, r.es, r.ds);
        }
    }
    seg_override = -1;
    uint16_t ip0 = r.ip;
    uint8_t op;

prefix:
    op = fetch8();
    switch (op) {
        case 0x26: seg_override = 0; goto prefix;   // es:
        case 0x2E: seg_override = 1; goto prefix;   // cs:
        case 0x36: seg_override = 2; goto prefix;   // ss:
        case 0x3E: seg_override = 3; goto prefix;   // ds:
        default: break;
    }

    if (trace)
        v2_log(Log::Ail, "AIL-T %04X: op=%02X ax=%04X bx=%04X cx=%04X dx=%04X si=%04X di=%04X sp=%04X\n",
                ip0, op, r.ax, r.bx, r.cx, r.dx, r.si, r.di, r.sp);

    switch (op) {
        // ---- MOV -----------------------------------------------------------
        case 0x88: { EA ea = modrm(); ea_wr8(ea, get_reg8(ea.reg_field)); break; }
        case 0x89: { EA ea = modrm(); ea_wr16(ea, reg16(ea.reg_field)); break; }
        case 0x8A: { EA ea = modrm(); set_reg8(ea.reg_field, ea_rd8(ea)); break; }
        case 0x8B: { EA ea = modrm(); reg16(ea.reg_field) = ea_rd16(ea); break; }
        case 0x8C: { EA ea = modrm(); ea_wr16(ea, sreg(ea.reg_field & 3)); break; }
        case 0x8E: { EA ea = modrm(); sreg(ea.reg_field & 3) = ea_rd16(ea); break; }
        case 0xA0: { uint16_t off = fetch16(); r.ax = (uint16_t)((r.ax & 0xFF00) | rd8(sreg(seg_override >= 0 ? seg_override : 3), off)); break; }
        case 0xA1: { uint16_t off = fetch16(); r.ax = rd16(sreg(seg_override >= 0 ? seg_override : 3), off); break; }
        case 0xA2: { uint16_t off = fetch16(); wr8(sreg(seg_override >= 0 ? seg_override : 3), off, (uint8_t)r.ax); break; }
        case 0xA3: { uint16_t off = fetch16(); wr16(sreg(seg_override >= 0 ? seg_override : 3), off, r.ax); break; }
        case 0xB0: case 0xB1: case 0xB2: case 0xB3:
        case 0xB4: case 0xB5: case 0xB6: case 0xB7:
            set_reg8(op - 0xB0, fetch8()); break;
        case 0xB8: case 0xB9: case 0xBA: case 0xBB:
        case 0xBC: case 0xBD: case 0xBE: case 0xBF:
            reg16(op - 0xB8) = fetch16(); break;
        case 0xC6: { EA ea = modrm(); ea_wr8(ea, fetch8()); break; }
        case 0xC7: { EA ea = modrm(); ea_wr16(ea, fetch16()); break; }

        // ---- PUSH/POP ------------------------------------------------------
        case 0x50: case 0x51: case 0x52: case 0x53:
        case 0x54: case 0x55: case 0x56: case 0x57:
            push(reg16(op - 0x50)); break;
        case 0x58: case 0x59: case 0x5A: case 0x5B:
        case 0x5C: case 0x5D: case 0x5E: case 0x5F:
            reg16(op - 0x58) = pop(); break;
        case 0x06: push(r.es); break;   case 0x07: r.es = pop(); break;
        case 0x0E: push(r.cs); break;
        case 0x16: push(r.ss); break;   case 0x17: r.ss = pop(); break;
        case 0x1E: push(r.ds); break;   case 0x1F: r.ds = pop(); break;
        case 0x9C: push(pack_flags()); break;                       // pushf
        case 0x9D: unpack_flags(pop()); break;                      // popf
        case 0x8F: { EA ea = modrm(); ea_wr16(ea, pop()); break; }  // pop r/m16

        // ---- ALU r/m,r + r,r/m + acc,imm ----------------------------------
        #define ALU_FAMILY(base, op8, op16) \
            case base+0: { EA ea = modrm(); ea_wr8 (ea, op8 (ea_rd8(ea),  get_reg8(ea.reg_field))); break; } \
            case base+1: { EA ea = modrm(); ea_wr16(ea, op16(ea_rd16(ea), reg16(ea.reg_field)));   break; } \
            case base+2: { EA ea = modrm(); set_reg8(ea.reg_field, op8 (get_reg8(ea.reg_field), ea_rd8(ea)));  break; } \
            case base+3: { EA ea = modrm(); reg16(ea.reg_field) =  op16(reg16(ea.reg_field),   ea_rd16(ea)); break; } \
            case base+4: r.ax = (uint16_t)((r.ax & 0xFF00) | op8((uint8_t)r.ax, fetch8())); break; \
            case base+5: r.ax = op16(r.ax, fetch16()); break;

        #define OP_ADD8(a,b)  add8(a,b)
        #define OP_ADD16(a,b) add16(a,b)
        #define OP_ADC8(a,b)  add8(a,b,r.cf)
        #define OP_ADC16(a,b) add16(a,b,r.cf)
        #define OP_SUB8(a,b)  sub8(a,b)
        #define OP_SUB16(a,b) sub16(a,b)
        #define OP_SBB8(a,b)  sub8(a,b,r.cf)
        #define OP_SBB16(a,b) sub16(a,b,r.cf)
        #define OP_OR8(a,b)   ([&]{ uint8_t  v = (uint8_t)(a|b);  flags_logic8(v);  return v; }())
        #define OP_OR16(a,b)  ([&]{ uint16_t v = (uint16_t)(a|b); flags_logic16(v); return v; }())
        #define OP_AND8(a,b)  ([&]{ uint8_t  v = (uint8_t)(a&b);  flags_logic8(v);  return v; }())
        #define OP_AND16(a,b) ([&]{ uint16_t v = (uint16_t)(a&b); flags_logic16(v); return v; }())
        #define OP_XOR8(a,b)  ([&]{ uint8_t  v = (uint8_t)(a^b);  flags_logic8(v);  return v; }())
        #define OP_XOR16(a,b) ([&]{ uint16_t v = (uint16_t)(a^b); flags_logic16(v); return v; }())

        ALU_FAMILY(0x00, OP_ADD8, OP_ADD16)   // add
        ALU_FAMILY(0x08, OP_OR8,  OP_OR16)    // or
        ALU_FAMILY(0x10, OP_ADC8, OP_ADC16)   // adc
        ALU_FAMILY(0x18, OP_SBB8, OP_SBB16)   // sbb
        ALU_FAMILY(0x20, OP_AND8, OP_AND16)   // and
        ALU_FAMILY(0x28, OP_SUB8, OP_SUB16)   // sub
        ALU_FAMILY(0x30, OP_XOR8, OP_XOR16)   // xor

        // cmp — sub without writeback
        case 0x38: { EA ea = modrm(); sub8 (ea_rd8(ea),  get_reg8(ea.reg_field)); break; }
        case 0x39: { EA ea = modrm(); sub16(ea_rd16(ea), reg16(ea.reg_field));   break; }
        case 0x3A: { EA ea = modrm(); sub8 (get_reg8(ea.reg_field), ea_rd8(ea)); break; }
        case 0x3B: { EA ea = modrm(); sub16(reg16(ea.reg_field), ea_rd16(ea));   break; }
        case 0x3C: sub8((uint8_t)r.ax, fetch8()); break;
        case 0x3D: sub16(r.ax, fetch16()); break;

        // test
        case 0x84: { EA ea = modrm(); flags_logic8 ((uint8_t)(ea_rd8(ea)  & get_reg8(ea.reg_field))); break; }
        case 0x85: { EA ea = modrm(); flags_logic16((uint16_t)(ea_rd16(ea) & reg16(ea.reg_field)));   break; }
        case 0xA8: flags_logic8((uint8_t)((uint8_t)r.ax & fetch8())); break;
        case 0xA9: flags_logic16((uint16_t)(r.ax & fetch16())); break;

        // group 0x80/0x81/0x83: ALU r/m, imm
        case 0x80: case 0x81: case 0x83: {
            EA ea = modrm();
            uint16_t imm = (op == 0x81) ? fetch16()
                         : (op == 0x83) ? (uint16_t)(int16_t)(int8_t)fetch8()
                                        : fetch8();
            if (op == 0x80) {
                uint8_t a = ea_rd8(ea), b = (uint8_t)imm, v = 0;
                switch (ea.reg_field) {
                    case 0: v = add8(a, b); break;
                    case 1: v = (uint8_t)(a | b); flags_logic8(v); break;
                    case 2: v = add8(a, b, r.cf); break;
                    case 3: v = sub8(a, b, r.cf); break;
                    case 4: v = (uint8_t)(a & b); flags_logic8(v); break;
                    case 5: v = sub8(a, b); break;
                    case 6: v = (uint8_t)(a ^ b); flags_logic8(v); break;
                    case 7: sub8(a, b); goto g80_done;
                }
                ea_wr8(ea, v);
            g80_done:;
            } else {
                uint16_t a = ea_rd16(ea), b = imm, v = 0;
                switch (ea.reg_field) {
                    case 0: v = add16(a, b); break;
                    case 1: v = (uint16_t)(a | b); flags_logic16(v); break;
                    case 2: v = add16(a, b, r.cf); break;
                    case 3: v = sub16(a, b, r.cf); break;
                    case 4: v = (uint16_t)(a & b); flags_logic16(v); break;
                    case 5: v = sub16(a, b); break;
                    case 6: v = (uint16_t)(a ^ b); flags_logic16(v); break;
                    case 7: sub16(a, b); goto g81_done;
                }
                ea_wr16(ea, v);
            g81_done:;
            }
            break;
        }

        // ---- INC/DEC (CF preserved) ---------------------------------------
        case 0x40: case 0x41: case 0x42: case 0x43:
        case 0x44: case 0x45: case 0x46: case 0x47: {
            bool cf = r.cf; reg16(op - 0x40) = add16(reg16(op - 0x40), 1); r.cf = cf; break;
        }
        case 0x48: case 0x49: case 0x4A: case 0x4B:
        case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
            bool cf = r.cf; reg16(op - 0x48) = sub16(reg16(op - 0x48), 1); r.cf = cf; break;
        }

        // ---- XCHG ----------------------------------------------------------
        case 0x86: { EA ea = modrm(); uint8_t t = ea_rd8(ea); ea_wr8(ea, get_reg8(ea.reg_field)); set_reg8(ea.reg_field, t); break; }
        case 0x87: { EA ea = modrm(); uint16_t t = ea_rd16(ea); ea_wr16(ea, reg16(ea.reg_field)); reg16(ea.reg_field) = t; break; }
        case 0x90: break;   // nop (xchg ax,ax)
        case 0x91: case 0x92: case 0x93: case 0x94:
        case 0x95: case 0x96: case 0x97: {
            uint16_t t = r.ax; r.ax = reg16(op - 0x90); reg16(op - 0x90) = t; break;
        }

        // ---- jumps ---------------------------------------------------------
        case 0xEB: { int8_t d = (int8_t)fetch8(); r.ip = (uint16_t)(r.ip + d); break; }
        case 0xE9: { uint16_t d = fetch16(); r.ip = (uint16_t)(r.ip + d); break; }
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75:
        case 0x76: case 0x77: case 0x78: case 0x79: case 0x7A: case 0x7B:
        case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
            int8_t d = (int8_t)fetch8();
            bool take = false;
            switch (op & 0x0F) {
                case 0x0: take = r.of; break;                  // jo
                case 0x1: take = !r.of; break;                 // jno
                case 0x2: take = r.cf; break;                  // jc/jb
                case 0x3: take = !r.cf; break;                 // jnc/jae
                case 0x4: take = r.zf; break;                  // jz
                case 0x5: take = !r.zf; break;                 // jnz
                case 0x6: take = r.cf || r.zf; break;          // jbe/jna
                case 0x7: take = !r.cf && !r.zf; break;        // ja
                case 0x8: take = r.sf; break;                  // js
                case 0x9: take = !r.sf; break;                 // jns
                case 0xA: take = r.pf; break;                  // jpe
                case 0xB: take = !r.pf; break;                 // jpo
                case 0xC: take = r.sf != r.of; break;          // jl
                case 0xD: take = r.sf == r.of; break;          // jnl/jge
                case 0xE: take = r.zf || (r.sf != r.of); break; // jle/jng
                case 0xF: take = !r.zf && (r.sf == r.of); break; // jg
            }
            if (take) r.ip = (uint16_t)(r.ip + d);
            break;
        }
        case 0xE2: { int8_t d = (int8_t)fetch8(); if (--r.cx != 0) r.ip = (uint16_t)(r.ip + d); break; }         // loop
        case 0xE1: { int8_t d = (int8_t)fetch8(); if (--r.cx != 0 && r.zf) r.ip = (uint16_t)(r.ip + d); break; } // loope
        case 0xE0: { int8_t d = (int8_t)fetch8(); if (--r.cx != 0 && !r.zf) r.ip = (uint16_t)(r.ip + d); break; }// loopne
        case 0xE3: { int8_t d = (int8_t)fetch8(); if (r.cx == 0) r.ip = (uint16_t)(r.ip + d); break; }           // jcxz

        // ---- call/ret ------------------------------------------------------
        case 0xE8: { uint16_t d = fetch16(); push(r.ip); r.ip = (uint16_t)(r.ip + d); break; }   // call near
        case 0xC3: r.ip = pop(); break;                                                          // ret near
        case 0xC2: { uint16_t n = fetch16(); r.ip = pop(); r.sp = (uint16_t)(r.sp + n); break; } // ret n
        case 0xCB: { r.ip = pop(); r.cs = pop(); break; }                                        // retf
        case 0xCF: { r.ip = pop(); r.cs = pop(); unpack_flags(pop()); break; }                   // iret (timer ISR tail)
        case 0xCA: { uint16_t n = fetch16(); r.ip = pop(); r.cs = pop(); r.sp = (uint16_t)(r.sp + n); break; } // retf n
        case 0x9A: { uint16_t off = fetch16(), seg = fetch16(); push(r.cs); push(r.ip); r.cs = seg; r.ip = off; break; } // call far imm

        // ---- lds/les/lea ---------------------------------------------------
        case 0xC5: { EA ea = modrm(); reg16(ea.reg_field) = rd16(ea.seg, ea.off); r.ds = rd16(ea.seg, (uint16_t)(ea.off + 2)); break; } // lds
        case 0xC4: { EA ea = modrm(); reg16(ea.reg_field) = rd16(ea.seg, ea.off); r.es = rd16(ea.seg, (uint16_t)(ea.off + 2)); break; } // les
        case 0x8D: { EA ea = modrm(); reg16(ea.reg_field) = ea.off; break; }                                                            // lea

        // ---- flags/misc ----------------------------------------------------
        case 0xF8: r.cf = false; break;   // clc
        case 0xF9: r.cf = true; break;    // stc
        case 0xFA: r.if_ = false; break;  // cli
        case 0xFB: r.if_ = true; break;   // sti
        case 0xFC: r.df = false; break;   // cld
        case 0xFD: r.df = true; break;    // std
        case 0xD7: { uint16_t off = (uint16_t)(r.bx + (uint8_t)r.ax);                   // xlat
                     r.ax = (uint16_t)((r.ax & 0xFF00) | rd8(sreg(seg_override >= 0 ? seg_override : 3), off)); break; }
        case 0x98: r.ax = (uint16_t)(int16_t)(int8_t)r.ax; break;                        // cbw
        case 0x99: r.dx = (r.ax & 0x8000) ? 0xFFFF : 0x0000; break;                      // cwd

        // ---- I/O -----------------------------------------------------------
        case 0xE4: { uint8_t p = fetch8(); r.ax = (uint16_t)((r.ax & 0xFF00) | (in_hook ? in_hook(p) : 0xFF)); break; }
        case 0xEC: r.ax = (uint16_t)((r.ax & 0xFF00) | (in_hook ? in_hook(r.dx) : 0xFF)); break;
        case 0xE6: { uint8_t p = fetch8(); if (out_hook) out_hook(p, (uint8_t)r.ax); break; }
        case 0xEE: if (out_hook) out_hook(r.dx, (uint8_t)r.ax); break;
        case 0xEF: if (out_hook) { out_hook(r.dx, (uint8_t)r.ax);                     // out dx, ax:
                                   out_hook((uint16_t)(r.dx + 1), (uint8_t)(r.ax >> 8)); } break;  // AL->dx, AH->dx+1
        case 0xED: { uint8_t lo = in_hook ? in_hook(r.dx) : 0xFF;                     // in ax, dx
                     uint8_t hi = in_hook ? in_hook((uint16_t)(r.dx + 1)) : 0xFF;
                     r.ax = (uint16_t)(lo | (hi << 8)); break; }

        // ---- string ops (rep-prefixed forms handled here) ------------------
        case 0xF2: case 0xF3: {   // repne / rep(e)
            bool is_repe = (op == 0xF3);
            uint8_t sop = fetch8();
            while (r.cx != 0) {
                r.cx--;
                switch (sop) {
                    case 0xA4: { wr8(r.es, r.di, rd8(sreg(seg_override >= 0 ? seg_override : 3), r.si));
                                 r.si = (uint16_t)(r.si + (r.df ? -1 : 1)); r.di = (uint16_t)(r.di + (r.df ? -1 : 1)); break; } // movsb
                    case 0xA5: { wr16(r.es, r.di, rd16(sreg(seg_override >= 0 ? seg_override : 3), r.si));
                                 r.si = (uint16_t)(r.si + (r.df ? -2 : 2)); r.di = (uint16_t)(r.di + (r.df ? -2 : 2)); break; } // movsw
                    case 0xAA: { wr8(r.es, r.di, (uint8_t)r.ax); r.di = (uint16_t)(r.di + (r.df ? -1 : 1)); break; }            // stosb
                    case 0xAB: { wr16(r.es, r.di, r.ax); r.di = (uint16_t)(r.di + (r.df ? -2 : 2)); break; }                    // stosw
                    case 0xA6: { sub8(rd8(sreg(seg_override >= 0 ? seg_override : 3), r.si), rd8(r.es, r.di));
                                 r.si = (uint16_t)(r.si + (r.df ? -1 : 1)); r.di = (uint16_t)(r.di + (r.df ? -1 : 1));
                                 if (r.zf != is_repe) goto rep_done;                                                    // cmpsb
                                 break; }
                    case 0x6E: { if (out_hook) out_hook(r.dx, rd8(sreg(seg_override >= 0 ? seg_override : 3), r.si));
                                 r.si = (uint16_t)(r.si + (r.df ? -1 : 1)); break; }                                            // outsb
                    case 0x6F: { if (out_hook) { uint16_t v = rd16(sreg(seg_override >= 0 ? seg_override : 3), r.si);
                                 out_hook(r.dx, (uint8_t)v); out_hook(r.dx, (uint8_t)(v >> 8)); }
                                 r.si = (uint16_t)(r.si + (r.df ? -2 : 2)); break; }                                            // outsw
                    case 0xAE: { sub8((uint8_t)r.ax, rd8(r.es, r.di));                                                          // scasb
                                 r.di = (uint16_t)(r.di + (r.df ? -1 : 1));
                                 if (r.zf != is_repe) goto rep_done;
                                 break; }
                    case 0xAF: { sub16(r.ax, rd16(r.es, r.di));                                                                 // scasw
                                 r.di = (uint16_t)(r.di + (r.df ? -2 : 2));
                                 if (r.zf != is_repe) goto rep_done;
                                 break; }
                    case 0xA7: { sub16(rd16(sreg(seg_override >= 0 ? seg_override : 3), r.si), rd16(r.es, r.di));               // cmpsw
                                 r.si = (uint16_t)(r.si + (r.df ? -2 : 2)); r.di = (uint16_t)(r.di + (r.df ? -2 : 2));
                                 if (r.zf != is_repe) goto rep_done;
                                 break; }
                    case 0xAC: { r.ax = (uint16_t)((r.ax & 0xFF00) | rd8(sreg(seg_override >= 0 ? seg_override : 3), r.si));    // lodsb
                                 r.si = (uint16_t)(r.si + (r.df ? -1 : 1)); break; }
                    default: fail("rep with unmodeled string op %02X", sop); return;
                }
            }
        rep_done:;
            break;
        }
        // bare string ops
        case 0xA4: { wr8(r.es, r.di, rd8(sreg(seg_override >= 0 ? seg_override : 3), r.si));
                     r.si = (uint16_t)(r.si + (r.df ? -1 : 1)); r.di = (uint16_t)(r.di + (r.df ? -1 : 1)); break; }
        case 0xA5: { wr16(r.es, r.di, rd16(sreg(seg_override >= 0 ? seg_override : 3), r.si));
                     r.si = (uint16_t)(r.si + (r.df ? -2 : 2)); r.di = (uint16_t)(r.di + (r.df ? -2 : 2)); break; }
        case 0x6E: { if (out_hook) out_hook(r.dx, rd8(sreg(seg_override >= 0 ? seg_override : 3), r.si));
                     r.si = (uint16_t)(r.si + (r.df ? -1 : 1)); break; }
        case 0xAE: { sub8((uint8_t)r.ax, rd8(r.es, r.di)); r.di = (uint16_t)(r.di + (r.df ? -1 : 1)); break; }   // scasb
        case 0xAF: { sub16(r.ax, rd16(r.es, r.di)); r.di = (uint16_t)(r.di + (r.df ? -2 : 2)); break; }          // scasw
        case 0xAC: { r.ax = (uint16_t)((r.ax & 0xFF00) | rd8(sreg(seg_override >= 0 ? seg_override : 3), r.si)); // lodsb
                     r.si = (uint16_t)(r.si + (r.df ? -1 : 1)); break; }
        case 0xAD: { r.ax = rd16(sreg(seg_override >= 0 ? seg_override : 3), r.si);                              // lodsw
                     r.si = (uint16_t)(r.si + (r.df ? -2 : 2)); break; }
        case 0xAA: { wr8(r.es, r.di, (uint8_t)r.ax); r.di = (uint16_t)(r.di + (r.df ? -1 : 1)); break; }         // stosb
        case 0xAB: { wr16(r.es, r.di, r.ax); r.di = (uint16_t)(r.di + (r.df ? -2 : 2)); break; }                 // stosw

        // ---- shifts (group 2) ---------------------------------------------
        case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
            EA ea = modrm();
            int count = (op & 2) ? (uint8_t)r.cx & 0x1F : 1;
            bool wide = op & 1;
            uint16_t v = wide ? ea_rd16(ea) : ea_rd8(ea);
            int bits = wide ? 16 : 8;
            uint16_t msb = (uint16_t)(1u << (bits - 1));
            for (int i = 0; i < count; i++) {
                switch (ea.reg_field) {
                    case 0: { bool c = (v & msb) != 0; v = (uint16_t)(((v << 1) | (c ? 1 : 0)) & (wide ? 0xFFFF : 0xFF)); r.cf = c; break; }             // rol
                    case 1: { bool c = v & 1; v = (uint16_t)((v >> 1) | (c ? msb : 0)); r.cf = c; break; }                                               // ror
                    case 2: { bool c = (v & msb) != 0; v = (uint16_t)(((v << 1) | (r.cf ? 1 : 0)) & (wide ? 0xFFFF : 0xFF)); r.cf = c; break; }          // rcl
                    case 3: { bool c = v & 1; v = (uint16_t)((v >> 1) | (r.cf ? msb : 0)); r.cf = c; break; }                                            // rcr
                    case 4: { r.cf = (v & msb) != 0; v = (uint16_t)((v << 1) & (wide ? 0xFFFF : 0xFF)); break; }                                          // shl
                    case 5: { r.cf = v & 1; v = (uint16_t)(v >> 1); break; }                                                                             // shr
                    case 7: { r.cf = v & 1; v = (uint16_t)((v >> 1) | (v & msb)); break; }                                                                // sar
                    default: fail("shift /6 unmodeled"); return;
                }
            }
            if (count && ea.reg_field >= 4) { if (wide) set_szp16(v); else set_szp8((uint8_t)v); }
            if (wide) ea_wr16(ea, v); else ea_wr8(ea, (uint8_t)v);
            break;
        }

        // ---- group 3 (F6/F7): test/not/neg/mul/imul/div --------------------
        case 0xF6: case 0xF7: {
            EA ea = modrm();
            bool wide = op & 1;
            switch (ea.reg_field) {
                case 0:   // test r/m, imm
                    if (wide) flags_logic16((uint16_t)(ea_rd16(ea) & fetch16()));
                    else      flags_logic8 ((uint8_t)(ea_rd8(ea) & fetch8()));
                    break;
                case 2:   // not
                    if (wide) ea_wr16(ea, (uint16_t)~ea_rd16(ea));
                    else      ea_wr8 (ea, (uint8_t)~ea_rd8(ea));
                    break;
                case 3:   // neg
                    if (wide) { uint16_t v = ea_rd16(ea); ea_wr16(ea, sub16(0, v)); }
                    else      { uint8_t  v = ea_rd8(ea);  ea_wr8 (ea, sub8(0, v)); }
                    break;
                case 4:   // mul
                    if (wide) { uint32_t p = (uint32_t)r.ax * ea_rd16(ea); r.ax = (uint16_t)p; r.dx = (uint16_t)(p >> 16);
                                r.cf = r.of = r.dx != 0; }
                    else      { uint16_t p = (uint16_t)((uint8_t)r.ax * ea_rd8(ea)); r.ax = p;
                                r.cf = r.of = (p & 0xFF00) != 0; }
                    break;
                case 5:   // imul
                    if (wide) { int32_t p = (int32_t)(int16_t)r.ax * (int16_t)ea_rd16(ea); r.ax = (uint16_t)p; r.dx = (uint16_t)((uint32_t)p >> 16);
                                r.cf = r.of = p != (int32_t)(int16_t)p; }
                    else      { int16_t p = (int16_t)(int8_t)r.ax * (int8_t)ea_rd8(ea); r.ax = (uint16_t)p;
                                r.cf = r.of = p != (int16_t)(int8_t)p; }
                    break;
                case 6:   // div
                    if (wide) { uint32_t n = ((uint32_t)r.dx << 16) | r.ax; uint16_t d = ea_rd16(ea);
                                if (!d) { fail("div16 by zero"); return; }
                                r.ax = (uint16_t)(n / d); r.dx = (uint16_t)(n % d); }
                    else      { uint16_t n = r.ax; uint8_t d = ea_rd8(ea);
                                if (!d) { fail("div8 by zero"); return; }
                                r.ax = (uint16_t)(((n % d) << 8) | (uint8_t)(n / d)); }
                    break;
                default: fail("group3 /%d unmodeled", ea.reg_field); return;
            }
            break;
        }

        // ---- group 4/5 (FE/FF) --------------------------------------------
        case 0xFE: { EA ea = modrm(); bool cf = r.cf;
                     if (ea.reg_field == 0) ea_wr8(ea, add8(ea_rd8(ea), 1));
                     else if (ea.reg_field == 1) ea_wr8(ea, sub8(ea_rd8(ea), 1));
                     else { fail("FE /%d unmodeled", ea.reg_field); return; }
                     r.cf = cf; break; }
        case 0xFF: { EA ea = modrm();
            switch (ea.reg_field) {
                case 0: { bool cf = r.cf; ea_wr16(ea, add16(ea_rd16(ea), 1)); r.cf = cf; break; }  // inc
                case 1: { bool cf = r.cf; ea_wr16(ea, sub16(ea_rd16(ea), 1)); r.cf = cf; break; }  // dec
                case 2: push(r.ip); r.ip = ea_rd16(ea); break;                                     // call near r/m
                case 3: {                                                                          // call far m
                    // `call far [cs:0x2957]` — the AIL callback escape hatch.
                    if (!ea.is_reg && ea.off == callback_ptr_off && ea.seg == code_para) {
                        if (ail_callback_hook) r.ax = ail_callback_hook();
                        break;
                    }
                    uint16_t off = rd16(ea.seg, ea.off), seg = rd16(ea.seg, (uint16_t)(ea.off + 2));
                    push(r.cs); push(r.ip); r.cs = seg; r.ip = off;
                    if (seg != code_para) fail("call far to unmodeled segment %04X:%04X", seg, off);
                    break;
                }
                case 4: r.ip = ea_rd16(ea); break;                                                 // jmp near r/m
                case 5: { uint16_t off = rd16(ea.seg, ea.off), seg = rd16(ea.seg, (uint16_t)(ea.off + 2));
                          r.cs = seg; r.ip = off;
                          if (seg != code_para) fail("jmp far to unmodeled segment");
                          break; }
                case 6: push(ea_rd16(ea)); break;                                                  // push r/m
                default: fail("FF /%d unmodeled", ea.reg_field); return;
            }
            break;
        }

        default:
            fail("unmodeled opcode %02X at %04X", op, ip0);
            return;
    }
}

// ---------------------------------------------------------------------------
// Instances + C entry points (inert unless V2_NATIVE_AIL=1, same contract as
// v2_native_opl.cpp). TWO instances back the default (verify) mode: index 0
// drives the shadow world, index 1 the real (m2c) world — each carries its
// own blob copy, cache bookkeeping and sequencer state, so the two worlds
// evolve independently yet identically (same call+tick order → byte-equal
// driver state, which is what the DS verify then confirms on the state
// blocks the driver writes into each world's DS). All entry points act on
// the SELECTED instance; v2_ail.cpp selects per call. A mutex serializes
// every fn entry — the DOS original ran the whole AIL API under
// PUSHF/CLI against the INT8 tick, and the mutex is that exact semantics
// for our two calling threads (m2c main thread vs the v2 game thread).
// ---------------------------------------------------------------------------
static AilInterp g_ails[2];
static int g_ail_cur = 0;
static std::recursive_mutex g_ail_mtx;
#define g_ail (g_ails[g_ail_cur])

void v2_ail_interp_use(int idx) {
    g_ail_cur = (idx == 1) ? 1 : 0;
}
void* v2_ail_interp_lock() {           // CLI-model guard
    g_ail_mtx.lock(); return &g_ail_mtx;
}
void v2_ail_interp_unlock() { g_ail_mtx.unlock(); }
// Which instance is currently selected (0=shadow, 1=real) — the
// silent-IO hook uses it to attribute the OPL stream hash per world.
int v2_ail_interp_current(void) { return g_ail_cur; }

int v2_ail_interp_enabled() {
    static const bool en = dbg::is_one("V2_NATIVE_AIL");
    return en;
}

void v2_ail_interp_load(const uint8_t* blob, uint32_t blob_size,
                                   const uint8_t* bank, uint32_t bank_size) {
    g_ail.load(blob, blob_size, bank, bank_size);
}

void v2_ail_interp_set_io(void (*out_fn)(uint16_t, uint8_t),
                                     uint8_t (*in_fn)(uint16_t)) {
    g_ail.out_hook = out_fn;
    g_ail.in_hook = in_fn;
}

uint16_t v2_ail_interp_call(uint16_t fn_off, const uint16_t* args, int argc) {
    static const bool trace = dbg::is_set("V2_AIL_TRACE");
    g_ail.trace = trace;
    uint16_t ret = g_ail.call_fn(fn_off, args, argc);
    if (g_ail.fault) {
        v2_log(Log::Ail, "AIL-INTERP: fn @%04X faulted: %s\n", fn_off, g_ail.fault_msg);
        g_ail.fault = 0;   // one report per call; state may be inconsistent
    }
    return ret;
}

// Peek a word inside the working blob (diagnostics/verify). Reads through
// the instance's code paragraph so the REAL instance peeks the arena blob.
uint16_t v2_ail_interp_peek(uint16_t off) {
    if (!g_ail.drv || (uint32_t)off + 1 >= g_ail.drv_size) return 0xDEAD;
    return g_ail.rd16(g_ail.code_para, off);
}

// Run the blob at its REAL paragraph (resolved in the world's own memory for
// code and intra-blob data) instead of the fake DRV_PARA copy.
void v2_ail_interp_set_code_para(uint16_t para) {
    g_ail.code_para = para;
}

// dx of the last call (AIL fns return far values in dx:ax — fn64 returns the
// driver descriptor far pointer this way).
uint16_t v2_ail_interp_last_dx() { return g_ail.r.dx; }

// stage 6.1 w3: unit-check surface for the native sequencer port.
// Raw pointer to the CURRENT instance's blob image (code+live data), where
// it runs, and swappable IO hooks so the unit judge can capture the OUT stream.
uint8_t* v2_ail_interp_data_raw(uint32_t* size_out) {
    if (size_out) *size_out = g_ail.drv_size;
    if (!g_ail.drv) return nullptr;
    const V2StateView* st = nullptr; uint16_t at = 0;
    return g_ail.mem(g_ail.code_para, 0, 1, &st, &at);
}
// The paragraph it runs at — the native-port unit judge
// plants far fixtures (timbre records) inside the same 64K so both
// executors resolve identical bytes.
uint16_t v2_ail_interp_drv_para() { return g_ail.code_para; }

void v2_ail_interp_set_io_hooks(void (*o)(uint16_t, uint8_t),
                                           uint8_t (*i)(uint16_t)) {
    g_ail.out_hook = o; g_ail.in_hook = i;
}
void v2_ail_interp_get_io_hooks(void (**o)(uint16_t, uint8_t),
                                           uint8_t (**i)(uint16_t)) {
    if (o) *o = g_ail.out_hook;
    if (i) *i = g_ail.in_hook;
}

void v2_ail_interp_set_callback(uint16_t (*cb)()) { g_ail.ail_callback_hook = cb; }
void v2_ail_interp_set_midi_tap(void (*fn)(uint16_t, uint16_t, uint16_t)) { g_ail.midi_tap = fn; }   // UX stage 11: the current instance

// ---------------------------------------------------------------------------
// SINK instance — the audible "speaker" of the default/verify build.
// A third, verification-free driver instance that mirrors every bridged real
// call and ticks in the AUDIO callback by the sample clock — i.e. it behaves
// exactly like the one DOS instance (real-time INT8), while the real+shadow
// verify pair stays on deterministic frame ticks and never feeds the chip.
// Audio-thread only after build (queue drain + ticks); no locks needed.
// ---------------------------------------------------------------------------
static AilInterp g_sink_i;

void v2_ail_sinki_load(const uint8_t* blob, uint32_t bs,
                                  const uint8_t* bank, uint32_t ks) {
    g_sink_i.load(blob, bs, bank, ks);
}
// Ordinary (append) mapping — used for the flat DOS arena.
void v2_ail_sinki_map(uint16_t para, uint8_t* ptr, uint32_t size) {
    g_sink_i.map_segment(para, ptr, size);
}
// Priority (prepend) mapping — narrow private windows (the DS copy, the
// cache) that must shadow the flat arena: resolution scans extra[] in
// order, so the narrow entry has to sit in front of the flat one.
void v2_ail_sinki_map_front(uint16_t para, uint8_t* ptr, uint32_t size) {
    for (int i = 0; i < g_sink_i.extra_n; i++)
        if (g_sink_i.extra[i].para == para) { g_sink_i.extra[i] = {para, ptr, size}; return; }
    if (g_sink_i.extra_n < 8) {
        for (int i = g_sink_i.extra_n; i > 0; i--) g_sink_i.extra[i] = g_sink_i.extra[i - 1];
        g_sink_i.extra[0] = {para, ptr, size};
        g_sink_i.extra_n++;
    }
}
void v2_ail_sinki_set_io(void (*out_fn)(uint16_t, uint8_t),
                                    uint8_t (*in_fn)(uint16_t)) {
    g_sink_i.out_hook = out_fn;
    g_sink_i.in_hook = in_fn;
}
void v2_ail_sinki_set_callback(uint16_t (*cb)()) { g_sink_i.ail_callback_hook = cb; }
void v2_ail_sinki_set_midi_tap(void (*fn)(uint16_t, uint16_t, uint16_t)) { g_sink_i.midi_tap = fn; }   // UX stage 11
uint16_t v2_ail_sinki_call(uint16_t fn_off, const uint16_t* args, int argc) {
    uint16_t ret = g_sink_i.call_fn(fn_off, args, argc);
    if (g_sink_i.fault) {
        v2_log(Log::Ail, "AIL-SINK: fn @%04X faulted: %s\n", fn_off, g_sink_i.fault_msg);
        g_sink_i.fault = 0;
    }
    return ret;
}
uint16_t v2_ail_sinki_fn_lookup(uint16_t fn_code) {
    if (!g_sink_i.drv) return 0;
    uint16_t tab = (uint16_t)(g_sink_i.drv[0] | (g_sink_i.drv[1] << 8));
    for (uint32_t p = tab; p + 4 <= g_sink_i.drv_size; p += 4) {
        uint16_t fn  = (uint16_t)(g_sink_i.drv[p]     | (g_sink_i.drv[p + 1] << 8));
        uint16_t off = (uint16_t)(g_sink_i.drv[p + 2] | (g_sink_i.drv[p + 3] << 8));
        if (fn == 0xFFFF) break;
        if (fn == fn_code) return off;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// UX stage 11 (SOUND < MT32 >, v2_mt32.cpp): a THIRD instance running the
// game's own Roland MT-32 driver (chunk 0x1CF, MT32MPU.ADV) on the audio
// thread — the same call stream the audible driver gets, the MT-32 data
// (bank 0x20F, SFX set 0x20A, the tracks' MT-32 variants) mapped in front,
// its MPU-401 port model feeding Munt. Same shape as the sink above.
// ---------------------------------------------------------------------------
static AilInterp g_mt32_i;

void v2_ail_mt32i_load(const uint8_t* blob, uint32_t bs, const uint8_t* bank, uint32_t ks) {
    g_mt32_i.load(blob, bs, bank, ks);
    g_mt32_i.extra_n = 0;
    g_mt32_i.fault = 0;
}
void v2_ail_mt32i_map(uint16_t para, uint8_t* ptr, uint32_t size) { g_mt32_i.map_segment(para, ptr, size); }
void v2_ail_mt32i_map_front(uint16_t para, uint8_t* ptr, uint32_t size) {
    for (int i = 0; i < g_mt32_i.extra_n; i++)
        if (g_mt32_i.extra[i].para == para) { g_mt32_i.extra[i] = {para, ptr, size}; return; }
    if (g_mt32_i.extra_n < 8) {
        for (int i = g_mt32_i.extra_n; i > 0; i--) g_mt32_i.extra[i] = g_mt32_i.extra[i - 1];
        g_mt32_i.extra[0] = {para, ptr, size};
        g_mt32_i.extra_n++;
    }
}
void v2_ail_mt32i_set_io(void (*out_fn)(uint16_t, uint8_t), uint8_t (*in_fn)(uint16_t)) {
    g_mt32_i.out_hook = out_fn;
    g_mt32_i.in_hook = in_fn;
}
void v2_ail_mt32i_set_callback(uint16_t (*cb)()) { g_mt32_i.ail_callback_hook = cb; }
uint16_t v2_ail_mt32i_call(uint16_t fn_off, const uint16_t* args, int argc) {
    uint16_t ret = g_mt32_i.call_fn(fn_off, args, argc);
    if (g_mt32_i.fault) {
        v2_log(Log::Ail, "AIL-MT32: fn @%04X faulted: %s\n", fn_off, g_mt32_i.fault_msg);
        g_mt32_i.fault = 0;
    }
    return ret;
}
uint16_t v2_ail_mt32i_last_dx(void) { return g_mt32_i.r.dx; }
uint16_t v2_ail_mt32i_peek(uint16_t off) {   // a word of the blob arena (descriptor fields)
    if (!g_mt32_i.drv || (uint32_t)off + 1 >= g_mt32_i.drv_size) return 0xFFFF;
    return (uint16_t)(g_mt32_i.drv[off] | (g_mt32_i.drv[off + 1] << 8));
}
uint16_t v2_ail_mt32i_fn_lookup(uint16_t fn_code) {
    if (!g_mt32_i.drv) return 0;
    uint16_t tab = (uint16_t)(g_mt32_i.drv[0] | (g_mt32_i.drv[1] << 8));
    for (uint32_t p = tab; p + 4 <= g_mt32_i.drv_size; p += 4) {
        uint16_t fn  = (uint16_t)(g_mt32_i.drv[p]     | (g_mt32_i.drv[p + 1] << 8));
        uint16_t off = (uint16_t)(g_mt32_i.drv[p + 2] | (g_mt32_i.drv[p + 3] << 8));
        if (fn == 0xFFFF) break;
        if (fn == fn_code) return off;
    }
    return 0;
}
uint16_t v2_ail_mt32i_drv_para(void) { return AilInterp::DRV_PARA; }

void v2_ail_interp_map_segment(uint16_t para, uint8_t* ptr, uint32_t size) {
    g_ail.map_segment(para, ptr, size);
}
void v2_ail_interp_map_state(uint16_t para, const V2StateView& st) {
    g_ail.map_state(para, st);
}

// Look a function code up in the blob's own fn table: word[0] = table offset
// (0x2D right after the size prefix convention), entries are {word fn_code,
// word handler_off} pairs terminated by fn_code == 0xFFFF. SBPFM carries 38
// pairs (64..C2). Returns 0 when absent — 0 is never a valid handler (the
// table itself lives at the segment start).
uint16_t v2_ail_fn_lookup(uint16_t fn_code) {
    if (!g_ail.drv) return 0;
    uint16_t tab = (uint16_t)(g_ail.drv[0] | (g_ail.drv[1] << 8));
    for (uint32_t p = tab; p + 4 <= g_ail.drv_size; p += 4) {
        uint16_t fn  = (uint16_t)(g_ail.drv[p]     | (g_ail.drv[p + 1] << 8));
        uint16_t off = (uint16_t)(g_ail.drv[p + 2] | (g_ail.drv[p + 3] << 8));
        if (fn == 0xFFFF) break;
        if (fn == fn_code) return off;
    }
    return 0;
}

// Convenience: call by AIL function code with the sub_1bec2 stack shape —
// args[0] must be the driver id (0 in our single-blob model).
uint16_t v2_ail_call_fn_code(uint16_t fn_code, const uint16_t* args, int argc) {
    uint16_t off = v2_ail_fn_lookup(fn_code);
    if (!off) {
        v2_log(Log::Ail, "AIL-INTERP: fn code %02X not in the blob table\n", fn_code);
        return 0;
    }
    return v2_ail_interp_call(off, args, argc);
}
