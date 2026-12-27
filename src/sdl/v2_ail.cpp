// v2_ail.cpp — native AIL music path (interpreted Miles .ADV driver).
//
// The v2 startup mirror (engine/memory.cpp, seg000:6458-6480 replica) already loads
// the whole DOS sound arena into the engine's mem.sound:
//   offset 0                     — the .ADV driver blob   (chunk 0x1C7+[86B6])
//   [DS_SEG_SOUND3]=ds:0x2E6F    — the timbre bank        (chunk 0x20C+[86B8])
//   [DS_SEG_SOUND2]=ds:0x2E6D    — the SFX XMID catalog   (chunk 0x207+[86B8])
//   [DS_SEG_SOUND] =ds:0x2E6B    — music XMID load target (level tracks, 0x215)
// with real paragraph values relative to [DS_SEG_SOUND_BASE]=ds:0x992C.
//
// This layer boots the 8086 interpreter over the blob and replays the EXACT
// original call chains:
//   init  = sub_17561 tail : install([98E6]=0) → fn64([98E8/EA]=desc) →
//           fn65(drv,[86BA..86C0]) → fn66(drv, desc+0xC..0x12) →
//           fn99([9942]) → cache alloc([9934]/[9932]) → fn9A
//   start = sub_176bd tail : fn97(drv,0,bx,ax,[si-66E0],ds,0,0) → handle →
//           [si-66F4]; loop{ fn9B → [9946]; [993E]/[9940]; sub_17512 scan →
//           [992E]/[9930]; fn9C } until 0xFFFF; fnAA
//   stop  = sub_17912 slot body : fnAB(drv,h) → fn98(drv,h) →
//           [si-66F4]=FFFF, [si-66EA]=FFFF
//   fade  = sub_178f1 : fnB1(drv,h,0,0x3E8) (sub_1C7BD volume fade to 0 over 1s)
//   tick  = fn67(drv) twice per refresh (120 Hz, v2_timing.h — the original's
//           PIT slot at [desc+0x14]+5 = 125 Hz is locked to the VGA retrace every
//           second tick by its interrupt handler): in the game build on the
//           audio thread at the ticks' sample positions (v2_nopl_mix), in the
//           frame mode (test / headless / lockstep) from the game thread by
//           v2_nopl_pump; OPL writes route into the Nuked OPL3
//           (v2_native_opl.cpp).
//
// DS side effects are written to the SHADOW DS through the same addresses the
// original wrote — including the driver's own sequence-state block, which
// lives INSIDE DS (music state at [ds:0x9920]=0x9950, SFX states 0x9B58+):
// the interpreter maps the shadow DS as a paragraph range, so the Miles code
// itself updates shadow_ds[0x9950..] exactly like the DOS driver updated the
// real DS.
//
// In test mode the original's world drives an instance of its own, fed from its own memory (v2_ail_orig_bridge):
// both worlds make the same calls and take the same ticks, and the DS verify compares what the driver wrote.

#include "v2_midi.h"        // UX stage 11: the MIDI lane on the audible instance
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include "engine/engine.h"
#include "engine/memory.h"   // the far model: sub_17512's scan reads the bank as the original addresses it
#include "engine/startup.h"  // v2_fatal_10dba: the scan's miss
#include "v2_ds_layout.h"
#include "v2_gamestate.h"
#include "v2_mt32.h"        // UX stage 11: the MT-32 world (a second driver instance fed with the same calls)
#include "v2_ui.h"          // 2026-09-11: SFX VOL (v2_options.sfx_volume) applied after every effect's start
#include "v2_timing.h"      // the AIL tick: two per refresh (v2_ail_tick_hz)
#include "v2_ail.h"
#include "v2_ail_driver.h"   // the description table's fields (ail::DDT ...)
#include "v2_ail_interp.h"
#include "v2_ail_native.h"
#include "v2_native_opl.h"
#include "v2_orig.h"
#include "engine/sound.h"
#include "headless/headless_dump.h"
#include "v2_render_funcs.h"
#include "app/log.h"
#include "debug/dumps.h"
#include "debug/vars.h"
#include "engine/words.h"

// Forward declaration (defined below, with the sink): the test build's bridge publishes the sink's build parameters.
void v2_ail_sink_publish(uint8_t* base, uint16_t blob_seg, uint16_t bank_seg, uint16_t ds_val);

// stage 6.1 w3 increment 7: the NATIVE sequencer surface (v2_ail_native.cpp; its entry points: v2_ail_native.h).
// V2_AIL_NATIVE=1 in a V2_ONLY build routes every driver call through the
// line-by-line C port instead of the interpreter (same blob image, same io
// hooks, far memory through the same segment map) — the OPL stream must
// stay byte-identical, judged by the opl_ref trace corpus.

// V2_AIL_NATIVE=1 gate (V2_ONLY only — the verify build keeps the
// interpreter pair as the oracle).
static int v2_ailnat_mode(void) {
#ifdef V2_ONLY
    // Native is the DEFAULT sound engine since the full-corpus OPL A/B
    // (58/58 byte-identical streams). V2_AIL_NATIVE=0 is the emergency
    // fallback to the interpreted driver.
    static int m = -1;
    if (m < 0) { const char* e = dbg::var("V2_AIL_NATIVE"); m = (e && atoi(e) == 0) ? 0 : 1; }
    return m;
#else
    return 0;
#endif
}

// Dispatch an AIL fn code to the native surface. args[0] is the driver id
// (single-blob model, ignored); the tail mirrors each fn's stack shape.
static uint16_t v2_ailnat_dispatch(uint16_t fn, const uint16_t* a, int argc) {
    (void)argc;
    switch (fn) {
    case 0x64: return v2_ailnat_fn64_describe_driver_27c8();
    case 0x65: return v2_ailnat_fn65_detect_device_140e(a[1]);
    case 0x66: v2_ailnat_fn66_init_driver_35d8(a[1]); return 0;
    case 0x67: v2_ailnat_fn67_serve_driver_331e(); return 0;
    case 0x97: return v2_ailnat_fn97_register_seq_37f6(a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    case 0x98: v2_ailnat_fn98_release_seq_393c(a[1]); return 0;
    case 0x99: return v2_ailnat_fn99_get_cache_size_16d9();
    case 0x9A: v2_ailnat_fn9A_define_cache_16f0(a[1], a[2], a[3]); return 0;
    case 0x9B: return v2_ailnat_fn9B_get_request_1736(a[1]);
    case 0x9C: v2_ailnat_fn9C_install_timbre_18db(a[1], a[2], a[3], a[4]); return 0;
    case 0xAA: v2_ailnat_fnAA_start_seq_3980(a[1]); return 0;
    case 0xAB: v2_ailnat_fnAB_stop_seq_3a15(a[1]); return 0;
    case 0xAD: v2_ailnat_fnAD_resume_seq_3a5b(a[1]); return 0;
    case 0xAE: return v2_ailnat_fnAE_get_seq_status_3a9e(a[1]);
    case 0xAF: return v2_ailnat_fnAF_get_rel_volume_3c57(a[1]);
    case 0xB0: return v2_ailnat_fnB0_get_rel_tempo_3c31(a[1]);
    case 0xB1: v2_ailnat_fnB1_set_rel_volume_3cf1(a[1], a[2], a[3]); return 0;
    case 0xB2: v2_ailnat_fnB2_set_rel_tempo_3c7d(a[1], a[2], a[3]); return 0;
    case 0x68: v2_ailnat_fn68_shutdown_driver_3709(a[1], a[2]); return 0;
    case 0x96: return v2_ailnat_fn96_get_state_size_3797();
    case 0x9D: v2_ailnat_fn9D_protect_timbre_161c(a[1], a[2]); return 0;
    case 0x9E: v2_ailnat_fn9E_unprotect_timbre_1662(a[1], a[2]); return 0;
    case 0x9F: return v2_ailnat_fn9F_timbre_status_16a8(a[1], a[2]);
    case 0xB3: return v2_ailnat_fnB3_get_beat_count_3ac4(a[1]);
    case 0xB4: return v2_ailnat_fnB4_get_bar_count_3aea(a[1]);
    case 0xB5: v2_ailnat_fnB5_branch_index_3b69(a[1], a[2]); return 0;
    case 0xB6: return v2_ailnat_fnB6_get_control_val_3d6e(a[1], a[2], a[3]);
    case 0xB7: v2_ailnat_fnB7_set_control_val_3db1(a[1], a[2], a[3], a[4]); return 0;
    case 0xB9: return v2_ailnat_fnB9_get_chan_notes_3de6(a[1], a[2]);
    case 0xBA: v2_ailnat_fnBA_send_cv_msg_27e6(a[1], a[2], a[3]); return 0;
    case 0xBB: v2_ailnat_fnBB_send_sysex_msg_280a(); return 0;
    case 0xBC: v2_ailnat_fnBC_write_display_280f(); return 0;
    case 0xBD: v2_ailnat_fnBD_install_callback_37ae(a[1], a[2], v2_ailnat_self_seg()); return 0;
    case 0xBE: v2_ailnat_fnBE_cancel_callback_37d4(); return 0;
    case 0xBF: return v2_ailnat_fnBF_lock_channel_3e20();
    case 0xC0: v2_ailnat_fnC0_map_seq_channel_3b10(a[1], a[2], a[3]); return 0;
    case 0xC1: v2_ailnat_fnC1_release_channel_3ea3(a[1]); return 0;
    case 0xC2: return v2_ailnat_fnC2_true_seq_channel_3b3c(a[1], a[2]);
    default:
        v2_log(Log::Ail, "V2-AILNAT: fn %02X not natively ported (task #102)\n", fn);
        return 0;
    }
}

#ifdef V2_ONLY
// Standalone build links no m2c seg002 (no DOS arena at all) — the whole
// real-world layer below is unreachable (v2_ail_orig_enabled()==0); satisfy
// the link with a null arena.
extern "C" uint8_t* v2_m2c_arena(void) { return nullptr; }
#endif

// DS layout constants used here (mirrors v2_ds_layout.h values; kept literal
// in comments beside each use — this file replicates orig asm addresses).
static constexpr uint16_t DS_86BA_IO   = 0x86BA;  // sound card IO base ([86BA..86C0] = IO/IRQ/DMA/?)
static constexpr uint16_t DS_98E6_DRV  = 0x98E6;  // AIL driver id (install result; 0 in our model)
static constexpr uint16_t DS_98E8_DESC = 0x98E8;  // driver descriptor far ptr (off, seg at +2)
static constexpr uint16_t DS_9932_OFF  = 0x9932;  // timbre cache buffer offset (0)
static constexpr uint16_t DS_9934_SEG  = 0x9934;  // timbre cache buffer segment
static constexpr uint16_t DS_993E_BANK = 0x993E;  // requested timbre: bank
static constexpr uint16_t DS_9940_PATCH= 0x9940;  // requested timbre: patch
static constexpr uint16_t DS_9942_SIZE = 0x9942;  // fn99 cache size result (0xE00)
static constexpr uint16_t DS_9946_REQ  = 0x9946;  // fn9B raw result
static constexpr uint16_t DS_992E_TOFF = 0x992E;  // sub_17512 result: timbre offset
static constexpr uint16_t DS_9930_TSEG = 0x9930;  // sub_17512 result: bank segment
static constexpr uint16_t DS_2E6F_BANK = 0x2E6F;  // timbre bank segment
static constexpr uint16_t DS_992C_SND  = 0x992C;  // sound window base segment
static constexpr uint16_t DS_A378_BUSY = 0xA378;  // async-install busy flag
static constexpr uint16_t DS_A39A_INIT = 0xA39A;  // sound-init done flag

// The timbre cache fn9A hands to the driver is the world's own (v2_ail.h V2SoundWorld::cache), mapped at the segment of
// the block sub_10D96 has from DOS for it.
uint8_t* v2_ail_cache_data(uint32_t* size) { if (size) *size = (uint32_t)sizeof(g_engine.sound.cache); return g_engine.sound.cache; }
uint8_t* v2_ail_cache_of(const GameState& g) { return g.eng.sound.cache; }
// (Whether a world's driver is up and its tick rate are the world's booted and tick_hz.)
V2SoundWorld::~V2SoundWorld() { if (nat) v2_ailnat_world_delete(nat); }

// ---------------------------------------------------------------------------
// Silent SBPro port model — for the world that must NOT reach the audible
// chip (the shadow instance in test mode). Same latch+timer-status model
// the smoke rig validated; writes go nowhere but the detect probe still
// reads its own timer bits back.
// ---------------------------------------------------------------------------
using SilentOpl = V2SilentOpl;   // (v2_ail.h: the latches and the timer status)
// Per-instance silent state: both worlds run on silent IO now (the
// audible path is the sink) — a SHARED latch would let one world's index
// write leak into the other's data write. Indexed by the interp cursor.
static SilentOpl g_silent[2];
// Verify channels, reset+compared at a frame's top, where both programs stand:
//  - OPL stream hash/count per world: FNV over every (port,val) the driver
//    would have sent to the chip. Catches timing-sensitive register traffic
//    whose DS footprint cancels out.
//  - AIL call parity per handler offset (same ADV blob in both worlds →
//    offsets are directly comparable): real increments in the bridge,
//    shadow in sh_call, fn67 ticks on both legs of v2_ail_tick.
static uint32_t g_oplhash[2] = {0x811C9DC5u, 0x811C9DC5u};
static uint32_t g_oplcnt[2] = {0, 0};
#define AILPAR_SLOTS 0x4000
static uint32_t g_ailpar[2][AILPAR_SLOTS];
static inline void v2_ailpar_note(int world, uint16_t off) {
    if (off < AILPAR_SLOTS) g_ailpar[world][off]++;
}
static void silent_out(uint16_t port, uint8_t val) {
    int w = v2_ail_interp_current() ? 1 : 0;
    g_oplhash[w] = (g_oplhash[w] ^ port) * 16777619u;
    g_oplhash[w] = (g_oplhash[w] ^ val) * 16777619u;
    g_oplcnt[w]++;
    SilentOpl& s = g_silent[w];
    if (port >= 0x220 && port <= 0x223) {
        int b = (port - 0x220) >> 1;
        if ((port & 1) == 0) s.idx[b] = val;
        else s.regs[b][s.idx[b]] = val;
        return;
    }
    if (port == 0x224) { s.mixer_idx = val; return; }
    if (port == 0x225) { s.mixer[s.mixer_idx] = val; return; }
}
static uint8_t silent_in(uint16_t port) {
    SilentOpl& s = g_silent[v2_ail_interp_current() ? 1 : 0];
    if (port >= 0x220 && port <= 0x223) {
        uint8_t ctl = s.regs[0][4];
        if (ctl & 0x80) return 0x00;
        if (ctl & 0x01) return 0xC0 | 0x40;
        return 0x00;
    }
    if (port == 0x225) return s.mixer[s.mixer_idx];
    return 0xFF;
}

// The chip of a world that is not the audible one (V2SoundWorld::chip): the same model as the silent instances
// above, on the world a call is made for — set around the call, under the driver's lock (sh_call).
static V2SoundWorld* g_dry_world = nullptr;
static void dry_out(uint16_t port, uint8_t val) {
    V2SoundWorld& w = *g_dry_world;
    w.opl_hash = (w.opl_hash ^ port) * 16777619u;
    w.opl_hash = (w.opl_hash ^ val) * 16777619u;
    w.opl_count++;
    SilentOpl& s = w.chip;
    if (port >= 0x220 && port <= 0x223) {
        int b = (port - 0x220) >> 1;
        if ((port & 1) == 0) s.idx[b] = val;
        else s.regs[b][s.idx[b]] = val;
        return;
    }
    if (port == 0x224) { s.mixer_idx = val; return; }
    if (port == 0x225) { s.mixer[s.mixer_idx] = val; return; }
}
static uint8_t dry_in(uint16_t port) {
    SilentOpl& s = g_dry_world->chip;
    if (port >= 0x220 && port <= 0x223) {
        uint8_t ctl = s.regs[0][4];
        if (ctl & 0x80) return 0x00;
        if (ctl & 0x01) return 0xC0 | 0x40;
        return 0x00;
    }
    if (port == 0x225) return s.mixer[s.mixer_idx];
    return 0xFF;
}

// All shadow-chain fn calls go through here: CLI-model lock + instance 0.
// w: the world the call is made for. The audible world's driver is the module's own instance (the native surface,
// or the interpreter's instance 0); another world's is its native instance, selected for the length of the call.
// dx: where the call's dx goes (a far value returns in dx:ax), when asked for.
static uint16_t sh_call(V2SoundWorld& w, uint16_t fn_code, const uint16_t* args, int argc, uint16_t* dx = nullptr) {
    v2_ail_interp_lock();
    uint16_t ax;
    if (w.audible) {
        v2_ail_interp_use(0);
        v2_ailpar_note(0, v2_ail_fn_lookup(fn_code));   // call parity, shadow leg
        ax = v2_ailnat_mode()
            ? v2_ailnat_dispatch(fn_code, args, argc)   // increment 7: native surface
            : v2_ail_call_fn_code(fn_code, args, argc);
        if (dx) *dx = v2_ailnat_mode() ? v2_ailnat_last_dx() : v2_ail_interp_last_dx();
    } else {
        V2NatWorld* const was = v2_ailnat_use(w.nat);
        g_dry_world = &w;
        ax = v2_ailnat_dispatch(fn_code, args, argc);
        if (dx) *dx = v2_ailnat_last_dx();
        g_dry_world = nullptr;
        v2_ailnat_use(was);
    }
    v2_ail_interp_unlock();
#if defined(V2_ONLY) && !defined(HEADLESS)
    if (w.audible) v2_mt32_note_call(fn_code, args, argc, ax);     // UX stage 11: the MT-32 world hears the same calls (audio thread consumes)
#endif
    return ax;
}

// A word of the driver's own memory (the descriptor's fields): the interpreter's arena for the audible world — as
// before — and the native instance's image for another world (the same blob, the same static words).
static uint16_t drv_peek(V2SoundWorld& w, uint16_t off) {
    if (w.audible) return v2_ail_interp_peek(off);
    v2_ail_interp_lock();
    V2NatWorld* const was = v2_ailnat_use(w.nat);
    const uint8_t* const m = v2_ailnat_data();
    const uint16_t v = (uint16_t)(m[off] | (m[(uint16_t)(off + 1)] << 8));
    v2_ailnat_use(was);
    v2_ail_interp_unlock();
    return v;
}

// Host-side AIL DS reads and writes. A word wraps at FFFFh: byte by byte — a store puts each byte into the member
// that owns it, and into the image where the state has one.
static uint16_t rdw(const GameState& g, uint16_t off) {
    return (uint16_t)(g.byte(off) | (g.byte((uint16_t)(off + 1)) << 8));
}
static void wrw(GameState& g, uint16_t off, uint16_t v) {
    g.byte(off, (uint8_t)v);
    g.byte((uint16_t)(off + 1), (uint8_t)(v >> 8));
}

// ---------------------------------------------------------------------------
// gate
// ---------------------------------------------------------------------------
int v2_fntest_running = 0;   // set by v2_fn_test.cpp (absent in V2_ONLY builds)

int v2_ail_native_on() {
    // Native AIL is THE sound path (user-approved by ear on both flavours,
    // 2026-08-06). In V2_ONLY the shadow instance is the sole (audible)
    // world. In default/verify the shadow instance runs SILENT while the
    // REAL world drives the same interpreted driver through the sub_1bec2
    // bridge (audible) — same call+tick order in both worlds gives
    // byte-equal driver state, checked by the DS verify.
    // The unit world stays OFF: synthetic DS holds garbage segment words and
    // must never boot the interpreter. Native is unconditional outside it.
    return !v2_fntest_running;
}

// seg002 ret_d4f_a53 callback model: returns cs:word_1BBF2 — the PIT divisor
// snapshot seg002 keeps for the AIL timer (the LIVE m2c install wrapper
// sub_1c0b7 writes it when it programs the PIT with the driver's rate).
// Test mode returns the REAL cell byte-for-byte: with the real
// instance running the arena blob (code_para fix) the driver actually SEES
// the callback ptr sub_1c537 installed at [2957] and calls here for its
// tempo bookkeeping — the old 0x7FFF constant made music run ~3.4x slow
// (32767 vs the real 9546 divisor). V2_ONLY has no m2c world and no live
// installer: the copy's [2957] cell stays null, the blob never takes this
// path, and the power-on 0x7FFF stands in.
#ifndef V2_ONLY
static uint16_t v2_ail_pit_callback() { return word_1bbf2; }
#else
static uint16_t v2_ail_pit_callback() { return 0x7FFF; }
#endif

// ---------------------------------------------------------------------------
// boot — sub_17561, 7581h..7633h, over the port's driver: called by the mirror of that procedure at its place in the
// startup (v2_ail_init_17561, engine/sound.cpp). 1: the driver is up; 0: it is not, and the mute words are set as
// the original's exit loc_17679 sets them when the device is not there.
// ---------------------------------------------------------------------------
int v2_ail_boot(GameState& g, uint8_t* snd, uint32_t snd_size,
                           uint16_t ds_val, uint32_t blob_size, uint32_t bank_size) {
    V2SoundWorld& w = g.eng.sound;
    if (w.booted) return 1;
    if (!blob_size) {
        v2_log(Log::Ail, "V2-AIL: boot without a blob (chunk not loaded?)\n");
        return 0;
    }
    if (!ds_val) {
        // A zero DS paragraph would make every registered state segment look
        // like a FREE slot to the driver (fn67: cmp [slot.seg],0 → skip).
        v2_log(Log::Ail, "V2-AIL: boot refused — ds_val=0\n");
        return 0;
    }
    uint16_t snd_base = rdw(g, DS_992C_SND);
    uint16_t bank_seg = rdw(g, DS_2E6F_BANK);
    uint32_t bank_off = (uint32_t)(uint16_t)(bank_seg - snd_base) << 4;
    if (bank_off >= snd_size) { v2_log(Log::Ail, "V2-AIL: bank segment %04X outside the sound window\n", bank_seg); return 0; }

    if (!w.audible) {
        // The world of another engine of the process: a native driver of its own on the silent chip — the image in
        // this engine's sound arena, its own far map (that arena, this state's DS, this world's cache), the same
        // self-segment as the game's driver, so that the DS cells of the two stay byte-equal.
        if (!v2_ailnat_mode()) {
            v2_log(Log::Ail, "V2-AIL: a second engine's driver is the native one: none while V2_AIL_NATIVE=0\n");
            return 0;
        }
        if (!w.nat) w.nat = v2_ailnat_world_new();
        v2_ail_interp_lock();
        V2NatWorld* const was = v2_ailnat_use(w.nat);
        v2_ailnat_attach(snd, blob_size);
        v2_ailnat_set_io(dry_out, dry_in);
        v2_ailnat_map_segment(snd_base, snd, snd_size);
        v2_ailnat_map_state(ds_val, g);
        v2_ailnat_set_self_seg(snd_base);
        v2_ailnat_use(was);
        v2_ail_interp_unlock();
    } else {
    // The interpreter works on its own copies of blob+bank (code arena); far
    // pointers arriving from the game resolve into the mapped REAL windows.
    // Instance 0 = shadow world. Audible only in V2_ONLY; in test mode the
    // REAL world (instance 1, fed through the sub_1bec2 bridge) owns the
    // audible chip and the shadow stays on the silent model.
    v2_ail_interp_use(0);
    v2_ail_interp_load(snd, blob_size, snd + bank_off, bank_size);
#ifdef V2_ONLY
    v2_ail_interp_set_io(v2_nopl_sbpro_out, v2_nopl_sbpro_in);
#else
    v2_ail_interp_set_io(silent_out, silent_in);
#endif
    v2_ail_interp_set_callback(v2_ail_pit_callback);
#ifdef V2_ONLY
    // UX stage 11: the interpreted fallback (V2_AIL_NATIVE=0) is the audible
    // driver of this build — the MIDI lane observes its 2629 (the native
    // engine's own 2629 carries the tap otherwise; never both).
    if (!v2_ailnat_mode()) v2_ail_interp_set_midi_tap(v2_midi_event);
#endif
    v2_ail_interp_map_segment(snd_base, snd, snd_size);       // whole sound arena
    v2_ail_interp_map_state(ds_val, g);                       // the game DS (state blocks!): the state itself
    // The driver runs at the head of the sound arena, where the original has it: the segment it stores as its own.
    if (!v2_ailnat_mode()) v2_ail_interp_set_code_para(snd_base);
#ifndef HEADLESS
    // UX stage 11: the MT-32 world — the paragraphs the game's pointers use (bank [2E6F], SFX set [2E6D], track [2E6B])
    v2_mt32_publish(g, ds_val, snd, snd_base, snd_size, bank_seg, rdw(g, 0x2E6D), rdw(g, 0x2E6B));
#endif
    if (v2_ailnat_mode()) {
        // Native surface boots on the same world: the blob's image where the game
        // has loaded it, at the head of the sound arena — its variables are
        // stored there, as the original's driver stores them —, the same
        // audible io hooks, the identical segment map, and the blob's segment
        // as its own — the original's, so the DS cells are byte-equal.
        v2_ailnat_attach(snd, blob_size);
        v2_ailnat_set_io(v2_nopl_sbpro_out, v2_nopl_sbpro_in);
        v2_ailnat_map_segment(snd_base, snd, snd_size);
        v2_ailnat_map_state(ds_val, g);
        v2_ailnat_set_self_seg(snd_base);
        v2_log(Log::Ail, "V2-AILNAT: native sequencer surface armed\n");
    }
    }   // (the audible world)

    // --- sub_17561 tail, DS effects included --------------------------------
    // (eip 0x7561 [A39A] = 0 and 0x7567 [A378] = 0 are the function's entry: v2_ail_init_17561.)
    // sub_1c537 install: returns the driver id; single-blob model → 0.
    wrw(g, DS_98E6_DRV, 0);                      // eip 0x7591
    uint16_t drv = 0;

    // fn64 init(drv, cb_off, cb_seg) → dx:ax = descriptor far ptr.
    // The callback far pointer the stub pushes is seg002:0x0A53; inside the
    // interpreter the call lands in the callback hook, so the stored value
    // only round-trips through cs:0x2957. Pass a recognizable marker pair.
    {
        uint16_t a[3] = { drv, 0x0A53, 0x0D4F };
        uint16_t dx = 0;
        uint16_t ax = sh_call(w, 0x64, a, 3, &dx);
        wrw(g, (uint16_t)(DS_98E8_DESC + 2), dx);    // eip 0x75A5 [98EA]=seg
        wrw(g, DS_98E8_DESC, ax);                    // eip 0x75A9 [98E8]=off
    }
    // fn65 detect(drv, [86BA], [86BC], [86BE], [86C0]) — orig pushes the 4
    // config words from the DATA.DAT tail config block (IO base, IRQ, DMA, ?).
    {
        uint16_t a[5] = { drv, rdw(g, DS_86BA_IO), rdw(g, (uint16_t)(DS_86BA_IO + 2)),
                          rdw(g, (uint16_t)(DS_86BA_IO + 4)), rdw(g, (uint16_t)(DS_86BA_IO + 6)) };
        uint16_t ax = sh_call(w, 0x65, a, 5);
        if (ax == 0) {
            // eip 0x75CC or ax, ax / jnz / jmp loc_17679 — the device is not there. The original's exit:
            //   7679 mov word ptr [302h], 8000h / 767F mov word ptr [304h], 8000h   both mute words: no sound
            //   7685 mov dx, 2E05h / mov ax, 0900h / int 21h   "Unable to initialize sound card.  Defaulting to
            //        no sound..." on the DOS console
            //   768D mov ax, 7D0h / call sub_1237F             the pause for it to be read
            //   loc_17693                                      the library's timer without a driver (see
            //        v2_ail_init_17561, engine/sound.cpp: the port has none to register), [A39A] = 1
            g.music_mute(0x8000);
            g.sfx_mute(0x8000);
            wrw(g, DS_A39A_INIT, 1);
            v2_log(Log::Ail, "V2-AIL: fn65 detect returned 0 — the device is not there: no sound from here on "
                    "(the original's \"Unable to initialize sound card.  Defaulting to no sound...\")\n");
            return 0;
        }
        if (ax != 1)
            v2_log(Log::Ail, "V2-AIL: fn65 detect returned %04X (chip model rejected?)\n", ax);
    }
    // fn66 timer-install(drv, desc[0xC], desc[0xE], desc[0x10], desc[0x12]).
    // LES bx,[98E8] in the orig — we read the descriptor through the
    // interpreter arena (desc off is [98E8], inside the blob).
    {
        uint16_t doff = rdw(g, DS_98E8_DESC);
        uint16_t a[5] = { drv,
                          drv_peek(w, (uint16_t)(doff + (ail::default_IO - ail::DDT))),    // [desc+0Ch]
                          drv_peek(w, (uint16_t)(doff + (ail::default_IRQ - ail::DDT))),   // [desc+0Eh]
                          drv_peek(w, (uint16_t)(doff + (ail::default_DMA - ail::DDT))),   // [desc+10h]
                          drv_peek(w, (uint16_t)(doff + (ail::default_DRQ - ail::DDT))) }; // [desc+12h]
        sh_call(w, 0x66, a, 5);
        // Tick rate. The fn66 stub reads [desc+0x14] and adds 5 (sub_1c61b eip
        // 0xB71-0xB7A) for the seg002 timer slot (SBPFM: 120+5, PIT count 9546),
        // but the slot does not run free: the timer interrupt (0D4F:044B) calls
        // sub_1bedc first, and every second interrupt that one parks the PIT at
        // 0x7FFF, waits for the VGA vertical retrace (3DA bit 3), restores the
        // count and runs the frame callback sub_1797b — the tick is two per
        // refresh (v2_timing.h V2_AIL_TICKS_PER_REFRESH; the DOS game under
        // DOSBox: 8.373 ms per XMIDI unit, a free 125 Hz would be 8.000).
        uint16_t hz = drv_peek(w, (uint16_t)(doff + (ail::service_rate - ail::DDT)));
        if (hz != 0xFFFF && hz) {
            w.tick_hz = v2_ail_tick_hz();
            if (hz != 120) v2_log(Log::Ail, "V2-AIL: descriptor rate %u (+5) — the tick stays two per refresh, %.1f Hz\n", hz, w.tick_hz);
            if (w.audible) v2_nopl_set_tick_hz(w.tick_hz);
        }
    }
    // fn99 cache-size → [9942]; [A39A]=1 (eip 0x75FF-0x7602)
    uint16_t cache_size;
    {
        uint16_t a[1] = { drv };
        cache_size = sh_call(w, 0x99, a, 1);
        wrw(g, DS_9942_SIZE, cache_size);
        wrw(g, DS_A39A_INIT, 1);
    }
    // cache alloc (sub_10d96) → [9934]:[9932]; fn9A(drv, off, seg, size)
    if (cache_size != 0) {
        const uint16_t paragraphs = (uint16_t)((cache_size >> 4) + 1);   // 0D96 shr bx, 4 / inc bx
        const uint16_t cache_seg = v2_alloc_recorded_10d9f(g, paragraphs);
        v2_far_allocated(g.eng.mem, V2_DOS_CACHE, cache_seg, paragraphs);   // (engine/memory.h: where the block came to lie)
        v2_ail_interp_lock();
        if (w.audible) {
            v2_ail_interp_use(0);
            v2_ail_interp_map_segment(cache_seg, w.cache, sizeof(w.cache));
            if (v2_ailnat_mode()) v2_ailnat_map_segment(cache_seg, w.cache, sizeof(w.cache));
        } else {
            V2NatWorld* const was = v2_ailnat_use(w.nat);
            v2_ailnat_map_segment(cache_seg, w.cache, sizeof(w.cache));
            v2_ailnat_use(was);
        }
        v2_ail_interp_unlock();
        wrw(g, DS_9934_SEG, cache_seg);             // eip 0x7615
        wrw(g, DS_9932_OFF, 0);                     // eip 0x7618
        uint16_t a[4] = { drv, 0, cache_seg, cache_size };
        sh_call(w, 0x9A, a, 4);
    }
    // (orig eip 0x7636: the [86B6]==8 case and, with [86B8]==3, the MT-32's timbre sequence — chunk 215h loaded
    // to [2E6B]:0 and played — are the game's side of sub_17561: v2_ail_init_17561, engine/sound.cpp.)
    // (under the lock: v2_ail_tick reads the flag on the audio thread, which
    // ticks the game build's driver from here on — v2_native_opl.cpp)
    v2_ail_interp_lock();
    w.booted = true;
    v2_ail_interp_unlock();
#ifndef V2_ONLY
    // stage 6.1 w3: native-port self-test (unit sweeps vs the interpreter) — the test build's
    // (v2_ail_native_selftest.inc; tests/ailnat_selftest.sh runs it on the canon binary).
    if (w.audible && dbg::is_set("V2_AILNAT_SELFTEST")) {
        v2_ail_interp_lock();
        v2_ail_interp_use(0);
        int ok = v2_ailnat_selftest();
        v2_ail_interp_unlock();
        fprintf(stderr, "V2-AILNAT: selftest %s\n", ok ? "PASS" : "FAIL");
    }
#endif
    v2_log(Log::Ail, "V2-AIL: boot OK — drv=0 desc=%04X:%04X tick=%.0f Hz cache=%04X\n",
            rdw(g, (uint16_t)(DS_98E8_DESC + 2)), rdw(g, DS_98E8_DESC), w.tick_hz, cache_size);
    return 1;
}

// ---------------------------------------------------------------------------
// restored — the words of the image say where its arena and its cache lie (v2_ail.h). The numbers are this build's (then
// nothing changes), those of the game before 2026-12-27, which counted from 1000h on, or, for the cache, a paragraph above
// 640K from the days when the driver was started at the first sound: none of these ranges covers another one's.
// ---------------------------------------------------------------------------
void v2_ail_world_restored(GameState& g) {
    V2SoundWorld& w = g.eng.sound;
    if (!w.booted) return;                                               // the sound is off: no driver, no pointers
    const uint16_t arena = rdw(g, DS_992C_SND), cache = rdw(g, DS_9934_SEG);
    v2_ail_interp_lock();
    V2NatWorld* const was = w.audible ? nullptr : v2_ailnat_use(w.nat);
    if (w.audible) {
        v2_ail_interp_use(0);
        v2_ail_interp_map_segment(arena, g.eng.mem.sound, V2_SOUND_SHADOW_SIZE);
        v2_ail_interp_map_segment(cache, w.cache, sizeof(w.cache));
        if (!v2_ailnat_mode()) v2_ail_interp_set_code_para(arena);
    }
    if (!w.audible || v2_ailnat_mode()) {
        v2_ailnat_map_segment(arena, g.eng.mem.sound, V2_SOUND_SHADOW_SIZE);
        v2_ailnat_map_segment(cache, w.cache, sizeof(w.cache));
        v2_ailnat_set_self_seg(arena);
    }
    if (!w.audible) v2_ailnat_use(was);
    v2_ail_interp_unlock();
#ifndef HEADLESS
    if (w.audible) v2_mt32_paragraphs(rdw(g, 0x2E6D), rdw(g, 0x2E6B));
#endif
}

// ---------------------------------------------------------------------------
// shutdown — sub_1C22E (seg002 075E..07C2, AIL_shutdown) with its two words, the far address of a sign-off text, 0. Of the
// sixteen handles each that has a driver behind it — the game has one — gives its timer back (sub_1C35E) and, if the driver
// was initialised, gets the driver's function 68h with the caller's two words (sub_1C6D0): its sequences stopped and
// released, the chip reset. Then every timer is released (sub_1C3A7), the PIT at its old rate. The port's timer is the
// world's tick rate: at 0 no tick comes any more.
// ---------------------------------------------------------------------------
void v2_ail_shutdown_1c22e(GameState& g) {
    V2SoundWorld& w = g.eng.sound;
    if (!w.booted) return;                                               // the sound is off: no driver behind any handle
    w.tick_hz = 0.0;
    if (w.audible) v2_nopl_set_tick_hz(0.0);
    const uint16_t a[3] = { rdw(g, DS_98E6_DRV), 0, 0 };
    sh_call(w, 0x68, a, 3);
}

// ---------------------------------------------------------------------------
// sub_17512 replica (seg000 7512h-7549h): scan the timbre bank for {patch=[9940], bank=[993E]} — six-byte entries
// from es:0000, es = [2E6F]: the patch byte, the bank byte, the timbre's offset word. Records [9930] = the bank
// segment, [992E] = the offset word. The scan has no end mark of its own: it walks while di <= 3F82h (JG, signed),
// over whatever the memory at es holds — read here as the original addresses it (engine/memory.h, the far model).
// A miss is the original's fatal exit, loc_17543: bx = 0, ax = 2CE7h, JMP sub_10DBA — "Unable to read data file."
// with no code line. Returns 1 on a hit; 0 only where the fatal returns (the function tests' soft exit).
// ---------------------------------------------------------------------------
static int v2_ail_scan_bank_17512(GameState& g) {
    const uint16_t es = rdw(g, DS_2E6F_BANK);                            // 7513 mov es, [2E6Fh]
    uint16_t di = 0xFFFA;                                                // 7517 mov di, 0FFFAh
    const uint8_t al = g.ail_req_bank_lob();                             // 751A mov al, [993Eh]
    const uint8_t ah = g.ail_req_patch_lob();                            // 751D mov ah, [9940h]
    for (;;) {
        di = (uint16_t)(di + 6);                                         // 7521 add di, 6
        if ((int16_t)di > 0x3F82) break;                                 // 7524 cmp di, 3F82h / 7528 jg loc_17543
        if (v2_far_get(es, (uint16_t)(di + 1), g) != al) continue;       // 752A cmp es:[di+1], al / jnz loc_17521
        if (v2_far_get(es, di, g) != ah) continue;                       // 7530 cmp es:[di], ah / jnz loc_17521
        const uint16_t dx = v2_far_get16(es, (uint16_t)(di + 2), g);     // 7535 mov dx, es:[di+2]
        wrw(g, DS_9930_TSEG, es);                                        // 7539 mov [9930h], es
        wrw(g, DS_992E_TOFF, dx);                                        // 753D mov [992Eh], dx
        return 1;
    }
    v2_log(Log::Ail, "V2-AIL: timbre bank=%02X patch=%02X is not in the bank at %04X — the original's fatal exit (2CE7h)\n", al, ah, es);
    v2_fatal_10dba(g, 0x2CE7, 0);                                        // 7543 mov bx, 0 / mov ax, 2CE7h / jmp sub_10DBA
    return 0;
}

// ---------------------------------------------------------------------------
// music/sequence start — exact sub_176bd tail (eip 0x76BD-0x7748).
// si selects the slot family: 0 = music ([990C] handle, [9920]=0x9950 state),
// 2/4/6/8 = SFX slots. Returns the driver handle (0xFFFF on failure).
// ---------------------------------------------------------------------------
uint16_t v2_ail_seq_start(GameState& g, uint16_t ds_val, uint16_t bx_seg,
                                     uint16_t ax_seq, uint16_t si) {
    if (!g.eng.sound.booted) return 0xFFFF;
    uint16_t drv = rdw(g, DS_98E6_DRV);
    // fn97 register(drv, 0, xmid_seg, seq, state_off=[si-66E0], state_seg=ds, 0, 0)
    uint16_t state_off = rdw(g, (uint16_t)(si - 0x66E0));
    uint16_t handle;
    {
        uint16_t a[8] = { drv, 0, bx_seg, ax_seq, state_off, ds_val, 0, 0 };
        handle = sh_call(g.eng.sound, 0x97, a, 8);
        wrw(g, (uint16_t)(si - 0x66F4), handle);    // eip 0x76DA
    }
    if (g.eng.sound.audible) {   // the three words of the driver's memory for the log line: read with its lock held (a tick of the audio
        // thread selects another instance and moves these words)
        v2_ail_interp_lock();
        v2_ail_interp_use(0);
        const uint16_t slot_seg = v2_ail_interp_peek(0x2931), slot_off = v2_ail_interp_peek(0x292F), cnt = v2_ail_interp_peek(0x294F);
        v2_ail_interp_unlock();
        v2_log(Log::Ail, "V2-AIL-START: bx=%04X seq=%u si=%u state=%04X:%04X -> handle=%04X "
                "slot0={%04X:%04X} cnt=%04X\n",
                bx_seg, ax_seq, si, ds_val, state_off, handle, slot_seg, slot_off, cnt);
    }
    // timbre loop (loc_176DE)
    int n_timbres = 0;
    for (;;) {
        uint16_t a[2] = { drv, handle };
        uint16_t req = sh_call(g.eng.sound, 0x9B, a, 2);
        wrw(g, DS_9946_REQ, req);                   // eip 0x76F0
        if (req == 0xFFFF) break;
        if (rdw(g, DS_A378_BUSY) != 0) continue;    // eip 0x76F8 (async wait)
        wrw(g, DS_993E_BANK,  (uint16_t)(req >> 8));   // eip 0x7700-0x7703
        wrw(g, DS_9940_PATCH, (uint16_t)(req & 0xFF)); // eip 0x7708-0x770E
        if (!v2_ail_scan_bank_17512(g)) return 0xFFFF;
        uint16_t c[5] = { drv, rdw(g, DS_993E_BANK), rdw(g, DS_9940_PATCH),
                          rdw(g, DS_992E_TOFF), rdw(g, DS_9930_TSEG) };
        sh_call(g.eng.sound, 0x9C, c, 5);
        n_timbres++;
    }
    v2_log(Log::Ail, "V2-AIL-TIMBRES: %d installed for seq=%u si=%u\n", n_timbres, ax_seq, si);
    // fnAA start(drv, handle) (loc_17735)
    {
        uint16_t a[2] = { drv, rdw(g, (uint16_t)(si - 0x66F4)) };
        sh_call(g.eng.sound, 0xAA, a, 2);
    }
    return handle;
}

// ---------------------------------------------------------------------------
// per-slot stop — sub_17912 body (eip 0x7931-0x7969): fnAB stop, fn98 release,
// clear [si-66F4]/[si-66EA]. The slot-loop policy (music protection via
// [25B9]) stays with the caller — this is the single-slot primitive.
// ---------------------------------------------------------------------------
void v2_ail_seq_stop_slot(GameState& g, uint16_t si) {
    if (!g.eng.sound.booted) return;
    uint16_t handle = rdw(g, (uint16_t)(si - 0x66F4));
    if (handle == 0xFFFF) return;

    uint16_t drv = rdw(g, DS_98E6_DRV);
    uint16_t a[2] = { drv, handle };
    sh_call(g.eng.sound, 0xAB, a, 2);    // sub_1C79F stop_sequence
    sh_call(g.eng.sound, 0x98, a, 2);    // sub_1C769 release_sequence
    wrw(g, (uint16_t)(si - 0x66F4), 0xFFFF);
    wrw(g, (uint16_t)(si - 0x66EA), 0xFFFF);
}

// ---------------------------------------------------------------------------
// music fade — sub_178f1 (eip 0x78FB-0x790D): fnB1(drv, [990C], 0, 0x3E8) via
// CALLF sub_1C7BD (seg002 0D4F:0CED: mov ax,0B1h). The driver ramps the
// sequence volume from its current level ([state+0x2C] <- 0x64 on call) down
// to 0 over 1000 ms and silences itself.
// ---------------------------------------------------------------------------
void v2_ail_music_fade(GameState& g) {
    if (!g.eng.sound.booted) return;
    // (call-parity catch) NO handle gate: orig sub_178f1 tests only
    // [302] and always issues fnB1 with [990C] as-is — a stopped-music
    // transition passes handle 0xFFFF and the driver no-ops it itself.
    // The old `handle==FFFF return` here broke per-frame call parity.
    uint16_t handle = rdw(g, (uint16_t)(0 - 0x66F4));   // [990C] (si=0 family)
    uint16_t a[4] = { rdw(g, DS_98E6_DRV), handle, 0, 0x3E8 };
    sh_call(g.eng.sound, 0xB1, a, 4);    // sub_1C7BD
}

// ---------------------------------------------------------------------------
// SFX start — exact sub_177bb tail (eip 0x77BB-0x7829). Slot scan si=8..2:
//   free slot ([si-66F4]==FFFF)  → [si-66EA]=seq; 176bd-start with this si
//   busy slot                    → fnAE status (sub_1C7AB): 1=playing → next
//                                  else fn98 release + reuse the slot
//   all four playing             → drop the request (orig eip 0x7825)
// The handle lands in [si-66F4] inside the start chain (176bd eip 0x76DA).
// Returns the driver handle, 0xFFFF when dropped/muted.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// MUSIC VOL / SFX VOL (2026-09-11, the game build only): the driver keeps a
// sequence volume as a percentage ([state+0x24], 0x64 after the registration)
// and cascades it into every channel's volume controller (2E8A: ch * pct / 100,
// clamped at 127); fnB1(handle, pct, 0) sets it at once — the call the game's
// own music fade uses (sub_178f1, target 0 over 1000 ms). The option issues it
// right after a sequence starts (the music in v2_music_play_176bd_v2, every
// effect below) and again on the playing music when the setting changes; at
// 100 % nothing is issued, so the default keeps the original's call stream
// byte for byte. The MT-32 world mirrors the call through its ring, so the
// SC-55 and MT-32 outputs follow. Never in test mode (the call parity).
// ---------------------------------------------------------------------------
static int vol_trace_on() { static const bool on = dbg::is_one("V2_VOL_TRACE"); return on; }
void v2_ail_seq_set_volume(GameState& g, uint16_t handle, uint16_t pct) {
    if (!g.eng.sound.booted || handle == 0xFFFF) return;
    uint16_t a[4] = { rdw(g, DS_98E6_DRV), handle, pct, 0 };
    sh_call(g.eng.sound, 0xB1, a, 4);    // sub_1C7BD, instant (ms = 0)
    if (vol_trace_on()) v2_log(Log::Ail, "V2-VOL: fnB1 handle %04X -> %u%% (slot0 %04X)\n", handle, pct, rdw(g, 0x990C));
}
static uint16_t v2_ail_sfx_started(GameState& g, uint16_t h) {
#ifdef V2_ONLY
    const int p = v2_options.sfx_volume.load();
    if (h != 0xFFFF && p != 100) v2_ail_seq_set_volume(g, h, (uint16_t)(p < 0 ? 0 : p > 100 ? 100 : p));
#else
    (void)g;
#endif
    return h;
}
uint16_t v2_ail_sfx_play(GameState& g, uint16_t ds_val, uint16_t ax_seq) {
    if (!g.eng.sound.booted) return 0xFFFF;
    if (rdw(g, 0x304) != 0) return 0xFFFF;          // eip 0x77BD SFX muted
    uint16_t sfx_seg = rdw(g, 0x2E6D);              // SFX XMID catalog segment
    uint16_t drv = rdw(g, DS_98E6_DRV);
    for (int16_t si = 8; si > 0; si -= 2) {
        uint16_t handle = rdw(g, (uint16_t)(si - 0x66F4));
        if (handle == 0xFFFF) {
            wrw(g, (uint16_t)(si - 0x66EA), ax_seq);            // eip 0x77D2
            return v2_ail_sfx_started(g, v2_ail_seq_start(g, ds_val, sfx_seg, ax_seq, (uint16_t)si));
        }
        uint16_t a[2] = { drv, handle };
        uint16_t status = sh_call(g.eng.sound, 0xAE, a, 2);      // eip 0x77EC status
        if (status == 1) continue;                              // eip 0x77F6 playing
        sh_call(g.eng.sound, 0x98, a, 2);                        // eip 0x7806 release
        wrw(g, (uint16_t)(si - 0x66EA), ax_seq);    // eip 0x7811
        return v2_ail_sfx_started(g, v2_ail_seq_start(g, ds_val, sfx_seg, ax_seq, (uint16_t)si));
    }
    return 0xFFFF;
}

// ---------------------------------------------------------------------------
// SFX stop by sequence — the shared slot-scan body of sub_1782a / sub_1787f
// (eip 0x783E-0x787A / 0x7895-0x78D1): every slot whose SEQ word matches goes
// through fnAB stop + fn98 release and BOTH slot words get cleared to FFFF.
// NOTE: unlike the sub_17912 loop there is NO [si-66F4]==FFFF guard here —
// the orig calls fnAB/fn98 even with a FFFF handle and always clears the seq
// word (divergence found by the headless audio-sym checker: shadow kept
// s=0x57 in a slot the real world had wiped). The handle is re-read from the
// slot before the fn98 push, exactly like orig eip 0x7859/0x78B0. The [304]
// mute gate stays with the caller mirrors (both orig sites test it before
// the scan).
// ---------------------------------------------------------------------------
void v2_ail_sfx_stop_seq(GameState& g, uint16_t ax_seq) {
    if (!g.eng.sound.booted) return;
    uint16_t drv = rdw(g, DS_98E6_DRV);
    for (int16_t si = 8; si > 0; si -= 2) {
        if (rdw(g, (uint16_t)(si - 0x66EA)) != ax_seq) continue;
        uint16_t a[2] = { drv, rdw(g, (uint16_t)(si - 0x66F4)) };
        sh_call(g.eng.sound, 0xAB, a, 2);                                // eip 0x7850 stop
        a[1] = rdw(g, (uint16_t)(si - 0x66F4));             // re-read (0x7859)
        sh_call(g.eng.sound, 0x98, a, 2);                                // eip 0x7861 release
        wrw(g, (uint16_t)(si - 0x66F4), 0xFFFF);
        wrw(g, (uint16_t)(si - 0x66EA), 0xFFFF);
    }
}

// ---------------------------------------------------------------------------
// music mute-stop — sub_108c8 loc_10959 (eip 0x961-0x97B): fnAB stop + fn98
// release on the music handle [990C], WITHOUT clearing the DS slot words
// (unlike the 17912/1782a bodies — the orig mute path leaves them; the next
// unmute start overwrites [990C] through the fn97 chain).
// ---------------------------------------------------------------------------
void v2_ail_music_mute_stop(GameState& g) {
    if (!g.eng.sound.booted) return;
    uint16_t a[2] = { rdw(g, DS_98E6_DRV), rdw(g, (uint16_t)(0 - 0x66F4)) };
    sh_call(g.eng.sound, 0xAB, a, 2);
    sh_call(g.eng.sound, 0x98, a, 2);
}

// ---------------------------------------------------------------------------
// REAL-world instance (default/verify mode): fed by the sub_1bec2 bridge in
// seg002 — the ORIGINAL m2c code runs every AIL chain (17561 init, 176bd
// starts, 17912/1782a/1787f stops, 108c8 mutes, 178f1 fades) and only the
// jump INTO the blob is redirected here. One flat mapping (paragraph 0 →
// the whole m2c DOS arena) makes the instance live in the game's actual
// memory: state blocks, XMID data, the bank and the cache buffer resolve
// exactly like on DOS, so the driver writes the real DS at the original
// addresses and the DS verify covers them.
// ---------------------------------------------------------------------------
static bool g_orig_inited = false;

int v2_ail_orig_enabled() {
#ifdef V2_ONLY
    return 0;                    // no m2c world in V2_ONLY builds
#else
    return v2_ail_native_on();
#endif
}

static int v2_ail_orig_lazy_init() {
    if (g_orig_inited) return 1;
    uint8_t* base = v2_m2c_arena();
    if (!base) { v2_log(Log::Ail, "V2-AIL-ORIG-FAIL: no m2c arena\n"); return 0; }
    const uint16_t ds_val = V2_SEG_DATA;
    uint8_t* rds = base + ((uint32_t)ds_val << 4);
    uint16_t blob_seg = ld16u_wrap(rds, DS_992C_SND);
    if (!blob_seg) { v2_log(Log::Ail, "V2-AIL-ORIG-FAIL: [992C]=0\n"); return 0; }
    uint8_t* blob = base + ((uint32_t)blob_seg << 4);
    uint16_t bank_seg = ld16u_wrap(rds, DS_2E6F_BANK);
    uint8_t* bank = base + ((uint32_t)bank_seg << 4);
    v2_ail_interp_use(1);
    // Full 64K copies into the code arenas — the exact chunk sizes are
    // irrelevant here: execution only ever reaches valid blob offsets, and
    // BANK_PARA sits above 640K so the copy is a mere placeholder (the real
    // bank is addressed through the flat DOS mapping below).
    v2_ail_interp_load(blob, 0x10000, bank, 0x10000);
    // The real instance is SILENT again: the audible path is the SINK
    // instance (audio thread, sample-clock ticks). Real+shadow are the
    // deterministic frame-tick verify pair — neither feeds the chip.
    v2_ail_interp_set_io(silent_out, silent_in);
    v2_ail_interp_set_callback(v2_ail_pit_callback);
    v2_ail_interp_map_segment(0, base, 0xA0000);                 // whole DOS arena
    // Run the blob AT its real segment: descriptor/config live in the
    // arena, so the orig init chain (LES bx,[98E8] with dx=cs) reads what
    // fn64/fn65 actually produced. With the fake DRV_PARA the descriptor far
    // ptr came back F000:00C7 → fn66 got zero IO base → silent OPL.
    v2_ail_interp_set_code_para(blob_seg);
    g_orig_inited = true;
    if (g_engine.sound.tick_hz <= 0.0) {
        // two ticks per refresh (v2_timing.h), as the game build above; the
        // descriptor's own rate is [desc+0x14] (120) + the stub's 5.
        uint16_t hz = v2_ail_interp_peek(ail::service_rate);   // [desc+0x14] of the descriptor at DDT, cs:00C7
        if (hz && hz != 0xFFFF) { g_engine.sound.tick_hz = v2_ail_tick_hz(); v2_nopl_set_tick_hz(g_engine.sound.tick_hz); }
    }
    v2_log(Log::Ail, "V2-AIL-ORIG: bridge instance up (blob seg=%04X ds=%04X)\n",
            blob_seg, ds_val);
    // Publish the sink build parameters — the audio thread constructs
    // the sink lazily from these on its first pump.
    v2_ail_sink_publish(base, blob_seg, bank_seg, ds_val);
#ifndef HEADLESS
    v2_mt32_publish(V2StateView(rds), ds_val, base, 0, 0xA0000, bank_seg, ld16u_wrap(rds, 0x2E6D), ld16u_wrap(rds, 0x2E6B));   // UX stage 11: the MT-32 world (the original's DS: a state that is that image)
#endif
    return 1;
}

// ---------------------------------------------------------------------------
// SINK — the audible instance. Design: v2_ail_orig_bridge duplicates
// every bridged call into a SPSC ring (game thread side). The audio callback
// (v2_nopl_mix → v2_ail_sink_pump) builds the instance on first use, drains
// the ring with a per-callback budget and runs fn67 ticks on the SAMPLE
// clock — i.e. the sink lives exactly like the single DOS driver instance
// (real-time INT8, immediate SFX), while the verify pair stays frame-based
// and silent. The sink writes its XMID state into a PRIVATE DS copy and its
// timbre cache into a PRIVATE buffer (map_front windows) — it can never
// touch the verified worlds.
// ---------------------------------------------------------------------------
struct SinkCall { uint16_t off; uint16_t argc; uint16_t args[10]; };
static const size_t SINK_RING = 2048;
static SinkCall g_sink_ring[SINK_RING];
static std::atomic<size_t> g_sink_wr{0}, g_sink_rd{0};

static std::atomic<uint8_t*> g_sink_base{nullptr};
static std::atomic<uint32_t> g_sink_params{0};   // blob_seg<<16 | ds_val
static std::atomic<uint16_t> g_sink_bank_seg{0};

void v2_ail_sink_publish(uint8_t* base, uint16_t blob_seg,
                                    uint16_t bank_seg, uint16_t ds_val) {
    g_sink_bank_seg.store(bank_seg, std::memory_order_relaxed);
    g_sink_params.store(((uint32_t)blob_seg << 16) | ds_val, std::memory_order_relaxed);
    g_sink_base.store(base, std::memory_order_release);
}

#ifndef HEADLESS   // a headless build has no audio device and no consumer (v2_ail_orig_bridge)
// Game-thread side: enqueue one bridged call for the sink. Drop-on-full is
// loud — a lost start/stop desyncs what the user HEARS (never the verify).
static void v2_ail_sink_note_call(uint16_t off, const uint16_t* args, int argc) {
    size_t wr = g_sink_wr.load(std::memory_order_relaxed);
    size_t nx = (wr + 1) & (SINK_RING - 1);
    if (nx == g_sink_rd.load(std::memory_order_acquire)) {
        static uint64_t drops = 0;
        ++drops;
        if ((drops & (drops - 1)) == 0)   // log at 1,2,4,8,...
            v2_log(Log::Ail, "V2-AIL-SINK: call ring FULL — %llu dropped\n",
                    (unsigned long long)drops);
        return;
    }
    SinkCall& c = g_sink_ring[wr];
    c.off = off;
    c.argc = (uint16_t)((argc > 10) ? 10 : argc);
    for (int i = 0; i < c.argc; i++) c.args[i] = args[i];
    g_sink_wr.store(nx, std::memory_order_release);
}
#endif

// --- everything below runs on the AUDIO thread only ------------------------
static bool     g_sink_built = false;
static uint8_t  g_sink_ds[0x10000];
static uint8_t  g_sink_cache[sizeof(V2SoundWorld::cache)];
static uint16_t g_sink_fn9a_off = 0;     // resolved after build for the cache hook
static uint64_t g_sink_ticks = 0;
static uint64_t g_sink_tick_base = 0;    // sample position of the sink build
uint64_t v2_ail_sink_ticks(void) { return g_sink_ticks; }   // UX stage 11: the MIDI lane's clock in the verify build (audio thread, like the tap)

static void v2_ail_sink_build(uint64_t pos) {
    uint8_t* base = g_sink_base.load(std::memory_order_acquire);
    if (!base) return;
    uint32_t bp = g_sink_params.load(std::memory_order_relaxed);
    uint16_t blob_seg = (uint16_t)(bp >> 16), ds_val = (uint16_t)bp;
    uint16_t bank_seg = g_sink_bank_seg.load(std::memory_order_relaxed);
    uint8_t* blob = base + ((uint32_t)blob_seg << 4);
    uint8_t* bank = base + ((uint32_t)bank_seg << 4);
    v2_ail_sinki_load(blob, 0x10000, bank, 0x10000);
    v2_ail_sinki_set_io(v2_nopl_sink_out, v2_nopl_sink_in);
    v2_ail_sinki_set_callback(v2_ail_pit_callback);
    // UX stage 11: the sink is what the user hears in this build — the MIDI
    // lane (SC-55 option / V2_MIDI_DUMP) observes its dispatcher, on this thread
    v2_ail_sinki_set_midi_tap(v2_midi_event);
    v2_midi_set_clock(v2_ail_sink_ticks);
    v2_ail_sinki_map(0, base, 0xA0000);                     // flat arena (reads)
    memcpy(g_sink_ds, base + ((uint32_t)ds_val << 4), 0x10000);
    v2_ail_sinki_map_front(ds_val, g_sink_ds, 0x10000);     // private XMID state
    g_sink_fn9a_off = v2_ail_sinki_fn_lookup(0x9A);
    g_sink_tick_base = pos;
    g_sink_ticks = 0;
    g_sink_built = true;
    v2_log(Log::Ail, "V2-AIL-SINK: up (blob=%04X ds=%04X bank=%04X)\n",
            blob_seg, ds_val, bank_seg);
}

void v2_ail_sink_pump(uint64_t pos) {
    if (!g_sink_built) {
        if (!g_sink_base.load(std::memory_order_acquire)) return;
        v2_ail_sink_build(pos);
        if (!g_sink_built) return;
    }
    // 1) drain bridged calls (budget: heavy fns — timbre loads — must not
    //    starve the sample generator; leftovers run next callback, ~6ms away)
    int budget = 8;
    size_t rd = g_sink_rd.load(std::memory_order_relaxed);
    while (budget-- > 0 && rd != g_sink_wr.load(std::memory_order_acquire)) {
        SinkCall& c = g_sink_ring[rd];
        // cache-alloc interception: the duplicated fn9A carries the REAL
        // heap segment; the sink must write its timbre cache privately.
        if (g_sink_fn9a_off && c.off == g_sink_fn9a_off && c.argc >= 3)
            v2_ail_sinki_map_front(c.args[2], g_sink_cache, sizeof(g_sink_cache));
        v2_ail_sinki_call(c.off, c.args, c.argc);
        rd = (rd + 1) & (SINK_RING - 1);
    }
    g_sink_rd.store(rd, std::memory_order_release);
    // 2) fn67 ticks on the sample clock (the DOS INT8): due by wall audio
    //    time since build; same catch-up cap semantics as the V2_ONLY pump.
    double hz = v2_nopl_get_tick_hz();
    if (hz <= 0.0) return;
    double spt = (double)v2_nopl_get_rate() / hz;
    uint64_t rel = (pos > g_sink_tick_base) ? pos - g_sink_tick_base : 0;
    uint64_t due = (uint64_t)((double)rel / spt);
    if (due > g_sink_ticks + 64) {
        uint64_t excess = due - g_sink_ticks - 64;
        g_sink_tick_base += (uint64_t)((double)excess * spt);
        due -= excess;
    }
    uint16_t off67 = v2_ail_sinki_fn_lookup(0x67);
    if (!off67) return;
    int guard = 0;
    uint16_t a[1] = { 0 };
    while (g_sink_ticks < due && guard++ < 96) {
        v2_ail_sinki_call(off67, a, 1);
        g_sink_ticks++;
    }
}

// The sub_1bec2 bridge: the m2c dispatcher resolved the handler offset via
// the ORIGINAL install/lookup code (sub_1c537/sub_1be8a walk real memory);
// we execute that handler on the real instance with the caller's stack
// words ([sp+4]=drv, [sp+6..]=args — same frame the blob would have seen).
// Returns ax; dx via v2_ail_orig_last_dx.
static uint16_t g_orig_dx = 0;
uint16_t v2_ail_orig_bridge(uint16_t handler_off,
                                       const uint16_t* args, int argc) {
    if (!v2_ail_orig_enabled()) return 0;
    v2_ail_interp_lock();
    if (!v2_ail_orig_lazy_init()) { v2_ail_interp_unlock(); return 0; }
    v2_ail_interp_use(1);
    v2_ailpar_note(1, handler_off);                 // call parity, real leg
    uint16_t ax = v2_ail_interp_call(handler_off, args, argc);
    g_orig_dx = v2_ail_interp_last_dx();
    v2_ail_interp_unlock();
    // Mirror the call into the audible sink (audio thread consumes).
    // HEADLESS has no audio device → no consumer: don't queue (the ring
    // would only fill up and spam drop warnings).
#ifndef HEADLESS
    {
      if (!v2_fntest_running) {
          v2_ail_sink_note_call(handler_off, args, argc);
          // UX stage 11: the MT-32 world takes the fn CODE — the handler offset is the FM blob's (its table, once)
          static uint16_t code_of[0x10000]; static bool code_of_init = false;
          if (!code_of_init) { for (int c = 0x60; c < 0xD0; c++) { uint16_t o = v2_ail_fn_lookup((uint16_t)c); if (o) code_of[o] = (uint16_t)c; } code_of_init = true; }
          if (code_of[handler_off]) v2_mt32_note_call(code_of[handler_off], args, argc, ax);
      } }
#endif
    return ax;
}
uint16_t v2_ail_orig_last_dx() { return g_orig_dx; }
uint16_t v2_ail_pit_cb_value(void) { return v2_ail_pit_callback(); }   // UX stage 11: the MT-32 instance's timer callback

// ---------------------------------------------------------------------------
// timer tick — the seg002 INT8 slot calls the blob's fn67 handler. Ticks BOTH
// live instances back-to-back under one lock: both worlds see the identical
// tick count between any pair of mirrored chain calls (in test mode the
// original stands while the port's clock steps: engine/watch.h,
// v2_watch_clock), which keeps their driver state byte-equal.
// Callers: the game thread's v2_nopl_pump in the frame mode; the audio thread
// (nopl_ticks_on_clock, under the driver lock already) in the game build's
// real-time mode — the trace statics below belong to whichever of the two
// ticks, never both at once.
// ---------------------------------------------------------------------------
void v2_ail_tick() {
    uint16_t a[1] = { 0 };
    // Stage 6.1 w3: window the FULL interpreter trace to one fn67 tick.
    // V2_AIL_TRACE_TICK=N (+V2_AIL_TRACE_TICKF=path) arms the per-step
    // register log for exactly the N-th tick of the shadow leg.
    {
        static long _tt = -2; static long _cnt = 0;
        if (_tt == -2) {
            const char* e = dbg::var("V2_AIL_TRACE_TICK");
            _tt = (e && *e) ? strtol(e, 0, 0) : -1;
            if (_tt >= 0) {
                const char* f = dbg::var("V2_AIL_TRACE_TICKF");
                char path[512];
                v2_ail_pctrace_full_f = fopen(f && *f ? f : dbg::dump_path(path, sizeof path, "ail_tick.trace"), "w");
            }
        }
        if (_tt >= 0) {
            v2_ail_pctrace_full_on = (_cnt == _tt) ? 1 : 0;
            _cnt++;
        }
    }
    if (g_engine.sound.booted) sh_call(g_engine.sound, 0x67, a, 1);   // parity noted inside
    {
        if (v2_ail_pctrace_full_on && v2_ail_pctrace_full_f)
            fflush(v2_ail_pctrace_full_f);
        v2_ail_pctrace_full_on = 0;
    }
    if (g_orig_inited) {
        v2_ail_interp_lock();
        v2_ail_interp_use(1);
        v2_ailpar_note(1, v2_ail_fn_lookup(0x67));  // real tick leg
        v2_ail_call_fn_code(0x67, a, 1);
        v2_ail_interp_unlock();
    }
}

int v2_ail_booted(const GameState& g) {
    const V2SoundWorld& w = g.eng.sound;
    return (w.booted || (w.audible && g_orig_inited)) ? 1 : 0;
}

// A world that is not the audible one: its ticks by its engine's frame counter — the frame mode's schedule
// (v2_nopl_pump: the accrual per frame-counter delta, not per call), on the world's own accumulator.
void v2_ail_pump(GameState& g) {
    V2SoundWorld& w = g.eng.sound;
    if (w.audible) { v2_nopl_pump(); return; }
    if (w.tick_hz <= 0.0) return;
    const int cur = g.eng.render_frame;
    if (w.tick_frame < 0) w.tick_frame = cur;
    if (cur != w.tick_frame) {
        w.tick_acc += (double)(cur - w.tick_frame) * w.tick_hz / 60.0;   // (v2_native_opl.cpp NOPL_FRAME_HZ)
        w.tick_frame = cur;
    }
    int guard = 0;
    const uint16_t a[1] = { 0 };
    while (w.tick_acc >= 1.0 && guard++ < 64) {
        w.tick_acc -= 1.0;
        if (w.booted) sh_call(w, 0x67, a, 1);
    }
}

// ---------------------------------------------------------------------------
// The check at a frame's top: AIL call parity + OPL stream parity.
// Called from v2_phase_frame_begin (the original stands at the frame's top, so
// both worlds' counters are quiescent). Any mismatch is a divergence: the same
// end of the run as a difference of the worlds in headless.
// ---------------------------------------------------------------------------
void v2_ail_parity_verify(int frame) {
#ifdef V2_ONLY
    (void)frame;    // single world — nothing to compare
#else
    if (v2_fntest_running) return;
    static bool boot_frame_skipped = false;
    if (!(g_engine.sound.booted && g_orig_inited)) {   // pre-boot frames: both silent
        // still reset so a lone early call can't linger into the booted era
        memset(g_ailpar, 0, sizeof(g_ailpar));
        g_oplhash[0] = g_oplhash[1] = 0x811C9DC5u;
        g_oplcnt[0] = g_oplcnt[1] = 0;
        return;
    }
    if (!boot_frame_skipped) {
        // The boot frame itself is legitimately asymmetric: the real world
        // boots through the FULL seg002 wrappers (install/describe with
        // their service query at blob off 27C8), while the shadow boot is
        // the exact 17561-TAIL model (fn calls only). Parity is a strict
        // per-frame contract from the first post-boot frame on.
        boot_frame_skipped = true;
        memset(g_ailpar, 0, sizeof(g_ailpar));
        g_oplhash[0] = g_oplhash[1] = 0x811C9DC5u;
        g_oplcnt[0] = g_oplcnt[1] = 0;
        return;
    }
    long bad = 0;
    for (int off = 0; off < AILPAR_SLOTS; off++) {
        if (g_ailpar[0][off] == g_ailpar[1][off]) continue;
        if (bad < 8)
            fprintf(stderr, "V2-AILPAR-DIVERGE[f%d]: off=%04X shadow=%u real=%u\n",
                    frame, off, g_ailpar[0][off], g_ailpar[1][off]);
        bad++;
    }
    bool oplbad = (g_oplhash[0] != g_oplhash[1]) || (g_oplcnt[0] != g_oplcnt[1]);
    if (oplbad)
        fprintf(stderr, "V2-OPLSTREAM-DIVERGE[f%d]: shadow=%08X/%u real=%08X/%u\n",
                frame, g_oplhash[0], g_oplcnt[0], g_oplhash[1], g_oplcnt[1]);
    if (bad || oplbad) {
#ifdef HEADLESS
        char buf[96];
        snprintf(buf, sizeof(buf), "ail parity: %ld call slots, opl %s", bad,
                 oplbad ? "hash/count mismatch" : "ok");
        headless_dump_divergence(bad ? "ail-call-parity" : "opl-stream", frame, buf);
#endif
    }
    memset(g_ailpar, 0, sizeof(g_ailpar));
    g_oplhash[0] = g_oplhash[1] = 0x811C9DC5u;
    g_oplcnt[0] = g_oplcnt[1] = 0;
#endif
}
