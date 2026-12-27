// v2_gamestate.cpp — Phase D step 1: byte-exact serializer for V2GameState.
//
// Coverage model: every X-macro field marks its DS bytes in a 64K coverage
// map at startup; overlaps abort (a list bug, not a runtime condition).
// serialize writes covered bytes ONLY from fields and uncovered bytes from
// the raw backing — so a green roundtrip proves both the field encodings and
// that no byte has two owners.

#include "v2_gamestate.h"
#include "app/leave.h"
#include "v2_coop.h"        // UX stage 8 step 2: the co-op line of the golden dump
#if __has_include(<sys/syscall.h>)
#include <sys/syscall.h>   // SYS_gettid for the evac diff lines (glibc and musl have it; mingw has no <sys/syscall.h>; Emscripten has the header without SYS_gettid)
#endif
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unistd.h>   // _exit — a barrier-parked peer thread deadlocks exit()
#include "app/log.h"
#include "app/state_image.h"
#include "v2_ail_interp.h"   // the sound driver's lock: its ticks write the DS and the carrier from the audio thread
#include "engine/engine.h"
#include "engine/memory.h"
#include "debug/vars.h"
#include "engine/words.h"

// Forward declaration (defined below, with v2_gs_evac_check): the frame checks of the evacuated members so far.
extern long v2_gs_evac_check_calls;

static uint8_t g_cov[0x10000];      // 0 = raw, 1 = field-owned
static bool    g_cov_built = false;

static void cov_mark(uint32_t off, uint32_t len, const char* name) {
    if (off + len > 0x10000) {
        fprintf(stderr, "V2-GS: field %s [%04X..%04X) exceeds DS\n", name, off, off + len);
        abort();
    }
    for (uint32_t i = 0; i < len; i++) {
        if (g_cov[off + i]) {
            fprintf(stderr, "V2-GS: field %s overlaps at DS %04X\n", name, off + i);
            abort();
        }
        g_cov[off + i] = 1;
    }
}

static void cov_build(void) {
    if (g_cov_built) return;
    memset(g_cov, 0, sizeof(g_cov));
#define V2_GS_C1(name, off)      cov_mark((off), 2, #name);
#define V2_GS_CN(name, off, n)   cov_mark((off), 2u * (n), #name);
#define V2_GS_CR(name, off, n, rec, fld) V2_GS_CN(name, off, n)
    V2_GS_FIELDS_W(V2_GS_C1, V2_GS_CN, V2_GS_CR)
#undef V2_GS_C1
#undef V2_GS_CN
#undef V2_GS_CR
#define V2_GS_CB1(name, off)     cov_mark((off), 1, #name);
#define V2_GS_CBN(name, off, n)  cov_mark((off), (n), #name);
#define V2_GS_CBR(name, off, n, rec, fld) V2_GS_CBN(name, off, n)
    V2_GS_FIELDS_B(V2_GS_CB1, V2_GS_CBN)
    V2_GS_FIELDS_GAPFILL(V2_GS_CB1, V2_GS_CBN)
#undef V2_GS_CB1
#undef V2_GS_CBN
#undef V2_GS_CBR
    g_cov_built = true;
    uint32_t covered = 0;
    for (uint32_t i = 0; i < 0x10000; i++) covered += g_cov[i];
    v2_log(Log::State, "V2-GS: coverage %u/65536 bytes typed (%.1f%%)\n",
            covered, covered * 100.0 / 65536.0);
}

static inline uint16_t rd_w(const uint8_t* ds, uint32_t off) {
    return (uint16_t)(ds[off] | (ds[(uint16_t)(off + 1)] << 8));
}
static inline void wr_w(uint8_t* ds, uint32_t off, uint16_t v) {
    ds[off] = (uint8_t)v;
    ds[(uint16_t)(off + 1)] = (uint8_t)(v >> 8);
}

void v2_gs_deserialize(V2GameState* gs, const uint8_t* ds) {
    cov_build();
#define V2_GS_D1(name, off)      gs->name = rd_w(ds, (off));
#define V2_GS_DN(name, off, n)   for (uint32_t i = 0; i < (n); i++) gs->name[i] = rd_w(ds, (off) + 2u * i);
#define V2_GS_DR(name, off, n, rec, fld) V2_GS_DN(name, off, n)
    V2_GS_FIELDS_W(V2_GS_D1, V2_GS_DN, V2_GS_DR)
#undef V2_GS_D1
#undef V2_GS_DN
#undef V2_GS_DR
#define V2_GS_DB1(name, off)     gs->name = ds[(off)];
#define V2_GS_DBN(name, off, n)  memcpy(gs->name, ds + (off), (n));
#define V2_GS_DBR(name, off, n, rec, fld) V2_GS_DBN(name, off, n)
    V2_GS_FIELDS_B(V2_GS_DB1, V2_GS_DBN)
    V2_GS_FIELDS_GAPFILL(V2_GS_DB1, V2_GS_DBN)
#undef V2_GS_DB1
#undef V2_GS_DBN
#undef V2_GS_DBR
    memcpy(gs->raw, ds, 0x10000);   // backing; covered bytes unused on serialize
}

void v2_gs_serialize(const V2GameState* gs, uint8_t* ds_out) {
    cov_build();
    // raw pass first: uncovered bytes verbatim; covered bytes are then
    // OVERWRITTEN from fields, so the backing never leaks into typed space.
    memcpy(ds_out, gs->raw, 0x10000);
#define V2_GS_S1(name, off)      wr_w(ds_out, (off), gs->name);
#define V2_GS_SN(name, off, n)   for (uint32_t i = 0; i < (n); i++) wr_w(ds_out, (off) + 2u * i, gs->name[i]);
#define V2_GS_SR(name, off, n, rec, fld) V2_GS_SN(name, off, n)
    V2_GS_FIELDS_W(V2_GS_S1, V2_GS_SN, V2_GS_SR)
#undef V2_GS_S1
#undef V2_GS_SN
#undef V2_GS_SR
#define V2_GS_SB1(name, off)     ds_out[(off)] = gs->name;
#define V2_GS_SBN(name, off, n)  memcpy(ds_out + (off), gs->name, (n));
#define V2_GS_SBR(name, off, n, rec, fld) V2_GS_SBN(name, off, n)
    V2_GS_FIELDS_B(V2_GS_SB1, V2_GS_SBN)
    V2_GS_FIELDS_GAPFILL(V2_GS_SB1, V2_GS_SBN)
#undef V2_GS_SB1
#undef V2_GS_SBN
#undef V2_GS_SBR
}

// Named-field text dump — the phase-D state inspector. Every field the
// serializer knows prints by name; big byte zones print as hex rows. Gated
// by V2_GS_DUMP_TEXT=<path> at the same frame_begin hook as the roundtrip.
void v2_gs_dump_text(const uint8_t* ds, const char* path) {
    static V2GameState gs;
    v2_gs_deserialize(&gs, ds);
    FILE* f = fopen(path, "w");
    if (!f) return;
#define V2_GS_P1(name, off)  fprintf(f, "%-22s @%04X = %04X\n", #name, (unsigned)(off), gs.name);
#define V2_GS_PN(name, off, n) { \
    fprintf(f, "%-22s @%04X [%u]:", #name, (unsigned)(off), (unsigned)(n)); \
    for (uint32_t i = 0; i < (n); i++) fprintf(f, " %04X", gs.name[i]); \
    fprintf(f, "\n"); }
#define V2_GS_PR(name, off, n, rec, fld) V2_GS_PN(name, off, n)
    V2_GS_FIELDS_W(V2_GS_P1, V2_GS_PN, V2_GS_PR)
#undef V2_GS_P1
#undef V2_GS_PN
#undef V2_GS_PR
#define V2_GS_PB1(name, off) fprintf(f, "%-22s @%04X = %02X\n", #name, (unsigned)(off), gs.name);
#define V2_GS_PBN(name, off, n) { \
    fprintf(f, "%-22s @%04X [%u]:", #name, (unsigned)(off), (unsigned)(n)); \
    for (uint32_t i = 0, _n = (n); i < _n; i++) { \
        if ((i & 31) == 0) fprintf(f, "\n  %04X:", (unsigned)((off) + i)); \
        fprintf(f, " %02X", gs.name[i]); } \
    fprintf(f, "\n"); }
#define V2_GS_PBR(name, off, n, rec, fld) V2_GS_PBN(name, off, n)
    V2_GS_FIELDS_B(V2_GS_PB1, V2_GS_PBN)
    V2_GS_FIELDS_GAPFILL(V2_GS_PB1, V2_GS_PBN)
#undef V2_GS_PB1
#undef V2_GS_PBN
#undef V2_GS_PBR
    fclose(f);
}

// Self-check hardening: the raw-backing serialize pass masks a field whose
// serializer writes the wrong bytes only if it writes the SAME wrong bytes
// the backing already held — impossible for a wrong offset (coverage would
// have flagged the overlap) and for a dropped write (backing holds the live
// value, so identity still proves the byte stream). The one hole would be a
// field DEserialized from the wrong offset; kill it by scrambling covered
// backing bytes before serialize in the check below.
int v2_gs_roundtrip_check(const uint8_t* ds, const char* tag) {
    static V2GameState gs;          // 192K+: keep off the stack
    static uint8_t out[0x10000];
    v2_gs_deserialize(&gs, ds);
    for (uint32_t i = 0; i < 0x10000; i++)
        if (g_cov[i]) gs.raw[i] ^= 0xA5;    // covered backing must be dead
    v2_gs_serialize(&gs, out);
    int diffs = 0;
    for (uint32_t i = 0; i < 0x10000; i++) {
        if (out[i] != ds[i]) {
            if (diffs < 16)
                fprintf(stderr, "V2-GS-DIFF[%s]: DS %04X ds=%02X roundtrip=%02X (%s)\n",
                        tag ? tag : "?", i, ds[i], out[i],
                        g_cov[i] ? "typed" : "raw");
            diffs++;
        }
    }
    if (diffs)
        fprintf(stderr, "V2-GS-ROUNDTRIP[%s]: %d byte diffs\n", tag ? tag : "?", diffs);
    return diffs;
}

// ============================================================================
// Golden end-state channel — common to ALL builds (headless verify, V2_ONLY,
// windowed). Historically lived in headless_main.cpp (hence the name, kept
// so every existing call site and doc stays valid); moved here so V2_ONLY
// gencode/soak binaries emit the same catalog snapshots at clean exits.
// Idempotent: first call wins (a quit dump is not overwritten by a later
// max-frames dump).
// ============================================================================
// The game's state as 64 KB of bytes for the game thread's own takers — a hash, a dump: g_game.segment(held)
// with the sound driver's lock held while the fields are gathered, for the driver's timer ticks store their
// words into them from the audio thread. (An image is read in place, as it was.)
const uint8_t* v2_game_segment(uint8_t* held) {
    struct DriverLock { DriverLock() { v2_ail_interp_lock(); } ~DriverLock() { v2_ail_interp_unlock(); } } driver_lock;
    return g_game.segment(held);
}
void headless_golden_dump(void) {
    static int done = 0;
    const char* gp = dbg::var("V2_GOLDEN_DUMP");
    if (gp) v2_log(Log::State, "V2-GOLDEN: dump request (done=%d shadow=%s) -> %s\n", done, "yes", gp);   // (the game's state is always there)
    if (done) return;
    // stage 4 II.c: the dump reads through the view (members for evacuated
    // fields) — validate the mirror right before snapshotting. (The mirror is
    // the image's: a state that is its own fields has none to check them
    // against, and the line of the checks is not printed.)
    if (g_game.ds) {
        v2_log(Log::State, "V2-GS-EVAC: %ld frame checks before dump\n",
                v2_gs_evac_check_calls);
        v2_gs_evac_check(g_game.ds);
    }
    if (gp) {
        static uint8_t held[0x10000];
        v2_gs_dump_text(v2_game_segment(held), gp); done = 1;
        // UX stage 8 step 2 (co-op): the players' vikings and cameras — game
        // state outside the DS; absent from every one-player dump (the canon).
        if (g_v2_coop_players > 1) {
            FILE* f = fopen(gp, "a");
            if (f) {
                fprintf(f, "coop players=%d", g_v2_coop_players);
                for (int k = 0; k < g_v2_coop_players; k++) {
                    const V2CoopPlayer& p = g_engine.coop.p[k];
                    if (k > 0 && p.cam_valid) fprintf(f, " | P%d act=%04X cam=%04X,%04X", k + 1, p.active, p.cam_x, p.cam_y);
                    else                      fprintf(f, " | P%d act=%04X cam=-", k + 1, p.active);
                }
                fprintf(f, "\n");
                fclose(f);
            }
        }
    }
    const char* sp = dbg::var("V2_SAVE_STATE");
    if (sp) { v2_state_save(sp); done = 1; }
}

// ============================================================================
// Stage 4 II.b: bounds sanitizer sink. Dedup by (base, off) pair; every new
// pair prints immediately (headless exits via _exit, atexit never runs).
// The map of survivors = the wrap classes the carrier swap must preserve.
// ============================================================================
#ifdef V2_GS_BOUNDS
void v2_gs_bounds_note(uint32_t base, uint32_t len, uint32_t off) {
    static uint64_t seen[256];
    static int n_seen = 0;
    static uint64_t total = 0;
    total++;
    uint64_t key = ((uint64_t)base << 32) | off;
    for (int i = 0; i < n_seen; i++)
        if (seen[i] == key) return;
    if (n_seen < 256) seen[n_seen++] = key;
    v2_log(Log::State, "V2-GS-BOUNDS[#%d]: field@%04X len=%u off=%u (addr=%04X) total=%llu\n",
            n_seen, base, len, off, (uint16_t)(base + off),
            (unsigned long long)total);
}
#endif

// ============================================================================
// Stage 4 II.c: evacuated-field storage + integrity check.
// ============================================================================
V2GsEvac g_gs_evac;

// Mirror one word written to the flat image into the evacuated member (used
// by the OPERAND write path — interpreter bodies/helpers write through
// V2VM::ds_write with computed addresses; this keeps members in sync so the
// per-frame check stays meaningful and the read flip stays possible).
// Generated from the same EVAC list: field spans only, cheap range tests.
// stage-4 wave 10: the per-byte router replaces the field-list chains.
uint32_t v2_gs_route[0x10000];

void v2_gs_route_build(void) {
    static bool built = false;
    if (built) return;
    // a member's offset inside the carrier's type, taken on the game's carrier (it is any carrier's)
    const uint8_t* const base = reinterpret_cast<const uint8_t*>(&g_gs_evac);
    const uint32_t NONE = 0xFFFFFFFFu;
    for (uint32_t a = 0; a < 0x10000; a++) v2_gs_route[a] = NONE;
#define V2_GS_RT_OFF(member) ((uint32_t)(reinterpret_cast<const uint8_t*>(&(member)) - base))
#define V2_GS_RT1(name, off) \
    { const uint32_t m = V2_GS_RT_OFF(g_gs_evac.name); \
      v2_gs_route[(off)] = m; v2_gs_route[(uint16_t)((off) + 1)] = m + 1; }
#define V2_GS_RTN(name, off, n) \
    for (uint32_t i = 0; i < (n); i++) { \
        const uint32_t m = V2_GS_RT_OFF(g_gs_evac.name[i]); \
        v2_gs_route[(uint16_t)((off) + 2u * i)] = m; \
        v2_gs_route[(uint16_t)((off) + 2u * i + 1)] = m + 1; }
#define V2_GS_RTR(name, off, n, rec, fld) \
    for (uint32_t i = 0; i < (n); i++) { \
        const uint32_t m = V2_GS_RT_OFF(g_gs_evac.rec[i].fld); \
        v2_gs_route[(uint16_t)((off) + 2u * i)] = m; \
        v2_gs_route[(uint16_t)((off) + 2u * i + 1)] = m + 1; }
    V2_GS_FIELDS_EVAC(V2_GS_RT1, V2_GS_RTN, V2_GS_RTR)
    V2_GS_FIELDS_EVAC_BRIDGE(V2_GS_RT1, V2_GS_RTN, V2_GS_RTR)
#undef V2_GS_RT1
#undef V2_GS_RTN
#undef V2_GS_RTR
#define V2_GS_RTB1(name, off) v2_gs_route[(off)] = V2_GS_RT_OFF(g_gs_evac.name);
#define V2_GS_RTBN(name, off, n) \
    for (uint32_t i = 0, _n = (n); i < _n; i++) \
        v2_gs_route[(uint16_t)((off) + i)] = V2_GS_RT_OFF(g_gs_evac.name[i]);
#define V2_GS_RTBR(name, off, n, rec, fld) \
    for (uint32_t i = 0; i < (n); i++) { \
        const uint32_t m = V2_GS_RT_OFF(g_gs_evac.rec[i].fld); \
        v2_gs_route[(uint16_t)((off) + 2u * i)] = m; \
        v2_gs_route[(uint16_t)((off) + 2u * i + 1)] = m + 1; }
    V2_GS_FIELDS_EVACB(V2_GS_RTB1, V2_GS_RTBN)
#undef V2_GS_RTB1
#undef V2_GS_RTBN
#undef V2_GS_RTBR
#undef V2_GS_RT_OFF
    // The carrier holds the whole DS: every byte of the image has a member that owns it. A byte the router has
    // no member for is a field declared outside the carrier's lists: nothing would carry it.
    uint32_t flat = 0, first = 0;
    for (uint32_t a = 0; a < 0x10000; a++) if (v2_gs_route[a] == NONE) { if (!flat) first = a; flat++; }
    if (flat) {
        fprintf(stderr, "FATAL: V2-GS: %u byte(s) of the DS have no member in the carrier (the first at %04X)\n", flat, first);
        fflush(stderr);
        abort();
    }
    built = true;
}
// Built before main: a state that is its own fields goes through the router from its first access on, bound to
// nothing. (It was built at the first binding of an image.)
[[maybe_unused]] static const bool v2_gs_route_ready = (v2_gs_route_build(), true);

// A state's byte and word at a computed address (v2_gamestate.h): the field that owns the address, through the
// router, when the state has its carrier, else the image's; a store puts the fields and the image where the state
// has one. A word at FFFFh has its high byte behind the segment.
uint8_t V2StateView::byte(uint16_t addr) const { if (const V2GsEvac* c = fields()) return *v2_gs_member(*c, addr); return ds[addr]; }
void V2StateView::byte(uint16_t addr, uint8_t v) { if (V2GsEvac* c = fields()) *v2_gs_member(*c, addr) = v; img8(addr, v); }
uint16_t V2StateView::word(uint16_t addr) const {
    if (const V2GsEvac* c = fields())
        return (uint16_t)(*v2_gs_member(*c, addr) | ((addr == 0xFFFF ? c->behind[0] : *v2_gs_member(*c, (uint16_t)(addr + 1))) << 8));
    return ld16u(ds + addr);
}
void V2StateView::word(uint16_t addr, uint16_t v) {
    if (V2GsEvac* c = fields()) {
        *v2_gs_member(*c, addr) = (uint8_t)v;
        *(addr == 0xFFFF ? &c->behind[0] : v2_gs_member(*c, (uint16_t)(addr + 1))) = (uint8_t)(v >> 8);
    }
    img16(addr, v);
}

void v2_gs_evac_mirror_b(const uint8_t* ds, uint16_t addr, uint8_t val) {
    if (!v2_gs_evac_on(ds)) return;
    *v2_gs_member(g_gs_evac, addr) = val;   // land in the member that owns the byte
}

// The mirror of a word stored with st16: the low byte at addr, the high byte in the image's next byte. At FFFFh the
// next byte lies behind the segment — st16 does not wrap, and the translated original's store (MOV [ea], reg in its
// flat memory, the units' oracle) does not either: it is the first of the bytes the carrier keeps behind the segment
// (v2_gamestate.h, V2_DS_BEHIND), not the byte at 0000h, which is another word's. (The high byte went into the
// member at 0000h, which the image store never touched: the units found it once their worlds went through the
// carrier — sub_13dd6, [di+44Dh] at FFFFh; then no member had it and a read took it from the image. A store that
// does wrap, v2_ail.cpp's wrw, mirrors its two bytes by themselves.)
void v2_gs_evac_mirror_w(const uint8_t* ds, uint16_t addr, uint16_t val) {
    if (!v2_gs_evac_on(ds)) return;
    *v2_gs_member(g_gs_evac, addr) = (uint8_t)val;
    if (addr == 0xFFFF) { g_gs_evac.behind[0] = (uint8_t)(val >> 8); return; }
    *v2_gs_member(g_gs_evac, (uint16_t)(addr + 1)) = (uint8_t)(val >> 8);
}

void v2_gs_evac_mirror_span(const uint8_t* ds, uint32_t addr, uint32_t len) {
    if (!v2_gs_evac_on(ds) || len == 0) return;
    uint32_t end = addr + len; if (end > 0x10000) end = 0x10000;
    for (uint32_t a = addr; a < end; a++) *v2_gs_member(g_gs_evac, (uint16_t)a) = ds[a];
}


const uint8_t* v2_gs_evac_canonical = nullptr;

// A carrier's fields taken from an image: every member from the image's bytes at its field's offset, and the
// bytes behind the segment.
void v2_gs_load(V2GsEvac& c, const uint8_t* ds) {
#define V2_GS_EV1(name, off) \
    c.name = ld16u(ds + (off));
#define V2_GS_EVN(name, off, n) \
    for (uint32_t i = 0; i < (n); i++) \
        c.name[i] = ld16u(ds + (off) + 2u * i);
#define V2_GS_EVR(name, off, n, rec, fld) \
    for (uint32_t i = 0; i < (n); i++) \
        c.rec[i].fld = ld16u(ds + (off) + 2u * i);
    V2_GS_FIELDS_EVAC(V2_GS_EV1, V2_GS_EVN, V2_GS_EVR)
    V2_GS_FIELDS_EVAC_BRIDGE(V2_GS_EV1, V2_GS_EVN, V2_GS_EVR)
#undef V2_GS_EV1
#undef V2_GS_EVN
#undef V2_GS_EVR
#define V2_GS_EVB1(name, off) \
    c.name = ds[(off)];
#define V2_GS_EVBN(name, off, n) \
    for (uint32_t i = 0, _n = (n); i < _n; i++) c.name[i] = ds[(off) + i];
#define V2_GS_EVBR(name, off, n, rec, fld) V2_GS_EVBN(name, off, n)
    V2_GS_FIELDS_EVACB(V2_GS_EVB1, V2_GS_EVBN)
#undef V2_GS_EVB1
#undef V2_GS_EVBN
#undef V2_GS_EVBR
    for (uint32_t i = 0; i < V2_DS_BEHIND; i++) c.behind[i] = ds[0x10000 + i];   // the bytes behind the segment
}
void v2_gs_evac_refresh(const uint8_t* ds) { v2_gs_load(g_gs_evac, ds); }

// stage-4 wave 13: rebuild the flat image FROM the carrier members: every
// byte of the DS from the member the router names for it, and the bytes
// behind the segment.
void v2_gs_render(const V2GsEvac& c, uint8_t* ds) {
    for (uint32_t a = 0; a < 0x10000; a++) ds[a] = *v2_gs_member(c, (uint16_t)a);
    for (uint32_t i = 0; i < V2_DS_BEHIND; i++) ds[0x10000 + i] = c.behind[i];
}
void v2_gs_image_render(uint8_t* ds) {
    if (!v2_gs_evac_on(ds)) return;
    v2_gs_render(g_gs_evac, ds);
}

void v2_gs_evac_set_canonical(const uint8_t* ds) {
    v2_gs_evac_canonical = ds;
    if (ds) {
        v2_gs_evac_refresh(ds);
        // wave 10: the per-byte router — offsets inside the carrier, the same whatever image is bound (built
        // before main; the call here is the first binding's, kept: it returns at once).
        v2_gs_route_build();
    }
}

// Members vs image bytes. A diff means something wrote the image behind the
// accessors (a bulk writer not yet routed through the view) — hard bug.
// v2_gs_evac_diff is the comparison without the verdict: how many words and bytes differ, the first `limit` of them
// printed with their fields. The frame check (v2_gs_evac_check) ends the run on a difference; the units' harness
// counts the case as failed (v2_fn_test.cpp: the replica's world goes through the carrier).
long v2_gs_evac_check_calls = 0;
int v2_gs_evac_diff(const uint8_t* ds, int limit) {
    if (!v2_gs_evac_on(ds)) return 0;
    // The whole carrier against the whole image: every byte of the DS as the member that owns it has it (the
    // router) beside the byte the setters' write-through left in the image. The carrier holds the whole DS
    // (v2_gs_route_build), so this is the state serialized and compared with the image the hooks keep — all 64 KiB
    // of it, whatever the lists below name. They name the fields of a difference. The bytes behind the segment are
    // compared with it: a store at FFFFh keeps them beside the image's as it keeps the members.
    {
        bool same = true;
        for (uint32_t a = 0; a < 0x10000; a++) if (*v2_gs_member(g_gs_evac, (uint16_t)a) != ds[a]) { same = false; break; }
        for (uint32_t i = 0; same && i < V2_DS_BEHIND; i++) if (g_gs_evac.behind[i] != ds[0x10000 + i]) same = false;
        if (same) return 0;
    }
    int diffs = 0;
#ifndef SYS_gettid
#define V2_GS_TID() 0L                             // the diff line's thread id: Linux-only (no gettid on mingw, Emscripten)
#else
#define V2_GS_TID() ((long)syscall(SYS_gettid))
#endif
#define V2_GS_EV_CHK(name, off, idx_expr, img_expr) \
    do { uint16_t _img = (img_expr); \
         if ((idx_expr) != _img) { \
             if (diffs < limit) \
                 fprintf(stderr, "V2-GS-EVAC-DIFF: %s @%04X member=%04X image=%04X tid=%ld\n", \
                         #name, (unsigned)(off), (idx_expr), _img, V2_GS_TID()); \
             diffs++; } } while (0)
#define V2_GS_EV1(name, off) \
    V2_GS_EV_CHK(name, (off), g_gs_evac.name, ld16u(ds + (off)));
#define V2_GS_EVN(name, off, n) \
    for (uint32_t i = 0; i < (n); i++) \
        V2_GS_EV_CHK(name, (off) + 2u * i, g_gs_evac.name[i], \
                     ld16u(ds + (off) + 2u * i));
#define V2_GS_EVR(name, off, n, rec, fld) \
    for (uint32_t i = 0; i < (n); i++) \
        V2_GS_EV_CHK(name, (off) + 2u * i, g_gs_evac.rec[i].fld, \
                     ld16u(ds + (off) + 2u * i));
    V2_GS_FIELDS_EVAC(V2_GS_EV1, V2_GS_EVN, V2_GS_EVR)
    V2_GS_FIELDS_EVAC_BRIDGE(V2_GS_EV1, V2_GS_EVN, V2_GS_EVR)
#undef V2_GS_EV1
#undef V2_GS_EVN
#undef V2_GS_EVR
#define V2_GS_EVB1(name, off) \
    V2_GS_EV_CHK(name, (off), g_gs_evac.name, ds[(off)]);
#define V2_GS_EVBN(name, off, n) \
    for (uint32_t i = 0, _n = (n); i < _n; i++) \
        V2_GS_EV_CHK(name, (off) + i, g_gs_evac.name[i], ds[(off) + i]);
#define V2_GS_EVBR(name, off, n, rec, fld) \
    for (uint32_t i = 0; i < (n); i++) \
        V2_GS_EV_CHK(name, (off) + 2u * i, g_gs_evac.rec[i].fld, \
                     ld16u(ds + (off) + 2u * i));
    V2_GS_FIELDS_EVACB(V2_GS_EVB1, V2_GS_EVBN)
#undef V2_GS_EVB1
#undef V2_GS_EVBN
#undef V2_GS_EVBR
#undef V2_GS_EV_CHK
    for (uint32_t i = 0; i < V2_DS_BEHIND; i++)
        if (g_gs_evac.behind[i] != ds[0x10000 + i]) {
            if (diffs < limit) fprintf(stderr, "V2-GS-EVAC-DIFF: byte %u behind the segment member=%02X image=%02X\n", i, g_gs_evac.behind[i], ds[0x10000 + i]);
            diffs++;
        }
    if (!diffs) {
        // the bytes differ and no list names a field for them: the bytes themselves
        for (uint32_t a = 0; a < 0x10000; a++)
            if (*v2_gs_member(g_gs_evac, (uint16_t)a) != ds[a]) {
                if (diffs < limit) fprintf(stderr, "V2-GS-EVAC-DIFF: byte @%04X member=%02X image=%02X\n", (unsigned)a, *v2_gs_member(g_gs_evac, (uint16_t)a), ds[a]);
                diffs++;
            }
    }
    return diffs;
}
int v2_gs_evac_check(const uint8_t* ds) {
    if (!v2_gs_evac_on(ds)) return 0;
    v2_gs_evac_check_calls++;
    // The sound driver's timer ticks run on the audio thread in the game build and store into the DS, a byte into
    // the image and the same byte into the carrier, with the driver's lock held: the comparison holds it too, or a
    // tick between its two reads shows as a difference that is none.
    struct DriverLock { DriverLock() { v2_ail_interp_lock(); } ~DriverLock() { v2_ail_interp_unlock(); } } driver_lock;
    const int diffs = v2_gs_evac_diff(ds, 8);
    if (diffs) {
        // Bridge stage: reads still come from the image, so a desync is a
        // MAP entry (who bypasses the view), not a behavior change. After
        // the bypass writers are routed, V2_GS_EVAC_STRICT=1 turns this
        // into the hard gate and the read flip closes stage 4.
        // wave 12 (stage-4 II.c final): STRICT is the default — the carrier
        // and the image must never diverge. V2_GS_EVAC_STRICT=0 downgrades
        // to report-only for debugging hunts.
        static const bool strict = !dbg::is_zero("V2_GS_EVAC_STRICT");
        if (strict) {
            fprintf(stderr, "FATAL: stage-4 evac desync — %d words changed "
                    "behind the view accessors\n", diffs);
            v2_leave(1);
        }
        // report-only: resync so each bypass site logs once per change
        v2_gs_evac_refresh(ds);
    }
    return diffs;
}

// stage-4 diag: first desyncs seen AT READ TIME, with backtrace (glibc; the
// message alone where the libc has no execinfo: mingw, musl, Emscripten).
#if __has_include(<execinfo.h>)   // glibc, macOS — not mingw, musl, Emscripten
#include <execinfo.h>
#define V2_GS_HAVE_BACKTRACE 1
#endif
void v2_gs_evac_read_desync(const char* fld, uint32_t off, uint16_t mem, uint16_t img) {
    static int n = 0;
    if (n >= 4) return;
    n++;
    fprintf(stderr, "V2-EVAC-READ-DESYNC[%d]: %s @%04X member=%04X image=%04X\n",
            n, fld, off, mem, img);
#ifdef V2_GS_HAVE_BACKTRACE
    void* bt[8]; int bn = backtrace(bt, 8);
    backtrace_symbols_fd(bt, bn, 2);
#endif
}
