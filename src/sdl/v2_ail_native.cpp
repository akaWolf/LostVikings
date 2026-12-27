// Stage 6.1 w3: the NATIVE sequencer — a line-by-line port of SBPFM.ADV
// (assets_raw/ail_blob.lst is the source listing; every function carries
// its blob address and mirrors the instructions 1:1). The native state
// lives in this instance's own copy of the blob image (the driver keeps
// its variables inside its code segment), so interp-vs-native unit checks
// can byte-compare the whole data area.
//
// Increment 1 (leaf primitives, proven by the tick-120 window trace):
//   13A8  opl_write_operator(op_index, reg_base, val)                        — write_register in the source
//   13C4  opl_write_voice(voice_index, reg_base, val)                        — send_byte
//   13DE  shared OUT tail (port = cs:[0x645] + 2*bank, 6x/8x IN delays)      — do_update, falling into update_reg (13DF)
//   15E9  the cache index of a timbre (ah = bank, al = patch number) over the 0xC0 entries — index_timbre
//         (the increment took it for a search among sounding slots by channel and note: the two tables it
//         compares are timb_bank and timb_num)
//
// Self-test: V2_AILNAT_SELFTEST=1 (after the AIL boot) runs randomized
// unit sweeps of each ported function against the interpreter on an
// identical data image; any mismatch is fatal-loud. It stands in
// v2_ail_native_selftest.inc and is compiled in test mode only.
#include "v2_midi.h"        // UX stage 11: the MIDI lane (tap at midi_2629)
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include "v2_ail_driver.h"
#include "v2_ail_native.h"
#include "v2_ail_interp.h"
#include "v2_gamestate.h"
#include "engine/words.h"

using ST = ail::state_table;   // a sequence's state: [si].status of the source is so + ST::status

// ---------------------------------------------------------------------------
// Native instance state
// ---------------------------------------------------------------------------
// Far memory (timbre cache, sequence state) lives OUTSIDE the blob — the
// native port reaches it through a read hook (seg:off -> byte), far writes (the sequence state struct is game
// memory) through a write hook.
typedef uint8_t (*nat_far_rd_fn)(uint16_t seg, uint16_t off);
typedef void (*nat_far_wr_fn)(uint16_t seg, uint16_t off, uint8_t val);
// Built-in far resolver for the LIVE integration: paragraph ranges into
// host memory, the same shape as the interpreter's segment map. Explicit
// hooks (the unit judge) take precedence when installed.
// A range is host memory (ptr), or a game state (is_state): the game's DS — its bytes go through the state's
// accessors (the field that owns a byte, and the image where the state has one). The handle is kept by value.
struct NatSeg { uint16_t para; uint8_t* ptr; uint32_t size; bool is_state = false; V2StateView state{static_cast<uint8_t*>(nullptr)}; };

// One driver (v2_ail_native.h V2NatWorld): everything the port keeps for it. The functions of this file work on
// the instance in use — the game's own, unless another is selected around a call (v2_ailnat_use: the driver of
// a second engine of the process, v2_ail.cpp).
struct V2NatWorld {
    uint8_t  own[0x10000] = {};         // a buffer of its own, for an image that is loaded into the port (v2_ailnat_load: the self-test's)
    uint8_t* mem = own;                 // the blob's image (code+data; data is live): the game's own copy of it (v2_ailnat_attach)
    uint32_t size = 0;
    nat_out_fn out = nullptr;           // OUT capture for the unit judge, the real OPL feed, a silent chip
    nat_in_fn  in  = nullptr;
    nat_far_rd_fn far_rd = nullptr;
    nat_far_wr_fn far_wr = nullptr;
    NatSeg map[8]; int map_n = 0;
    // The blob records its own code segment (fn64 stores cs at device_name_s,
    // cs:0xD1, and returns the descriptor DDT as cs:0xC7). The native port carries that identity
    // as a configurable value so images stay byte-comparable with any executor.
    uint16_t self_seg = 0;
    uint16_t last_dx = 0;
};
static V2NatWorld g_nat_game;                // the game's driver
static V2NatWorld* g_natw = &g_nat_game;     // the instance in use
V2NatWorld* v2_ailnat_world_new() { return new V2NatWorld(); }
void v2_ailnat_world_delete(V2NatWorld* w) { delete w; }
V2NatWorld* v2_ailnat_use(V2NatWorld* w) { V2NatWorld* was = g_natw; g_natw = w ? w : &g_nat_game; return was; }

void v2_ailnat_set_io(nat_out_fn o, nat_in_fn i) { g_natw->out = o; g_natw->in = i; }

void v2_ailnat_attach(uint8_t* image, uint32_t size) {
    g_natw->mem = image;
    g_natw->size = size;
}
void v2_ailnat_load(const uint8_t* blob, uint32_t size) {
    if (size > sizeof(g_natw->own)) size = sizeof(g_natw->own);
    memcpy(g_natw->own, blob, size);
    v2_ailnat_attach(g_natw->own, size);
}
uint8_t* v2_ailnat_data() { return g_natw->mem; }
uint32_t v2_ailnat_size() { return g_natw->size; }

static inline uint8_t  rd8n(uint16_t off) { return g_natw->mem[off]; }
static inline uint16_t rd16n(uint16_t off) { return ld16u_wrap(g_natw->mem, off); }
static inline void     wr8n(uint16_t off, uint8_t v) { g_natw->mem[off] = v; }
static inline void     wr16n(uint16_t off, uint16_t v) { st16_wrap(g_natw->mem, off, v); }

// ---------------------------------------------------------------------------
// 13DF update_reg: write value CL to register BX — the OPL OUT every register write ends in. write_register
// and send_byte jump to it through do_update (13DE: pop bp, their frame dropped); the others call it.
//   dx = cs:[0x645]; dl += bh (adc dh,0) twice  -> port = base + 2*bank
//   OUT dx, reg(bl); 6x IN dx (bus settle)
//   OUT dx+1, val(cl); 8x IN dx
// The IN results are discarded by the blob — the native port keeps the IN
// calls (the sink models the status register) but ignores the value too.
// ---------------------------------------------------------------------------
static void nat_update_reg_13df(uint8_t reg_bl, uint8_t bank_bh, uint8_t val_cl) {
    uint16_t dx = rd16n(ail::ADDR_STAT);                    // mov dx, cs:[0x645]
    dx = (uint16_t)(dx + bank_bh);                 // add dl,bh; adc dh,0
    dx = (uint16_t)(dx + bank_bh);                 // add dl,bh; adc dh,0
    if (g_natw->out) g_natw->out(dx, reg_bl);          // mov al,bl; out dx,al
    for (int i = 0; i < 6; i++)                    // mov ah,6; in al,dx; dec ah; jne
        if (g_natw->in) (void)g_natw->in(dx);
    if (g_natw->out) g_natw->out((uint16_t)(dx + 1), val_cl); // inc dx; out dx,al(cl); dec dx
    for (int i = 0; i < ail::IOWVAL; i++)                    // mov ah,8; in al,dx; dec ah; jne
        if (g_natw->in) (void)g_natw->in(dx);
}

// ---------------------------------------------------------------------------
// 13A8: operator-register write.
//   bl = op_index (byte arg bp+6); bh = 0
//   ah = cs:[bx+0x58F]   (per-operator bank select 0/1)
//   bl = cs:[bx+0x56B] + reg_base (bp+8)   (per-operator register offset)
//   bh = ah; cl = val (bp+0xA)  -> 13DE
// ---------------------------------------------------------------------------
void v2_ailnat_write_register_13a8(uint8_t op_index, uint8_t reg_base, uint8_t val) {
    uint16_t bx = op_index;                        // mov bl,[bp+6]; mov bh,0
    uint8_t ah = rd8n((uint16_t)(bx + ail::op_array));     // mov ah, cs:[bx+0x58F]
    uint8_t bl = rd8n((uint16_t)(bx + ail::op_index));     // mov bl, cs:[bx+0x56B]
    bl = (uint8_t)(bl + reg_base);                 // add bl,[bp+8]
    nat_update_reg_13df(bl, ah, val);                // mov bh,ah; mov cl,[bp+0xA]; jmp 13DE
}

// ---------------------------------------------------------------------------
// 13C4: voice-register write.
//   bx = voice_index (word arg bp+6)
//   ah = cs:[bx+0x5C5]; bl = cs:[bx+0x5B3] + reg_base; cl = val -> 13DE
// ---------------------------------------------------------------------------
void v2_ailnat_send_byte_13c4(uint16_t voice_index, uint8_t reg_base, uint8_t val) {
    uint16_t bx = voice_index;                     // mov bx,[bp+6]
    uint8_t ah = rd8n((uint16_t)(bx + ail::voice_array));     // mov ah, cs:[bx+0x5C5]
    uint8_t bl = rd8n((uint16_t)(bx + ail::voice_num));     // mov bl, cs:[bx+0x5B3]
    bl = (uint8_t)(bl + reg_base);                 // add bl,[bp+8]
    nat_update_reg_13df(bl, ah, val);                // mov bh,ah; mov cl,[bp+0xA]; jmp 13DE
}

// ---------------------------------------------------------------------------
// 15E9 index_timbre: a global timbre's index in the cache, by (ah = bank, al = patch number).
//   for si = 0 .. 0xBF (MAX_TIMBS entries):
//     if (cs:[si+0xC4B] & 0x80) && cs:[si+0xACB]==ah && cs:[si+0xB8B]==al     timb_attribs bit 7: the entry is used
//         return si
//   return 0xFFFF                                                              the timbre is not loaded
// ---------------------------------------------------------------------------
uint16_t v2_ailnat_index_timbre_15e9(uint16_t ax) {
    uint8_t ah = (uint8_t)(ax >> 8), al = (uint8_t)ax;
    for (uint16_t si = 0; si < ail::MAX_TIMBS; si++) {       // mov si,0 / inc si / cmp si,0xC0; jb
        if (!(rd8n((uint16_t)(si + ail::timb_attribs)) & 0x80))    // test cs:[si+0xC4B],0x80; je next
            continue;
        if (rd8n((uint16_t)(si + ail::timb_bank)) != ah)        // cmp cs:[si+0xACB],ah; jne next
            continue;
        if (rd8n((uint16_t)(si + ail::timb_num)) == al)        // cmp cs:[si+0xB8B],al; je found
            return si;
    }
    return 0xFFFF;                                  // mov si,0xFFFF
}

// ---------------------------------------------------------------------------
// 1B7C: voice register updater — flush the dirty parameter groups of slot si
// to the chip. Listing: body 1B7C..1E33, group tails 1E44..2152.
//
// Shape (from the listing — NOT a loop): the dirty mask cs:[si+0xE49] is
// tested bit by bit in a one-shot chain 0x80,0x40,0x20,0x10,0x08,0x01
// (1D34..1D73); each serviced tail clears its bit and jumps back to the
// NEXT test. Four-operator slots (S_type cs:[si+0xDA9] == 3, OPL3_INST) run the chain
// twice: pass A on voice+3 with the MODIFIED layer (cs:0x108D..0x1208: operators 2 and 3) —
// its 0x01 group only clears the bit (2011 -> 214C) — then 1D76 restores
// the mask from [bp-0x12] and pass B runs on the voice with the timbre
// BASE layer (cs:0xE99..0x108C: operators 0 and 1). Two-operator slots (BNK_INST) run pass B
// only (1C83).
// ---------------------------------------------------------------------------
static void nat_upd_pass_1c8c(uint16_t si, int passA, uint8_t vel_scale);

// 2112: shared frequency tail — A0 = fnum lo, B0 = fnum hi | key/sustain
// image cs:[si+0xE71], B0 remembered in cs:[si+0xE5D], dirty bit cleared.
static void nat_freq_tail_2112(uint16_t si, uint16_t voice, uint16_t fw) {
    v2_ailnat_send_byte_13c4(voice, 0xA0, (uint8_t)fw);       // 2124
    uint8_t b0 = (uint8_t)((uint8_t)(fw >> 8) | rd8n((uint16_t)(si + ail::S_BLOCK))); // 212D
    wr8n((uint16_t)(si + ail::S_KBF_shadow), b0);                               // 2132
    v2_ailnat_send_byte_13c4(voice, 0xB0, b0);                // 2146
    wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) & (uint8_t)~ail::U_FREQ)); // 214C
}

void v2_ailnat_update_voice_1b7c(uint16_t si) {
    if (rd8n((uint16_t)(si + ail::S_voice)) == 0xFF)     // 1B88 cmp cs:[si+0xDBD],0xFF -> 1E2D
        return;
    uint8_t vel_scale = 0;                        // [bp-0x8] (dead unless bit 0x40 set)
    if (rd8n((uint16_t)(si + ail::S_update)) & ail::U_KSLTL) {    // 1B93
        uint16_t di = (uint16_t)(rd16n((uint16_t)(si + ail::S_channel)) & 0xF);
        // (channel volume * expression) rounded, then * note velocity, rounded
        uint16_t ax = (uint16_t)(rd8n((uint16_t)(di + ail::MIDI_vol)) *
                                 rd8n((uint16_t)(di + ail::MIDI_express)));   // 1BA8 mul
        ax = (uint16_t)(ax << 1);                 // shl ax,1
        uint8_t al = (uint8_t)(ax >> 8);          // mov al,ah
        al = (uint8_t)(al + (al >= 1 ? 1 : 0));   // cmp al,1; sbb al,0xFF
        ax = (uint16_t)(al * rd8n((uint16_t)(si + ail::S_velocity)));        // 1BB5 mul
        ax = (uint16_t)(ax << 1);
        al = (uint8_t)(ax >> 8);
        al = (uint8_t)(al + (al >= 1 ? 1 : 0));
        vel_scale = al;                           // 1BC2 mov [bp-0x8],al
    }
    int four_op = (rd8n((uint16_t)(si + ail::S_type)) == ail::OPL3_INST) ? 1 : 0;   // 1BC5..1BD3 [bp-0x10]: S_type == OPL3_INST

    // 1BD6..1C80: the 4-op connection image cs:0xD1C <-> OPL reg 0x104 (bank 1)
    {
        uint16_t di = (uint16_t)(rd16n((uint16_t)(si + ail::S_voice)) & 0xFF);
        uint8_t cl = rd8n(ail::conn_shadow);                 // 1BDF
        uint8_t dl = rd8n((uint16_t)(di + ail::conn_sel));// per-voice connection bit
        if (four_op) {                            // 1BE9 or ax,ax; je 1C07
            cl = (uint8_t)(cl | dl);              // 1BED
            if (cl != rd8n(ail::conn_shadow)) {              // 1BEF (equal -> 1C83)
                wr8n(ail::conn_shadow, cl);                  // 1BF9
                nat_update_reg_13df(0x04, 0x01, cl);// 1BFE bx=0x104; call 13DF
            }
        } else {
            cl = (uint8_t)(cl & (uint8_t)~dl);    // 1C07 not dl; and cl,dl
            if (cl != rd8n(ail::conn_shadow)) {              // 1C0B (equal -> 1C83)
                wr8n(ail::conn_shadow, cl);                  // 1C12
                nat_update_reg_13df(0x04, 0x01, cl);// 1C17 bx=0x104; call 13DF
                // 1C1E..1C80: choke the released pair voice of this 4-op set
                v2_ailnat_write_register_13a8(rd8n((uint16_t)(di + ail::alt_op_0)), 0x80, 0x0F);
                v2_ailnat_write_register_13a8(rd8n((uint16_t)(di + ail::alt_op_1)), 0x80, 0x0F);
                v2_ailnat_send_byte_13c4(rd8n((uint16_t)(di + ail::alt_voice)), 0xB0, 0x00);
            }
        }
    }
    // 1C83: [bp-0x10]!=0 -> pass A first; the pass itself restores the mask
    if (four_op) nat_upd_pass_1c8c(si, 1, vel_scale);
    nat_upd_pass_1c8c(si, 0, vel_scale);          // 1D8C pass B, 1D76 -> exit
}

// One chain pass. passA=1: snapshot 1C8C (voice+3, modified layer, mask saved
// to [bp-0x12] at 1D2C and restored at 1D84). passA=0: snapshot 1D8C.
static void nat_upd_pass_1c8c(uint16_t si, int passA, uint8_t vel_scale) {
    uint16_t si2 = (uint16_t)(si * 2);            // mov bx,si; [bx+si+..] word rows
    uint16_t voice = passA ? (uint16_t)(rd8n((uint16_t)(si + ail::S_voice)) + 3)   // 1C90..1C95
                           : (uint16_t)rd8n((uint16_t)(si + ail::S_voice));        // 1D90
    uint16_t op1 = rd8n((uint16_t)(voice + ail::op_0));                 // [bp-0x4]
    uint16_t op2 = rd8n((uint16_t)(voice + ail::op_1));                 // [bp-0x6]
    uint16_t w16_am  = rd16n((uint16_t)(si2 + (passA ? ail::S_m2_val : ail::S_m0_val)));  // [bp-0x16]
    uint16_t w18_am  = rd16n((uint16_t)(si2 + (passA ? ail::S_m3_val : ail::S_m1_val)));  // [bp-0x18]
    uint8_t  b1A_fl  = rd8n((uint16_t)(si + (passA ? ail::S_AVEKM_2 : ail::S_AVEKM_0)));    // [bp-0x1A]
    uint8_t  b1C_fl  = rd8n((uint16_t)(si + (passA ? ail::S_AVEKM_3 : ail::S_AVEKM_1)));    // [bp-0x1C]
    uint16_t w1E_tl  = rd16n((uint16_t)(si2 + (passA ? ail::S_v2_val : ail::S_v0_val)));  // [bp-0x1E]
    uint16_t w20_tl  = rd16n((uint16_t)(si2 + (passA ? ail::S_v3_val : ail::S_v1_val)));  // [bp-0x20]
    uint8_t  b22_ksl = rd8n((uint16_t)(si + (passA ? ail::S_KSLTL_2 : ail::S_KSLTL_0)));    // [bp-0x22]
    uint8_t  b24_ksl = rd8n((uint16_t)(si + (passA ? ail::S_KSLTL_3 : ail::S_KSLTL_1)));    // [bp-0x24]
    uint8_t  b26_ad  = rd8n((uint16_t)(si + (passA ? ail::S_AD_2 : ail::S_AD_0)));    // [bp-0x26]
    uint8_t  b28_ad  = rd8n((uint16_t)(si + (passA ? ail::S_AD_3 : ail::S_AD_1)));    // [bp-0x28]
    uint8_t  b2A_sr  = rd8n((uint16_t)(si + (passA ? ail::S_SR_2 : ail::S_SR_0)));    // [bp-0x2A]
    uint8_t  b2C_sr  = rd8n((uint16_t)(si + (passA ? ail::S_SR_3 : ail::S_SR_1)));    // [bp-0x2C]
    uint16_t w30_fb  = passA ? 0 : rd16n((uint16_t)(si2 + ail::S_fb_val));         // [bp-0x30]
    uint16_t w2E_ws  = rd16n((uint16_t)(si2 + (passA ? ail::S_ws_val_2 : ail::S_ws_val)));  // [bp-0x2E]
    uint8_t  b32_st  = passA ? (uint8_t)(rd8n((uint16_t)(si + ail::S_FBC)) >> 1) // 1D1A shr al,1
                             : rd8n((uint16_t)(si + ail::S_FBC));                // [bp-0x32]
    uint8_t  b14_vf  = rd8n((uint16_t)(si + (passA ? ail::S_scale_23 : ail::S_scale_01)));    // [bp-0x14]
    uint8_t saved_mask = 0;
    if (passA) saved_mask = rd8n((uint16_t)(si + ail::S_update));           // 1D2C [bp-0x12]

    // ---- 1D34: the one-shot dirty chain (each test re-reads the mask) ----
    if (rd8n((uint16_t)(si + ail::S_update)) & ail::U_AVEKM) {    // -> 1E44: reg 0x20 pair
        uint16_t di = (uint16_t)(rd16n((uint16_t)(si + ail::S_channel)) & 0xF);
        // 1E4C..1E58: tremolo gate — SIGNED compare (jge) of the channel ctl
        uint16_t trem = ((int8_t)rd8n((uint16_t)(di + ail::MIDI_mod)) >= 0x40) ? 0x40 : 0x00;
        uint8_t v1 = (uint8_t)((uint8_t)((uint16_t)(w16_am >> 4) >> 8) | trem | b1A_fl);
        v2_ailnat_write_register_13a8((uint8_t)op1, 0x20, v1);        // 1E78
        uint8_t v2 = (uint8_t)((uint8_t)((uint16_t)(w18_am >> 4) >> 8) | trem | b1C_fl);
        v2_ailnat_write_register_13a8((uint8_t)op2, 0x20, v2);        // 1E9B
        wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) & (uint8_t)~ail::U_AVEKM));
    }                                             // 1EA7 jmp 1D3F (next test)
    if (rd8n((uint16_t)(si + ail::S_update)) & ail::U_KSLTL) {    // -> 1EAA: reg 0x40 pair (TL)
        uint8_t bl = (uint8_t)((uint16_t)(w1E_tl >> 2) >> 8);       // shr bx,2; mov bl,bh
        if (b14_vf & 0x1)                          // 1EB3: velocity-scaled op1
            bl = (uint8_t)((uint16_t)(bl * vel_scale) / 0x7F);      // mul [bp-8]; div 0x7F
        bl = (uint8_t)((uint8_t)~bl & 0x3F);       // 1EC4 not bl; and bl,0x3F
        bl = (uint8_t)(bl | b22_ksl);              // or bl,[bp-0x22]
        v2_ailnat_write_register_13a8((uint8_t)op1, 0x40, bl);        // 1EDB
        uint8_t b2 = (uint8_t)((uint16_t)(w20_tl >> 2) >> 8);
        if (b14_vf & 0x2)
            b2 = (uint8_t)((uint16_t)(b2 * vel_scale) / 0x7F);
        b2 = (uint8_t)((uint8_t)~b2 & 0x3F);
        b2 = (uint8_t)(b2 | b24_ksl);
        v2_ailnat_write_register_13a8((uint8_t)op2, 0x40, b2);        // 1F12
        wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) & (uint8_t)~ail::U_KSLTL));
    }                                             // 1F1E jmp 1D4A
    if (rd8n((uint16_t)(si + ail::S_update)) & ail::U_ADSR) {    // -> 1F21: regs 0x60/0x80 (AD/SR)
        v2_ailnat_write_register_13a8((uint8_t)op1, 0x60, b26_ad);    // 1F33
        v2_ailnat_write_register_13a8((uint8_t)op2, 0x60, b28_ad);    // 1F4B
        v2_ailnat_write_register_13a8((uint8_t)op1, 0x80, b2A_sr);    // 1F63
        v2_ailnat_write_register_13a8((uint8_t)op2, 0x80, b2C_sr);    // 1F7B
        wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) & (uint8_t)~ail::U_ADSR));
    }                                             // 1F87 jmp 1D55
    if (rd8n((uint16_t)(si + ail::S_update)) & ail::U_WS) {    // -> 1F8A: reg 0xE0 pair (waveform)
        v2_ailnat_write_register_13a8((uint8_t)op2, 0xE0, (uint8_t)w2E_ws);        // lo -> op2
        v2_ailnat_write_register_13a8((uint8_t)op1, 0xE0, (uint8_t)(w2E_ws >> 8)); // hi -> op1
        wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) & (uint8_t)~ail::U_WS));
    }                                             // 1FC0 jmp 1D60
    if (rd8n((uint16_t)(si + ail::S_update)) & ail::U_FBC) {    // -> 1FC3: reg 0xC0 (fb/conn + pan)
        uint8_t al = (uint8_t)((uint8_t)((uint16_t)(w30_fb >> 4) >> 8) & 0x0E);
        al = (uint8_t)(al | (uint8_t)(b32_st & 0x1) | 0x30);        // conn bit + both LR bits
        uint16_t di = (uint16_t)(rd16n((uint16_t)(si + ail::S_channel)) & 0xF);
        uint8_t pan = rd8n((uint16_t)(di + ail::MIDI_pan));                // channel pan ctl
        if (pan <= 0x1B)      al = (uint8_t)(al & 0xEF);            // 1FF1 clear bit 4
        else if (pan >= 0x64) al = (uint8_t)(al & 0xDF);            // 1FED clear bit 5
        v2_ailnat_send_byte_13c4(voice, 0xC0, al);            // 2002
        wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) & (uint8_t)~ail::U_FBC));
    }                                             // 200E jmp 1D6B
    if (rd8n((uint16_t)(si + ail::S_update)) & ail::U_FREQ) {    // -> 2011: frequency / key state
        if (passA) {                              // 2011 cmp [bp-0x10],1 -> 214C
            wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) & (uint8_t)~ail::U_FREQ));
        } else if (rd8n((uint16_t)(si + ail::S_type)) == ail::TV_EFFECT) {   // 201A..2023 -> 2104
            // held-slot form: fnum word straight from the slot row
            nat_freq_tail_2112(si, voice,
                (uint16_t)(rd16n((uint16_t)(si2 + ail::S_f_val)) >> 6));  // 2106..210F
        } else if (!(rd8n((uint16_t)(si + ail::S_BLOCK)) & 0x20)) {  // 2026: key-off
            uint8_t b0 = (uint8_t)(rd8n((uint16_t)(si + ail::S_KBF_shadow)) & 0xDF);
            v2_ailnat_send_byte_13c4(voice, 0xB0, b0);  // 2044 (0xE5D NOT updated)
            wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) & (uint8_t)~ail::U_FREQ));
        } else {                                  // 204D..20FF: pitch computation
            uint16_t ch = rd8n((uint16_t)(si + ail::S_channel));       // 204D byte form! bh=0
            int16_t ax = (int16_t)(uint16_t)(((uint16_t)rd8n((uint16_t)(ch + ail::MIDI_pitch_h)) << 7)
                                             | rd8n((uint16_t)(ch + ail::MIDI_pitch_l)));
            ax = (int16_t)(ax - 0x2000);          // pitch wheel, centre 0x2000
            ax = (int16_t)(ax >> 5);              // sar ax,5
            ax = (int16_t)(ax * 12);              // imul cx(12)
            int16_t note = (int16_t)rd8n((uint16_t)(si + ail::S_note));          // bl; bh=0
            note = (int16_t)(note + (int8_t)rd8n((uint16_t)(si + ail::S_transpose))); // cbw; add bx,ax
            note = (int16_t)(note - 0x18);        // 2086
            do { note = (int16_t)(note + 0x0C); } while (note < 0);     // 2089 octave-up
            note = (int16_t)(note + 0x0C);        // 2091
            do { note = (int16_t)(note - 0x0C); } while (note > 0x5F);  // 2094 octave-down
            ax = (int16_t)((uint16_t)ax + ((uint16_t)(note & 0xFF) << 8)); // 209C add ah,bl
            ax = (int16_t)(ax + 8);               // rounding
            ax = (int16_t)(ax >> 4);              // sar ax,4
            ax = (int16_t)(ax - 0xC0);            // 20A6
            do { ax = (int16_t)(ax + 0xC0); } while (ax < 0);           // 20A9
            ax = (int16_t)(ax + 0xC0);            // 20B1
            do { ax = (int16_t)(ax - 0xC0); } while (ax > 0x5FF);       // 20B4
            uint16_t din = (uint16_t)((uint16_t)ax >> 4);       // 20BC shr di,4 (logical)
            uint16_t oct = rd8n((uint16_t)(din + ail::note_halftone));       // octave LUT
            uint16_t fidx = (uint16_t)((uint16_t)(oct << 5)
                                       + (((uint16_t)ax << 1) & 0x1F)); // 20CE..20D8
            uint16_t fn = rd16n((uint16_t)(fidx + ail::freq_table));      // fnum LUT (signed word)
            uint8_t blk = (uint8_t)(rd8n((uint16_t)(din + ail::note_octave)) - 1); // block LUT; dec bl
            if ((int16_t)fn < 0) blk = (uint8_t)(blk + 1);      // 20E8 or ax,ax; jge
            if ((int8_t)blk < 0) {                              // 20EE or bl,bl; jge
                blk = (uint8_t)(blk + 1);
                fn = (uint16_t)((int16_t)fn >> 1);              // 20F4 sar ax,1
            }
            blk = (uint8_t)(blk << 2);            // 20F6 shl bl,1 x2
            nat_freq_tail_2112(si, voice,
                (uint16_t)((fn & 0x03FF) | ((uint16_t)blk << 8))); // 20FA and ah,3; or ah,bl
        }
    }                                             // -> 1D76
    if (passA)                                    // 1D7F..1D87: [bp-0x10]=0,
        wr8n((uint16_t)(si + ail::S_update), saved_mask); // restore the mask for pass B
}

// ---------------------------------------------------------------------------
// 1B11: voice release — key the slot off, free its voice and bookkeeping.
// ---------------------------------------------------------------------------
void v2_ailnat_release_voice_1b11(uint16_t si) {
    if (rd8n((uint16_t)(si + ail::S_voice)) == 0xFF)     // 1B1A -> 1B77
        return;
    wr8n((uint16_t)(si + ail::S_BLOCK), (uint8_t)(rd8n((uint16_t)(si + ail::S_BLOCK)) & 0xDF)); // key off
    wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) | ail::U_FREQ)); // freq group
    v2_ailnat_update_voice_1b7c(si);              // 1B30 -> B0 key-off write
    uint16_t ch = rd8n((uint16_t)(si + ail::S_channel));   // 1B36 bh=0; mov bl,..
    wr8n((uint16_t)(ch + ail::MIDI_voices), (uint8_t)(rd8n((uint16_t)(ch + ail::MIDI_voices)) - 1));
    uint16_t v = rd8n((uint16_t)(si + ail::S_voice));    // 1B42
    if (rd8n((uint16_t)(si + ail::S_type)) == ail::OPL3_INST)        // a four-operator slot: free the pair mark
        wr8n((uint16_t)(v + (ail::V_channel + 3)), 0xFF);
    wr8n((uint16_t)(v + ail::V_channel), 0xFF);           // free the voice
    wr8n((uint16_t)(si + ail::S_voice), 0xFF);
    uint8_t m = rd8n((uint16_t)(si + ail::S_type));     // 1B61..1B6F
    if (m == ail::OPL3_INST || m == ail::BNK_INST)
        wr8n((uint16_t)(si + ail::S_status), ail::FREE);          // slot goes inactive
}

// ---------------------------------------------------------------------------
// 2155: voice steal — score the active slots, then move voices from the
// lowest-scored voiced slots to the highest-scored voiceless one.
// NOTE (from the listing): the victim locals [bp-0x4]/[bp-0x6]/[bp-0x8] are
// UNINITIALIZED stack words in the original; every judged domain must make
// the selection loop assign them before use (>=1 active voiced slot, and a
// 4-op-capable one when a four-operator requester exists).
// ---------------------------------------------------------------------------
void v2_ailnat_update_priority_2155(void) {
    uint16_t count = 0;                           // [bp-0x2]
    // ---- 2163..21A4: effective score per active slot -> cs:[si*2+0x135B]
    for (uint16_t si = 0; si < ail::NUM_SLOTS; si++) {
        if (rd8n((uint16_t)(si + ail::S_status)) == ail::FREE) continue;
        count = (uint16_t)(count + 1);
        uint16_t di = (uint16_t)(rd16n((uint16_t)(si + ail::S_channel)) & 0xF);
        uint16_t ax = 0xFFFF;
        if ((int8_t)rd8n((uint16_t)(di + ail::MIDI_vprot)) < 0x40)     // signed (jge)
            ax = rd16n((uint16_t)(si * 2 + ail::S_p_val));           // slot priority word
        uint16_t cx = rd8n((uint16_t)(di + ail::MIDI_voices));          // channel voice count
        ax = (ax >= cx) ? (uint16_t)(ax - cx) : 0;            // sub; jae / ax=0
        wr16n((uint16_t)(si * 2 + ail::S_V_priority), ax);
    }
    for (;;) {
        // ---- 21A6..21F6: pick requester (max score, voiceless) and victims
        uint16_t ax = 0, dx = 0xFFFF, cx = 0xFFFF;
        uint16_t req_si = 0, victim_si = 0, victim4_si = 0;   // [bp-6]/[bp-4]/[bp-8]
        for (uint16_t si = 0; si < ail::NUM_SLOTS; si++) {
            if (rd8n((uint16_t)(si + ail::S_status)) == ail::FREE) continue;
            uint16_t di = rd16n((uint16_t)(si * 2 + ail::S_V_priority));
            uint8_t bl = rd8n((uint16_t)(si + ail::S_voice));
            if (bl == 0xFF) {                     // voiceless: track the max
                if (di >= ax) { ax = di; req_si = si; }       // jb skips
                continue;
            }
            if (rd8n((uint16_t)(bl + ail::op4_base)) != 0             // 4-op capable voice
                && di <= cx) { cx = di; victim4_si = si; }    // ja skips
            if (di <= dx) { dx = di; victim_si = si; }        // ja skips
        }
        // ---- 21F8..2204: stop conditions
        if (ax < dx) return;                      // cmp ax,dx; jae — else exit
        if (ax == 0) return;
        // ---- 2207..2243: a four-operator requester steals a 4-op-capable voice
        uint16_t si = victim_si;
        uint16_t bx = req_si;
        if (rd8n((uint16_t)(bx + ail::S_type)) == ail::OPL3_INST) {
            si = victim4_si;
            if (rd8n((uint16_t)(si + ail::S_type)) != ail::OPL3_INST) {
                // a two-operator victim on a 4-op voice: also release the slot that
                // holds the mate voice cs:[si+0x5E9] (slot-indexed, as listed)
                uint8_t al = rd8n((uint16_t)(si + ail::alt_voice));
                for (uint16_t di = 0; di < ail::NUM_SLOTS; di++) {
                    if (rd8n((uint16_t)(di + ail::S_status)) == ail::FREE) continue;
                    if (rd8n((uint16_t)(di + ail::S_voice)) != al) continue;
                    v2_ailnat_release_voice_1b11(di);         // 223F
                    break;                        // je 2245 after the call
                }
            }
        }
        // ---- 2245..2287: move the voice to the requester and re-key it
        uint16_t v = rd8n((uint16_t)(si + ail::S_voice));            // bh=0
        v2_ailnat_release_voice_1b11(si);         // 224F
        si = req_si;                              // 2256
        wr8n((uint16_t)(si + ail::S_voice), (uint8_t)v);
        uint16_t ch = rd8n((uint16_t)(si + ail::S_channel));           // mov bl,..
        wr8n((uint16_t)(ch + ail::MIDI_voices), (uint8_t)(rd8n((uint16_t)(ch + ail::MIDI_voices)) + 1));
        wr8n((uint16_t)(v + ail::V_channel), (uint8_t)ch);
        if (rd8n((uint16_t)(si + ail::S_type)) == ail::OPL3_INST)                // pair mark of a four-operator slot
            wr8n((uint16_t)(v + (ail::V_channel + 3)), (uint8_t)ch);
        wr8n((uint16_t)(si + ail::S_update), ail::U_ALL_REGS);       // all dirty groups but 0x04|0x02
        v2_ailnat_update_voice_1b7c(si);
        count = (uint16_t)(count - 1);            // 228A dec; je exit; loop 21A6
        if (count == 0) return;
    }
}

// ---------------------------------------------------------------------------
// 1A5A: voice assign (note-on) — round-robin allocation; two-operator slots scan
// the 18-voice ring (cursor cs:0xD18), four-operator ones the 6-entry 4-op map
// cs:[0x631] (cursor cs:0xD1A) requiring voice AND pair (+3) free. On a full
// ring the steal path 2155 runs instead.
// ---------------------------------------------------------------------------
void v2_ailnat_assign_voice_1a5a(uint16_t si) {
    uint16_t bx;
    if (rd8n((uint16_t)(si + ail::S_type)) != ail::OPL3_INST) {      // 1A63
        uint16_t dx = 0;
        bx = rd16n(ail::rover_2op);                        // the two-operator ring cursor
        for (;; dx++) {
            if (dx == 0x12) { v2_ailnat_update_priority_2155(); return; }   // 1AB8
            bx = (uint16_t)(bx + 1);
            if (bx == 0x12) bx = 0;
            wr16n(ail::rover_2op, bx);
            if (rd8n((uint16_t)(bx + ail::V_channel)) == 0xFF) break;     // free voice
        }
    } else {                                      // 1AC1: a four-operator slot
        uint16_t dx = 0;
        uint16_t di = rd16n(ail::rover_4op);               // the four-operator map cursor
        for (;; dx++) {
            if (dx == 0x6) { v2_ailnat_update_priority_2155(); return; }    // -> 1AB8
            di = (uint16_t)(di + 1);
            if (di == 0x6) di = 0;
            wr16n(ail::rover_4op, di);
            bx = rd8n((uint16_t)(di + ail::op4_voice));    // mapped 4-op voice (bh=0)
            if (rd8n((uint16_t)(bx + ail::V_channel)) != 0xFF) continue;
            if (rd8n((uint16_t)(bx + (ail::V_channel + 3))) != 0xFF) continue;  // pair busy
            break;
        }
        wr8n((uint16_t)(si + ail::S_voice), (uint8_t)bx);
        uint16_t ch = rd8n((uint16_t)(si + ail::S_channel));
        wr8n((uint16_t)(ch + ail::MIDI_voices), (uint8_t)(rd8n((uint16_t)(ch + ail::MIDI_voices)) + 1));
        wr8n((uint16_t)(bx + ail::V_channel), (uint8_t)ch);
        wr8n((uint16_t)(bx + (ail::V_channel + 3)), (uint8_t)ch);               // 1B0A pair mark
        wr8n((uint16_t)(si + ail::S_update), ail::U_ALL_REGS);       // 1AA5 (shared tail)
        v2_ailnat_update_voice_1b7c(si);
        return;
    }
    wr8n((uint16_t)(si + ail::S_voice), (uint8_t)bx);    // 1A8F the two-operator tail
    uint16_t ch = rd8n((uint16_t)(si + ail::S_channel));   // mov bl,..
    wr8n((uint16_t)(ch + ail::MIDI_voices), (uint8_t)(rd8n((uint16_t)(ch + ail::MIDI_voices)) + 1));
    wr8n((uint16_t)(bx + ail::V_channel), (uint8_t)ch);
    wr8n((uint16_t)(si + ail::S_update), ail::U_ALL_REGS);           // 1AA5
    v2_ailnat_update_voice_1b7c(si);
}

// ---------------------------------------------------------------------------
// Far memory (timbre cache, sequence state): the instance's hooks and its map (V2NatWorld above).
// ---------------------------------------------------------------------------
void v2_ailnat_set_far_read(nat_far_rd_fn f) { g_natw->far_rd = f; }

void v2_ailnat_map_segment(uint16_t para, uint8_t* ptr, uint32_t size) {
    for (int i = 0; i < g_natw->map_n; i++)
        if (g_natw->map[i].para == para) { g_natw->map[i] = { para, ptr, size }; return; }   // the paragraph is mapped anew
    if (g_natw->map_n < 8) g_natw->map[g_natw->map_n++] = { para, ptr, size };
}
void v2_ailnat_map_state(uint16_t para, const V2StateView& st) {
    if (g_natw->map_n < 8) g_natw->map[g_natw->map_n++] = { para, nullptr, 0x10000u, true, st };
}
// the host byte at a far address — or, inside a range that is a game state, null with *st that state and *at
// the offset in its DS
static uint8_t* nat_map_mem(uint16_t seg, uint16_t off, const V2StateView** st, uint16_t* at) {
    NatSeg* const map = g_natw->map;
    for (int i = 0; i < g_natw->map_n; i++) {
        uint32_t d = (uint32_t)(uint16_t)(seg - map[i].para) << 4;
        if (seg >= map[i].para && d + off < map[i].size) {
            if (map[i].is_state) { *st = &map[i].state; *at = (uint16_t)(d + off); return nullptr; }
            return map[i].ptr + d + off;
        }
    }
    return nullptr;
}
static inline uint8_t  fr8(uint16_t seg, uint16_t off) {
    if (g_natw->far_rd) return g_natw->far_rd(seg, off);
    const V2StateView* st = nullptr; uint16_t at = 0;
    uint8_t* p = nat_map_mem(seg, off, &st, &at);
    if (st) return st->byte(at);
    return p ? *p : 0;
}
static inline uint16_t fr16(uint16_t seg, uint16_t off) {
    return (uint16_t)(fr8(seg, off) | (fr8(seg, (uint16_t)(off + 1)) << 8));
}

// Far writes (the sequence state struct is game memory).
void v2_ailnat_set_far_write(nat_far_wr_fn f) { g_natw->far_wr = f; }
static inline void fw8(uint16_t seg, uint16_t off, uint8_t v) {
    if (g_natw->far_wr) { g_natw->far_wr(seg, off, v); return; }
    const V2StateView* st = nullptr; uint16_t at = 0;
    uint8_t* p = nat_map_mem(seg, off, &st, &at);
    // A far store into the game's DS goes through the state, exactly like the interpreter's wr8: the field that
    // owns the byte, and the image where the state has one. (stage-4 bridge: the range was the image and a store
    // into the bound image was mirrored into the evac carrier by its address.)
    if (st) V2StateView(*st).byte(at, v);
    else if (p) *p = v;
}
static inline void fw16(uint16_t seg, uint16_t off, uint16_t v) {
    fw8(seg, off, (uint8_t)v); fw8(seg, (uint16_t)(off + 1), (uint8_t)(v >> 8));
}

// ---------------------------------------------------------------------------
// 2477: note-off scan — every active slot holding (channel, note).
// ---------------------------------------------------------------------------
void v2_ailnat_note_off_2477(uint16_t ch, uint16_t note) {
    uint8_t al = (uint8_t)note;                   // 2480 mov al,[bp+8]
    uint8_t bl = (uint8_t)ch;                     // 2483 mov bl,[bp+6]
    for (uint16_t si = 0; si < ail::NUM_SLOTS; si++) {      // 2486 inc si; cmp 0x14
        if (rd8n((uint16_t)(si + ail::S_status)) != ail::KEYON) continue;
        if (rd8n((uint16_t)(si + ail::S_keynum)) != al) continue;
        if (rd8n((uint16_t)(si + ail::S_channel)) != bl) continue;
        // 24A2 bh=0 — sustain pedal check is SIGNED (jge)
        if ((int8_t)rd8n((uint16_t)(bl + ail::MIDI_sus)) >= 0x40) {
            wr8n((uint16_t)(si + ail::S_sustain), 1);      // 24D7 held by the pedal
        } else if (rd8n((uint16_t)(si + ail::S_type)) == ail::OPL3_INST ||
                   rd8n((uint16_t)(si + ail::S_type)) == ail::BNK_INST) {   // 24AC/24B4
            v2_ailnat_release_voice_1b11(si);     // 24BE
            wr8n((uint16_t)(si + ail::S_status), ail::FREE);
        } else {
            wr16n((uint16_t)(si * 2 + ail::S_duration), 1); // 24CE release-pending
        }
    }
}

// ---------------------------------------------------------------------------
// 25EE: sustain-pedal release — key off every pedal-held slot of the channel.
// (The listing passes the channel BOTH on the stack and in DI — the 2477 call
// pushes the caller's DI, which every call site loads with the channel.)
// ---------------------------------------------------------------------------
void v2_ailnat_release_sustain_25ee(uint16_t ch) {
    for (uint16_t si = 0; si < ail::NUM_SLOTS; si++) {
        if (rd8n((uint16_t)(si + ail::S_status)) == ail::FREE) continue;
        if (rd8n((uint16_t)(si + ail::S_channel)) != (uint8_t)ch) continue;   // 2602
        if (rd8n((uint16_t)(si + ail::S_sustain)) == 0) continue;             // 2609
        // 2611 push WORD cs:[si+0xDE5]; push di -> 2477(di, note word)
        v2_ailnat_note_off_2477(ch, rd16n((uint16_t)(si + ail::S_note)));
    }
}

// ---------------------------------------------------------------------------
// 2384 (BNK_phase): the slot's parameters from a two-operator timbre — map the far timbre
// record (BNK) into the BASE parameter layer (cs:0xE99..0x108C rows) of slot si.
// ---------------------------------------------------------------------------
void v2_ailnat_bnk_phase_2384(uint16_t si) {
    uint16_t bx = (uint16_t)(si * 2);             // 238D shl bx,1
    uint16_t di = rd16n((uint16_t)(bx + ail::S_timbre_off));  // timbre far ptr (per slot)
    uint16_t sg = rd16n((uint16_t)(bx + ail::S_timbre_seg));
    wr8n((uint16_t)(si + ail::S_BLOCK), 0x20);           // 239B set KON, clear the BLOCK mask
    wr8n((uint16_t)(si + ail::S_type), ail::BNK_INST);           // S_type = BNK_INST
    wr16n((uint16_t)(bx + ail::S_duration), 0xFFFF);        // 23A7 release-pending off
    wr16n((uint16_t)(bx + ail::S_p_val), 0x7FFF);        // 23AE priority word
    uint8_t t8 = fr8(sg, (uint16_t)(di + ail::BNK::B_fb_c));   // 23B7 ah=[di+8]
    wr8n((uint16_t)(si + ail::S_FBC), (uint8_t)(t8 & 0x1));               // conn bit
    wr16n((uint16_t)(bx + ail::S_fb_val), (uint16_t)((uint16_t)(t8 << 8) << 4)); // fb/conn word
    uint8_t k1 = fr8(sg, (uint16_t)(di + ail::BNK::B_mod_KSLTL));   // 23CF op1 KSL/TL
    wr8n((uint16_t)(si + ail::S_KSLTL_0), (uint8_t)(k1 & 0xC0));
    wr16n((uint16_t)(bx + ail::S_v0_val),
          (uint16_t)((uint16_t)((uint8_t)(~k1 & 0x3F) << 8) << 2));  // 23E1 shl x2
    uint8_t k2 = fr8(sg, (uint16_t)(di + ail::BNK::B_car_KSLTL));   // 23EC op2 KSL/TL
    wr8n((uint16_t)(si + ail::S_KSLTL_1), (uint8_t)(k2 & 0xC0));
    wr16n((uint16_t)(bx + ail::S_v1_val),
          (uint16_t)((uint16_t)((uint8_t)(~k2 & 0x3F) << 8) << 2));
    uint8_t m1 = fr8(sg, (uint16_t)(di + ail::BNK::B_mod_AVEKM));   // 2407 op1 AM/VIB/mult
    wr8n((uint16_t)(si + ail::S_AVEKM_0), (uint8_t)(m1 & 0xF0));
    wr16n((uint16_t)(bx + ail::S_m0_val), (uint16_t)((uint16_t)(m1 << 8) << 4));
    uint8_t m2 = fr8(sg, (uint16_t)(di + ail::BNK::B_car_AVEKM));   // 241E op2
    wr8n((uint16_t)(si + ail::S_AVEKM_1), (uint8_t)(m2 & 0xF0));
    wr16n((uint16_t)(bx + ail::S_m1_val), (uint16_t)((uint16_t)(m2 << 8) << 4));
    wr8n((uint16_t)(si + ail::S_AD_0), fr8(sg, (uint16_t)(di + ail::BNK::B_mod_AD)));  // AD op1
    wr8n((uint16_t)(si + ail::S_SR_0), fr8(sg, (uint16_t)(di + ail::BNK::B_mod_SR)));  // SR op1
    wr8n((uint16_t)(si + ail::S_AD_1), fr8(sg, (uint16_t)(di + ail::BNK::B_car_AD)));  // AD op2
    wr8n((uint16_t)(si + ail::S_SR_1), fr8(sg, (uint16_t)(di + ail::BNK::B_car_SR)));  // SR op2
    wr16n((uint16_t)(bx + ail::S_ws_val),                 // 2455 waveforms: lo=[di+D], hi=[di+7]
          (uint16_t)(fr8(sg, (uint16_t)(di + ail::BNK::B_car_WS)) |
                     (fr8(sg, (uint16_t)(di + ail::BNK::B_mod_WS)) << 8)));
    wr8n((uint16_t)(si + ail::S_scale_01),                  // 2460 vol-follow flags
         (uint8_t)(rd8n((uint16_t)(si + ail::S_FBC)) | 0x2));
    wr8n((uint16_t)(si + ail::S_update), ail::U_ALL_REGS);           // 246C all dirty groups
}

// ---------------------------------------------------------------------------
// 2299 (OPL_phase): the slot's parameters from a four-operator timbre — 2384 first (base layer), then the 4-op
// MODIFIED layer (cs:0x108D..0x1208 rows) from the record's second half (OPL3BNK).
// ---------------------------------------------------------------------------
void v2_ailnat_opl_phase_2299(uint16_t si) {
    v2_ailnat_bnk_phase_2384(si);                // 22A3
    uint16_t bx = (uint16_t)(si * 2);
    uint16_t di = rd16n((uint16_t)(bx + ail::S_timbre_off));
    uint16_t sg = rd16n((uint16_t)(bx + ail::S_timbre_seg));
    wr8n((uint16_t)(si + ail::S_type), ail::OPL3_INST);            // 22BA S_type = OPL3_INST
    uint8_t c8 = fr8(sg, (uint16_t)(di + ail::BNK::B_fb_c));   // 22C0 [di+8]&0x80 >> 6
    wr8n((uint16_t)(si + ail::S_FBC),
         (uint8_t)(rd8n((uint16_t)(si + ail::S_FBC)) | (uint8_t)((c8 & 0x80) >> 6)));
    { // 22CF vol-follow flags via LUT rows cs:0x637/0x63B indexed by 0xE85
        uint16_t e = rd8n((uint16_t)(si + ail::S_FBC));
        wr8n((uint16_t)(si + ail::S_scale_01),  rd8n((uint16_t)(e + ail::carrier_01)));
        wr8n((uint16_t)(si + ail::S_scale_23), rd8n((uint16_t)(e + ail::carrier_23)));
    }
    uint8_t k1 = fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_mod_KSLTL));   // 22EE op1 KSL/TL (layer A)
    wr8n((uint16_t)(si + ail::S_KSLTL_2), (uint8_t)(k1 & 0xC0));
    wr16n((uint16_t)(bx + ail::S_v2_val),
          (uint16_t)((uint16_t)((uint8_t)(~k1 & 0x3F) << 8) << 2));
    uint8_t k2 = fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_car_KSLTL));  // 230B op2 KSL/TL
    wr8n((uint16_t)(si + ail::S_KSLTL_3), (uint8_t)(k2 & 0xC0));
    wr16n((uint16_t)(bx + ail::S_v3_val),
          (uint16_t)((uint16_t)((uint8_t)(~k2 & 0x3F) << 8) << 2));
    uint8_t m1 = fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_mod_AVEKM));   // 2326 op1 AM/VIB/mult
    wr8n((uint16_t)(si + ail::S_AVEKM_2), (uint8_t)(m1 & 0xF0));
    wr16n((uint16_t)(bx + ail::S_m2_val), (uint16_t)((uint16_t)(m1 << 8) << 4));
    uint8_t m2 = fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_car_AVEKM));  // 233D op2
    wr8n((uint16_t)(si + ail::S_AVEKM_3), (uint8_t)(m2 & 0xF0));
    wr16n((uint16_t)(bx + ail::S_m3_val), (uint16_t)((uint16_t)(m2 << 8) << 4));
    wr8n((uint16_t)(si + ail::S_AD_2), fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_mod_AD)));  // AD op1
    wr8n((uint16_t)(si + ail::S_SR_2), fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_mod_SR)));  // SR op1
    wr8n((uint16_t)(si + ail::S_AD_3), fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_car_AD)));  // AD op2
    wr8n((uint16_t)(si + ail::S_SR_3), fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_car_SR)));  // SR op2
    wr16n((uint16_t)(bx + ail::S_ws_val_2),                // 2374 waveforms lo=[di+18], hi=[di+12]
          (uint16_t)(fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_car_WS)) |
                     (fr8(sg, (uint16_t)(di + ail::OPL3BNK::O_mod_WS)) << 8)));
}

// ---------------------------------------------------------------------------
// 24E4: note-on — resolve the channel's timbre, claim a free slot, install
// the timbre and assign a voice.
// ---------------------------------------------------------------------------
void v2_ailnat_note_on_24e4(uint16_t ch, uint16_t note, uint16_t vel) {
    uint16_t bx = rd8n((uint16_t)(ch + ail::MIDI_timbre));  // 24EF channel patch -> timbre
    if (ch == 9) {                                // 24F4 percussion channel
        bx = rd8n((uint16_t)(note + ail::RBS_timbres));     // drum note -> timbre map
        if ((uint8_t)bx == 0xFF) {
            // 2506 search loaded timbres for bank 0x7F, patch = note
            uint16_t r = v2_ailnat_index_timbre_15e9((uint16_t)(0x7F00 | (note & 0xFF)));
            bx = r;
            wr8n((uint16_t)(note + ail::RBS_timbres), (uint8_t)r);
        }
    }
    if ((uint8_t)bx == 0xFF) return;              // 251A no timbre
    bx = (uint16_t)(bx << 1);                     // 2522
    uint16_t doff = rd16n(ail::cache_base);                 // 2524 lds di,cs:0xD0B
    uint16_t dseg = rd16n((ail::cache_base + 2));
    doff = (uint16_t)(doff + rd16n((uint16_t)(bx + ail::timb_offsets)));   // 2529
    // 252E..2548: LRU stamp dword cs:0x647 -> per-timbre cs:[bx+0x64B/0x7CB]
    uint32_t lru = (uint32_t)(rd16n(ail::note_event_l) | ((uint32_t)rd16n(ail::note_event_h) << 16)) + 1;
    wr16n(ail::note_event_l, (uint16_t)lru);
    wr16n(ail::note_event_h, (uint16_t)(lru >> 16));
    wr16n((uint16_t)(bx + ail::timb_hist_l), (uint16_t)lru);
    wr16n((uint16_t)(bx + ail::timb_hist_h), (uint16_t)(lru >> 16));
    uint16_t si = 0;                              // 254D free-slot scan
    while (rd8n((uint16_t)(si + ail::S_status)) != ail::FREE) {
        si = (uint16_t)(si + 1);
        if (si == 0x14) return;                   // 255E no free slot
    }
    wr8n((uint16_t)(si + ail::S_channel), (uint8_t)ch);    // 2564
    wr8n((uint16_t)(si + ail::S_keynum), (uint8_t)note);  // 256C
    uint8_t al = 0;                               // 2571
    uint8_t cl = fr8(dseg, (uint16_t)(doff + 0x2));   // timbre transpose byte
    if (ch != 9) { al = cl; cl = (uint8_t)note; } // 2579..2580
    wr8n((uint16_t)(si + ail::S_note), cl);             // note (or fixed drum note)
    wr8n((uint16_t)(si + ail::S_transpose), al);             // transpose (0 for drums)
    // 258C velocity curve: al=[bp+0xA]>>3; xlat cs:[0x537]
    wr8n((uint16_t)(si + ail::S_velocity),
         rd8n((uint16_t)(ail::vel_graph + (uint8_t)((uint8_t)vel >> 3))));
    wr16n((uint16_t)(si * 2 + ail::S_timbre_off), doff);      // 25A3 per-slot timbre far ptr
    wr16n((uint16_t)(si * 2 + ail::S_timbre_seg), dseg);
    wr8n((uint16_t)(si + ail::S_status), ail::KEYON);              // active
    wr8n((uint16_t)(si + ail::S_sustain), 0);              // not pedal-held
    uint16_t tlen = fr16(dseg, doff);             // 25B9 B_length: 19h = a four-operator record, 0Eh = a two-operator one
    if (tlen == 0x19)      v2_ailnat_opl_phase_2299(si);
    else if (tlen == 0x0E) v2_ailnat_bnk_phase_2384(si);
    else return;                                  // 25D9 unknown record
    wr8n((uint16_t)(si + ail::S_voice), 0xFF);           // 25DB
    v2_ailnat_assign_voice_1a5a(si);              // 25E3
}


// ---------------------------------------------------------------------------
// 2CA0: flush every pending note of one sequence (note-offs now).
// ---------------------------------------------------------------------------
void v2_ailnat_flush_note_queue_2ca0(uint16_t sg, uint16_t so) {
    for (uint16_t bx = 0; bx < ail::MAX_NOTES; bx++) {      // 2CAA..2CE8
        uint8_t al = fr8(sg, (uint16_t)(so + ST::note_chan + bx));
        if (al == 0xFF) continue;
        fw8(sg, (uint16_t)(so + ST::note_chan + bx), 0xFF);
        uint8_t note = fr8(sg, (uint16_t)(so + ST::note_num + bx));
        uint16_t mch = fr8(sg, (uint16_t)(so + ST::chan_map + al));   // channel map
        wr8n((uint16_t)(mch + ail::active_notes), (uint8_t)(rd8n((uint16_t)(mch + ail::active_notes)) - 1));
        v2_ailnat_send_midi_message_2629((uint16_t)(mch | 0x80), note, 0); // note off
    }
    fw16(sg, (uint16_t)(so + ST::note_count), 0);           // 2CEA pending count = 0
}

// ---------------------------------------------------------------------------
// 2C1E: fire the pending note-offs of ONE source channel across ALL
// registered sequences (used when a physical channel gets stolen/locked).
// ---------------------------------------------------------------------------
void v2_ailnat_flush_channel_notes_2c1e(uint16_t ch) {
    uint16_t left = rd16n(ail::sequence_count);                // [bp-0x4]
    if (left == 0) return;                        // jcxz 2C99
    uint16_t di = 0;                              // [bp-0x2]
    for (;;) {
        uint16_t cur = di; di = (uint16_t)(di + 4);
        if (rd16n((uint16_t)(cur + (ail::sequence_state + 2))) == 0) continue;   // inactive handle
        uint16_t so = rd16n((uint16_t)(cur + ail::sequence_state));
        uint16_t sg = rd16n((uint16_t)(cur + (ail::sequence_state + 2)));
        if (fr16(sg, (uint16_t)(so + ST::note_count)) != 0) {
            for (uint16_t bx = 0; bx < ail::MAX_NOTES; bx++) {          // 2C50..2C92
                uint8_t al = fr8(sg, (uint16_t)(so + ST::note_chan + bx));
                if (al != (uint8_t)ch) continue;              // cmp [bp+6]
                fw8(sg, (uint16_t)(so + ST::note_chan + bx), 0xFF);
                uint8_t note = fr8(sg, (uint16_t)(so + ST::note_num + bx));
                uint16_t mch = fr8(sg, (uint16_t)(so + ST::chan_map + al));
                wr8n((uint16_t)(mch + ail::active_notes),
                     (uint8_t)(rd8n((uint16_t)(mch + ail::active_notes)) - 1));
                v2_ailnat_send_midi_message_2629((uint16_t)(mch | 0x80), note, 0);
                fw16(sg, (uint16_t)(so + ST::note_count),
                     (uint16_t)(fr16(sg, (uint16_t)(so + ST::note_count)) - 1));
            }
        }
        left = (uint16_t)(left - 1);              // 2C94 dec; jne
        if (left == 0) return;
    }
}

// ---------------------------------------------------------------------------
// 3E20: allocate the least-busy unlocked physical channel (8..1), first
// avoiding both lock (0x80) and protect (0x40), then lock-only. The winner
// gets pedal-off, its pending notes killed, count reset, and the lock bit.
// Returns channel+1 (0 = none).
// ---------------------------------------------------------------------------
uint16_t v2_ailnat_fnBF_lock_channel_3e20(void) {
    uint8_t mask = 0xC0;                          // 3E2D
    for (;;) {
        uint8_t cl = 0xFF; uint16_t si = 0xFFFF;  // 3E28
        for (uint16_t di = ail::MAX_TRUE_CHAN - 1; di >= ail::MIN_TRUE_CHAN - 1; di--) {    // 3E30..3E4C
            if (rd8n((uint16_t)(di + ail::lock_status)) & mask) continue;
            if (rd8n((uint16_t)(di + ail::active_notes)) >= cl) continue;    // jae
            cl = rd8n((uint16_t)(di + ail::active_notes));
            si = di;
        }
        if (si == 0xFFFF) {                       // 3E4E
            if (mask == 0x80) return 0;           // 3E53 -> 3E94 with si=0xFFFF
            mask = 0x80;                          // second pass allows protected
            continue;
        }
        // 3E5D..3E8E: silence and lock the winner
        v2_ailnat_send_midi_message_2629((uint16_t)(si | 0xB0), ail::SUSTAIN, 0);      // pedal off
        v2_ailnat_flush_channel_notes_2c1e((uint16_t)(si & 0xF));
        wr8n((uint16_t)((si & 0xF) + ail::active_notes), 0);
        wr8n((uint16_t)((si & 0xF) + ail::lock_status),
             (uint8_t)(rd8n((uint16_t)((si & 0xF) + ail::lock_status)) | 0x80));
        return (uint16_t)((si & 0xF) + 1);        // 3E94 ax=si+1
    }
}

// ---------------------------------------------------------------------------
// 3EA3: release a locked physical channel and replay its global controller/
// program/pitch images so it returns to the interrupted state.
// ---------------------------------------------------------------------------
void v2_ailnat_fnC1_release_channel_3ea3(uint16_t ch_plus_1) {
    uint16_t si = (uint16_t)(ch_plus_1 - 1);      // 3EAB..3EAE
    if (!(rd8n((uint16_t)(si + ail::lock_status)) & 0x80))  // not locked
        return;
    wr8n((uint16_t)(si + ail::lock_status), (uint8_t)(rd8n((uint16_t)(si + ail::lock_status)) & 0x7F));
    wr8n((uint16_t)(si + ail::active_notes), 0);
    v2_ailnat_send_midi_message_2629((uint16_t)(si | 0xB0), ail::SUSTAIN, 0);  // pedal off
    v2_ailnat_send_midi_message_2629((uint16_t)(si | 0xB0), ail::ALL_NOTES_OFF, 0);  // all notes off
    si = (uint16_t)(si & 0xF);
    uint16_t bx = si;                             // 3F05
    for (uint16_t di = 0; di < ail::NUM_CONTROLS; di++) {         // controller image replay
        uint8_t dl = rd8n((uint16_t)(bx + ail::global_controls));
        if (dl != 0xFF)
            v2_ailnat_send_midi_message_2629((uint16_t)((bx & 0xF) | 0xB0),
                                rd8n((uint16_t)(di + ail::logged_ctrls)), dl);
        bx = (uint16_t)(bx + ail::NUM_CHANS);               // 3F2B next row
    }
    uint8_t pr = rd8n((uint16_t)(si + ail::global_program));   // 3F37 program image
    if (pr != 0xFF)
        v2_ailnat_send_midi_message_2629((uint16_t)(si | 0xC0), pr, 0);
    uint8_t bl_ = rd8n((uint16_t)(si + ail::global_pitch_l));  // 3F5A pitch image
    if (bl_ != 0xFF) {
        uint8_t bh_ = rd8n((uint16_t)(si + ail::global_pitch_h));
        if (bh_ != 0xFF)
            v2_ailnat_send_midi_message_2629((uint16_t)(si | 0xE0), bl_, bh_);
    }
}

// ---------------------------------------------------------------------------
// 2CF4: sequence cleanup — undo the channel state the sequence changed
// (sustain, channel locks, protect, voice protect) on all 16 channels.
// ---------------------------------------------------------------------------
void v2_ailnat_reset_sequence_2cf4(uint16_t sg, uint16_t so) {
    for (uint16_t di = 0; di < ail::NUM_CHANS; di++) {      // 2CFD..2D9D
        if ((int8_t)fr8(sg, (uint16_t)(so + (ST::chan_controls + ail::ctrl_log::SUS) + di)) >= 0x40) {   // sustain row
            wr8n((uint16_t)(di + (ail::global_controls + ail::ctrl_log::SUS)), 0);     // global sustain image
            v2_ailnat_send_midi_message_2629((uint16_t)(di | 0xB0), ail::SUSTAIN, 0);
        }
        if ((int8_t)fr8(sg, (uint16_t)(so + (ST::chan_controls + ail::ctrl_log::C_LOCK) + di)) >= 0x40) {  // lock row
            v2_ailnat_flush_channel_notes_2c1e(di);
            uint16_t m = fr8(sg, (uint16_t)(so + ST::chan_map + di));        // 2D44
            v2_ailnat_fnC1_release_channel_3ea3((uint16_t)(m + 1));
            fw8(sg, (uint16_t)(so + ST::chan_map + di), (uint8_t)di);        // identity map
        }
        if ((int8_t)fr8(sg, (uint16_t)(so + (ST::chan_controls + ail::ctrl_log::C_PROT) + di)) >= 0x40)    // protect row
            wr8n((uint16_t)(di + ail::lock_status), (uint8_t)(rd8n((uint16_t)(di + ail::lock_status)) & 0xBF));
        if ((int8_t)fr8(sg, (uint16_t)(so + (ST::chan_controls + ail::ctrl_log::V_PROT) + di)) >= 0x40)    // voice protect
            v2_ailnat_send_midi_message_2629((uint16_t)(di | 0xB0), ail::VOICE_PROTECT, 0);
    }
}

// ---------------------------------------------------------------------------
// 393C: release a sequence handle (deferred while it still plays).
// ---------------------------------------------------------------------------
void v2_ailnat_fn98_release_seq_393c(uint16_t handle_off) {
    uint16_t si = handle_off;                     // 3944
    if (si == 0xFFFF) return;
    if (rd16n((uint16_t)(si + (ail::sequence_state + 2))) == 0) return;
    uint16_t so = rd16n((uint16_t)(si + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(si + (ail::sequence_state + 2)));
    if (fr16(sg, (uint16_t)(so + ST::status)) == ail::SEQ_PLAYING) {   // 3959 still playing
        fw16(sg, (uint16_t)(so + ST::post_release), 1);       // defer: flag for the tick
    } else {
        wr16n((uint16_t)(si + (ail::sequence_state + 2)), 0);        // free the slot
        wr16n(ail::sequence_count, (uint16_t)(rd16n(ail::sequence_count) - 1));
    }
}

// ---------------------------------------------------------------------------
// 2E8A: cascade the sequence volume to all 16 channel volume controllers.
// ---------------------------------------------------------------------------
void v2_ailnat_xmidi_volume_2e8a(uint16_t sg, uint16_t so) {
    for (uint16_t bx = 0; bx < ail::NUM_CHANS; bx++) {      // 2E93..2EE2
        uint8_t al = fr8(sg, (uint16_t)(so + ST::chan_controls + bx));   // channel vol shadow
        if (al == 0xFF) continue;
        uint16_t ax = (uint16_t)((al * fr16(sg, (uint16_t)(so + ST::vol_percent))) / 0x64);
        if (ax >= 0x7F) ax = 0x7F;                // 2EAA clamp
        wr8n((uint16_t)(bx + ail::global_controls), (uint8_t)ax);
        if (rd8n((uint16_t)(bx + ail::lock_status)) & 0x80) continue;  // muted
        uint16_t st = (uint16_t)(fr8(sg, (uint16_t)(so + ST::chan_map + bx)) | 0xB0);
        v2_ailnat_send_midi_message_2629(st, ail::PART_VOLUME, ax);
    }
}

// ---------------------------------------------------------------------------
// 2EE9: XMIDI controller interceptor — remapped shadow rows, then the
// XMIDI-specific controllers; anything else forwards to the dispatcher.
// Returns the event length (always 3).
// ---------------------------------------------------------------------------
uint16_t v2_ailnat_xmidi_control_2ee9(uint16_t sg, uint16_t so,
                                             uint16_t ch, uint16_t ctl,
                                             uint16_t val) {
    uint16_t bx = (uint16_t)(ch & 0xFF);
    uint8_t dl = (uint8_t)val;
    uint8_t pend = fr8(sg, (uint16_t)(so + ST::chan_indirect + bx));   // 2F00 indirection
    if (pend != 0xFF) {
        fw8(sg, (uint16_t)(so + ST::chan_indirect + bx), 0xFF);
        uint16_t to = fr16(sg, (uint16_t)(so + ST::ctrl_ptr));    // 2F0F les [si+0x12]
        uint16_t tg = fr16(sg, (uint16_t)(so + (ST::ctrl_ptr + 2)));
        dl = fr8(tg, (uint16_t)(to + pend));              // table lookup
    }
    uint8_t row = rd8n((uint16_t)((ctl & 0xFF) + ail::ctrl_hash));    // 2F1A remap
    if (row != 0xFF) {
        uint16_t r = (uint16_t)(row + (uint8_t)ch);       // 2F24 add bl,[bp+0xA]
        wr8n((uint16_t)(r + ail::global_controls), dl);                 // global image
        fw8(sg, (uint16_t)(so + ST::chan_controls + r), dl);           // per-seq shadow
    }
    uint8_t al = (uint8_t)ctl;                            // 2F30
    switch (al) {
    case ail::PART_VOLUME: {                      // 2F78 volume, seq-scaled
        uint16_t cxv = fr16(sg, (uint16_t)(so + ST::vol_percent));
        if (cxv != 0x64) {
            uint16_t dx16 = (uint16_t)((dl * cxv) / 0x64);
            if (dx16 >= 0x7F) dx16 = 0x7F;        // 2F8E clamp
            dl = (uint8_t)dx16;
            wr8n((uint16_t)(bx + ail::global_controls), dl);    // 2F96 (row 0 = volume)
        }
        break;                                    // -> forward (2F56)
    }
    case ail::INDIRECT_C_PFX:                     // 2FAE indirection arm
        fw8(sg, (uint16_t)(so + ST::chan_indirect + bx), dl);
        return 3;
    case ail::CLEAR_BEAT_BAR: {                   // 2FB4 metronome reset
        fw16(sg, (uint16_t)(so + ST::beat_count), 0);
        fw16(sg, (uint16_t)(so + ST::measure_count), 0);
        uint32_t inc = (uint32_t)(fr16(sg, (uint16_t)(so + ST::time_fraction_l)) |
                                  ((uint32_t)fr16(sg, (uint16_t)(so + ST::time_fraction_h)) << 16));
        fw16(sg, (uint16_t)(so + ST::beat_fraction_l), (uint16_t)inc);
        fw16(sg, (uint16_t)(so + ST::beat_fraction_h), (uint16_t)(inc >> 16));
        return 3;
    }
    case ail::CALLBACK_TRIG:                      // 2FD7 callback trigger
        fw16(sg, (uint16_t)(so + ST::cur_callback), dl);
        // 2FE0.. with a callback installed (cs:2957h) the driver calls it — far, ds = cs:2955h, the sequence's handle
        // and the value pushed. fn BDh installs one (v2_ailnat_fnBD_install_callback_37ae), and no code of the game
        // calls that: its stub in seg002 (0D2Fh) has no reference. The port has nothing at a far address to call.
        return 3;
    case ail::FOR_LOOP: {                         // 3004 FOR: push loop point
        uint16_t sl = 0;
        for (; sl < ail::FOR_NEST * 2; sl += 2)
            if (fr16(sg, (uint16_t)(so + ST::FOR_loop_cnt + sl)) == 0xFFFF) break;
        if (sl == ail::FOR_NEST * 2) return 3;                    // stack full
        fw16(sg, (uint16_t)(so + ST::FOR_loop_cnt + sl), dl);
        fw16(sg, (uint16_t)(so + ST::FOR_ptrs + sl * 2), fr16(sg, (uint16_t)(so + ST::EVNT_ptr)));
        fw16(sg, (uint16_t)(so + (ST::FOR_ptrs + 2) + sl * 2), fr16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2))));
        return 3;
    }
    case ail::NEXT_LOOP: {                        // 3029 NEXT: loop back
        if ((int8_t)dl < 0x40) return 3;
        int16_t sl = ail::FOR_NEST * 2 - 2;
        for (; sl >= 0; sl -= 2)
            if (fr16(sg, (uint16_t)(so + ST::FOR_loop_cnt + sl)) != 0xFFFF) break;
        if (sl < 0) return 3;
        uint16_t cnt = fr16(sg, (uint16_t)(so + ST::FOR_loop_cnt + sl));
        if (cnt != 0) {                           // 3045 (0 = infinite)
            cnt = (uint16_t)(cnt - 1);
            fw16(sg, (uint16_t)(so + ST::FOR_loop_cnt + sl), cnt);
            if (cnt == 0) {                       // exhausted: pop, no jump
                fw16(sg, (uint16_t)(so + ST::FOR_loop_cnt + sl), 0xFFFF);
                return 3;
            }
        }
        fw16(sg, (uint16_t)(so + ST::EVNT_ptr), fr16(sg, (uint16_t)(so + ST::FOR_ptrs + sl * 2)));
        fw16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2)), fr16(sg, (uint16_t)(so + (ST::FOR_ptrs + 2) + sl * 2)));
        return 3;
    }
    case ail::CHAN_PROTECT:                       // 3066 protect bit
        wr8n((uint16_t)(bx + ail::lock_status), (uint8_t)(rd8n((uint16_t)(bx + ail::lock_status)) | 0x40));
        if ((int8_t)dl < 0x40)
            wr8n((uint16_t)(bx + ail::lock_status), (uint8_t)(rd8n((uint16_t)(bx + ail::lock_status)) & 0xBF));
        return 3;
    case ail::CHAN_LOCK: {                        // 307D channel remap
        if ((int8_t)dl >= 0x40) {
            uint16_t r = v2_ailnat_fnBF_lock_channel_3e20();   // 3E20(0)
            r = (uint16_t)(r - 1);                // 3095 dec ax
            if (r == 0xFFFF) r = bx;              // none -> itself
            fw8(sg, (uint16_t)(so + ST::chan_map + bx), (uint8_t)r);
        } else {
            v2_ailnat_flush_channel_notes_2c1e(bx);        // 30A7
            uint16_t m = fr8(sg, (uint16_t)(so + ST::chan_map + bx));
            v2_ailnat_fnC1_release_channel_3ea3((uint16_t)(m + 1));
            fw8(sg, (uint16_t)(so + ST::chan_map + bx), (uint8_t)bx);  // identity
        }
        return 3;
    }
    default:
        break;                                    // -> forward
    }
    // 2F56: forward unless muted
    if (!(rd8n((uint16_t)(bx + ail::lock_status)) & 0x80)) {
        uint16_t st = (uint16_t)(fr8(sg, (uint16_t)(so + ST::chan_map + bx)) | 0xB0);
        v2_ailnat_send_midi_message_2629(st, al, dl);
    }
    return 3;                                     // 2F6E
}

// ---------------------------------------------------------------------------
// 30CD: XMIDI note-on stepper — read (status/note/velocity + VLQ duration),
// schedule the deferred note-off and fire the note-on. Returns event length.
// ---------------------------------------------------------------------------
uint16_t v2_ailnat_xmidi_note_on_30cd(uint16_t sg, uint16_t so) {
    uint16_t eo = fr16(sg, (uint16_t)(so + ST::EVNT_ptr));
    uint16_t eg = fr16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2)));
    uint16_t w0 = fr16(eg, eo);                   // 30DC (note<<8)|status
    uint16_t chn = (uint16_t)((w0 & 0xFF00) | (w0 & 0xF)); // and al,0xF: ah=note, al=ch
    uint8_t vel = fr8(eg, (uint16_t)(eo + 0x2));  // [bp-0x4]
    uint16_t di = (uint16_t)(eo + 3);             // 30ED
    uint32_t dur = 0;                             // bx:dx VLQ
    for (;;) {                                    // 30F6 -> 3101
        uint8_t c = fr8(eg, di); di = (uint16_t)(di + 1);
        dur |= (c & 0x7F);
        if (!(c & 0x80)) break;
        dur <<= 7;                                // 30F8 (7x shl/rcl)
    }
    uint16_t len = (uint16_t)(di - eo);           // [bp-0x6]
    uint16_t ch = (uint16_t)(chn & 0xF);
    if (rd8n((uint16_t)(ch + ail::lock_status)) & 0x80)     // 311B muted channel
        return len;
    // 3127: find a free deferred slot (first 0xFF); none -> slot 0, and the
    // pending count only grows on a real find
    uint16_t idx = 0xFFFF;
    for (uint16_t i = 0; i < ail::MAX_NOTES; i++)
        if (fr8(sg, (uint16_t)(so + ST::note_chan + i)) == 0xFF) { idx = i; break; }
    if (idx == 0xFFFF) idx = 0;                   // 3134 (repnz found nothing)
    else fw16(sg, (uint16_t)(so + ST::note_count),
              (uint16_t)(fr16(sg, (uint16_t)(so + ST::note_count)) + 1));   // 3136
    uint32_t d1 = dur - 1;                        // 3143 sub 1 / sbb 0
    fw8(sg, (uint16_t)(so + ST::note_chan + idx), (uint8_t)chn);          // channel
    fw8(sg, (uint16_t)(so + ST::note_num + idx), (uint8_t)(chn >> 8));   // note
    fw16(sg, (uint16_t)(so + ST::note_time_l + idx * 2), (uint16_t)d1);
    fw16(sg, (uint16_t)(so + ST::note_time_h + idx * 2), (uint16_t)(d1 >> 16));
    uint16_t mch = fr8(sg, (uint16_t)(so + ST::chan_map + ch));           // 3162 map
    wr8n((uint16_t)(mch + ail::active_notes), (uint8_t)(rd8n((uint16_t)(mch + ail::active_notes)) + 1));
    v2_ailnat_send_midi_message_2629((uint16_t)(mch | 0x90), (uint16_t)(chn >> 8), vel);
    return len;
}

// ---------------------------------------------------------------------------
// 3185: meta event (0xFF type len data) — EOT / time signature / tempo.
// Returns the whole event length.
// ---------------------------------------------------------------------------
uint16_t v2_ailnat_xmidi_meta_3185(uint16_t sg, uint16_t so) {
    uint16_t eo = fr16(sg, (uint16_t)(so + ST::EVNT_ptr));
    uint16_t eg = fr16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2)));
    uint8_t type = fr8(eg, (uint16_t)(eo + 0x1)); // [bp-0x4]
    uint16_t di = (uint16_t)(eo + 2);
    uint32_t vlen = 0;                            // VLQ length (31B1)
    for (;;) {
        uint8_t c = fr8(eg, di); di = (uint16_t)(di + 1);
        vlen |= (c & 0x7F);
        if (!(c & 0x80)) break;
        vlen <<= 7;
    }
    uint16_t total = (uint16_t)((uint16_t)(di - eo) + (uint16_t)vlen);  // 31C4
    if (type == 0x2F) {                           // 31E5 end of track
        v2_ailnat_reset_sequence_2cf4(sg, so);
        fw16(sg, (uint16_t)(so + ST::status), ail::SEQ_DONE);       // status = done
        if (fr16(sg, (uint16_t)(so + ST::post_release)) != 0)
            v2_ailnat_fn98_release_seq_393c(rd16n(ail::current_handle));  // 31F9
    } else if (type == 0x58) {                    // 3211 time signature
        fw16(sg, (uint16_t)(so + ST::time_numerator), fr8(eg, di));      // beats/measure
        int16_t d = (int16_t)(fr8(eg, (uint16_t)(di + 1)) - 2);  // 3219
        uint32_t inc;
        if (d < 0) {                              // 3222 shift 0x2_08D5 right
            inc = 0x208D5u >> (uint16_t)(-d);
        } else {                                  // 3232 (1<<d) * 0x2_08D5
            uint16_t cx = (uint16_t)(1 << d);
            inc = 0;
            while (cx--) inc += 0x208D5u;         // add 0x8D5 / adc 2 loop
        }
        fw16(sg, (uint16_t)(so + ST::time_fraction_l), (uint16_t)inc);
        fw16(sg, (uint16_t)(so + ST::time_fraction_h), (uint16_t)(inc >> 16));
        fw16(sg, (uint16_t)(so + ST::beat_fraction_l), (uint16_t)inc);    // 324D beat clock
        fw16(sg, (uint16_t)(so + ST::beat_fraction_h), (uint16_t)(inc >> 16));
    } else if (type == 0x51) {                    // 3267 tempo (24-bit us/qn)
        uint32_t t = ((uint32_t)fr8(eg, di) << 16)
                   | ((uint32_t)fr8(eg, (uint16_t)(di + 1)) << 8)
                   | fr8(eg, (uint16_t)(di + 2));
        t <<= 4;                                  // 3274 shl dx:ax,4
        fw16(sg, (uint16_t)(so + ST::time_per_beat_l), (uint16_t)t);
        fw16(sg, (uint16_t)(so + ST::time_per_beat_h), (uint16_t)(t >> 16));
    }
    return total;                                 // 31DB
}

// ---------------------------------------------------------------------------
// 3286: sysex/escape event — skip [len-VLQ] bytes. Returns event length.
// ---------------------------------------------------------------------------
uint16_t v2_ailnat_xmidi_sysex_3286(uint16_t sg, uint16_t so) {
    uint16_t eo = fr16(sg, (uint16_t)(so + ST::EVNT_ptr));
    uint16_t eg = fr16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2)));
    uint16_t di = (uint16_t)(eo + 1);             // skip the status byte
    uint32_t vlen = 0;
    for (;;) {
        uint8_t c = fr8(eg, di); di = (uint16_t)(di + 1);
        vlen |= (c & 0x7F);
        if (!(c & 0x80)) break;
        vlen <<= 7;
    }
    return (uint16_t)((uint16_t)(di - eo) + (uint16_t)vlen);   // 32C4
}

// ---------------------------------------------------------------------------
// 33EE..344D: the tick's walk over the queue of notes a sequence has sounding, 32 entries with the channel (FFh — free),
// the note and the ticks left; an entry whose time is up gets its note off. The next entry in use is found by a REPZ
// SCASB, and that goes on behind the entry with the count CX has left. Behind the last entry CX is 0: the scan looks at
// nothing, and the JE behind it (33FF) sees the zero flag of the instruction in front, not of a comparison. So
//   - with time left in the last entry it is the flag of the SBB of the time's high word (340Dh): 0 — the walk is over;
//     not 0, a note of 65536 ticks and more — the same entry again, a tick taken off it each time, until it is;
//   - with the last entry's note just ended it is the flag of the DEC of the count of notes (3448h), and with other notes
//     still sounding the ended entry is taken again and ends again, once for every one of them: its channel is FFh now,
//     the channel map's byte for that is the entry's own channel, FFh, and the active notes' byte the one at 2B1Ah —
//     code: the first of `mov bx, ds` in the walk through a file of sequences (nat_find_seq_2a3d). The count is 0
//     behind that, and the notes it stood for sound until something else ends them.
// ---------------------------------------------------------------------------
static void nat_expire_notes_33ee(uint16_t sg, uint16_t so) {
    uint16_t di = 0, cx = ail::MAX_NOTES;                      // 33EE lea di,[si+148h] / 33F4 mov cx, 20h
    bool zf = false;
    for (;;) {
        while (cx) {                                          // 33FD repz scasb, al = FFh
            cx--;
            zf = fr8(sg, (uint16_t)(so + ST::note_chan + di++)) == 0xFF;
            if (!zf) break;
        }
        if (zf) return;                                       // 33FF je 33B7
        const uint16_t i = (uint16_t)(di - 1);
        const uint16_t lo = (uint16_t)(so + ST::note_time_l + i * 2), hi = (uint16_t)(so + ST::note_time_h + i * 2);
        const uint16_t tl = fr16(sg, lo), th = fr16(sg, hi), borrow = tl == 0;
        fw16(sg, lo, (uint16_t)(tl - 1));                     // 3408 sub / sbb
        fw16(sg, hi, (uint16_t)(th - borrow));
        zf = (uint16_t)(th - borrow) == 0;
        if ((int32_t)(int16_t)th - borrow >= 0) continue;     // 3412 jge 33FD
        const uint8_t chb = fr8(sg, (uint16_t)(so + ST::note_chan + i));      // 3414: its time is up
        fw8(sg, (uint16_t)(so + ST::note_chan + i), 0xFF);
        const uint8_t note = fr8(sg, (uint16_t)(so + ST::note_num + i));
        const uint16_t mch = fr8(sg, (uint16_t)(so + ST::chan_map + chb));
        wr8n((uint16_t)(mch + ail::active_notes), (uint8_t)(rd8n((uint16_t)(mch + ail::active_notes)) - 1));
        v2_ailnat_send_midi_message_2629((uint16_t)(mch | 0x80), note, 0);
        const uint16_t left = (uint16_t)(fr16(sg, (uint16_t)(so + ST::note_count)) - 1);
        fw16(sg, (uint16_t)(so + ST::note_count), left);      // 3448 dec
        if (left == 0) return;                                // 344D jmp 33B7
        zf = false;                                           // 344B jne 33F7
    }
}

// ---------------------------------------------------------------------------
// 331E: the timer tick — walk the sequence handles; per playing sequence
// run the tempo accumulator, the beat clock, the deferred note-offs, the
// event reader and the tempo/volume ramps. Every branch mirrors the listing.
// ---------------------------------------------------------------------------
void v2_ailnat_fn67_serve_driver_331e(void) {
    if (rd16n(ail::service_active) != 0) return;               // 3328 reentry gate
    wr16n(ail::service_active, (uint16_t)(rd16n(ail::service_active) + 1)); // 334E
    wr16n(ail::current_handle, 0xFFFC);
    uint16_t left = rd16n(ail::sequence_count);                // [bp-0x2]
    if (left != 0) {
        for (;;) {                                // 3364 handle loop
            uint16_t di;
            do {
                wr16n(ail::current_handle, (uint16_t)(rd16n(ail::current_handle) + 4));
                di = rd16n(ail::current_handle);
            } while (rd16n((uint16_t)(di + (ail::sequence_state + 2))) == 0);
            uint16_t so = rd16n((uint16_t)(di + ail::sequence_state));
            uint16_t sg = rd16n((uint16_t)(di + (ail::sequence_state + 2)));
            if (fr16(sg, (uint16_t)(so + ST::status)) == ail::SEQ_PLAYING) {       // 337C playing
                // 3382: tempo accumulator step
                uint16_t acc = (uint16_t)(fr16(sg, (uint16_t)(so + ST::tempo_error))
                                          + fr16(sg, (uint16_t)(so + ST::tempo_percent)));
                fw16(sg, (uint16_t)(so + ST::tempo_error), acc);
                int16_t rem = (int16_t)(acc - 0x64);          // 338B
                while (rem >= 0) {                            // -> 3390
                    fw16(sg, (uint16_t)(so + ST::tempo_error), (uint16_t)rem);
                    // 3393: beat clock
                    uint32_t clk = (uint32_t)(fr16(sg, (uint16_t)(so + ST::beat_fraction_l))
                                   | ((uint32_t)fr16(sg, (uint16_t)(so + ST::beat_fraction_h)) << 16));
                    clk += (uint32_t)(fr16(sg, (uint16_t)(so + ST::time_fraction_l))
                           | ((uint32_t)fr16(sg, (uint16_t)(so + ST::time_fraction_h)) << 16));
                    uint32_t per = (uint32_t)(fr16(sg, (uint16_t)(so + ST::time_per_beat_l))
                                   | ((uint32_t)fr16(sg, (uint16_t)(so + ST::time_per_beat_h)) << 16));
                    // 339F cmp dx,[4E] / jg / jl / 33A6 cmp ax,[4C] / jge: the high words as signed numbers, and behind
                    // equal ones the low words as signed numbers too — a low half of 8000h and more lies below every
                    // other, and such a beat ends with the next step
                    const int16_t clk_h = (int16_t)(clk >> 16), per_h = (int16_t)(per >> 16);
                    if (clk_h > per_h || (clk_h == per_h && (int16_t)clk >= (int16_t)per)) {
                        clk -= per;                           // 3333
                        uint16_t beat = (uint16_t)(fr16(sg, (uint16_t)(so + ST::beat_count)) + 1);
                        fw16(sg, (uint16_t)(so + ST::beat_count), beat);
                        if (beat >= fr16(sg, (uint16_t)(so + ST::time_numerator))) {    // jb
                            fw16(sg, (uint16_t)(so + ST::beat_count), 0);
                            fw16(sg, (uint16_t)(so + ST::measure_count),
                                 (uint16_t)(fr16(sg, (uint16_t)(so + ST::measure_count)) + 1));
                        }
                    }
                    fw16(sg, (uint16_t)(so + ST::beat_fraction_l), (uint16_t)clk);   // 33AB
                    fw16(sg, (uint16_t)(so + ST::beat_fraction_h), (uint16_t)(clk >> 16));
                    // 33B1: deferred note-offs
                    if (fr16(sg, (uint16_t)(so + ST::note_count)) != 0) nat_expire_notes_33ee(sg, so);
                    // 33B7: event countdown
                    int16_t t1E = (int16_t)(fr16(sg, (uint16_t)(so + ST::interval_cnt)) - 1);
                    fw16(sg, (uint16_t)(so + ST::interval_cnt), (uint16_t)t1E);
                    if (t1E <= 0) {                           // 33BA jle -> 3479
                        // ---- event reader loop ----
                        for (;;) {
                            uint16_t eo = fr16(sg, (uint16_t)(so + ST::EVNT_ptr));
                            uint16_t eg = fr16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2)));
                            if (eo >= 0x8000) {               // 347C -> 345A
                                eg = (uint16_t)(eg + (eo >> 4));
                                eo = (uint16_t)(eo & 0xF);
                                fw16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2)), eg);
                                fw16(sg, (uint16_t)(so + ST::EVNT_ptr), eo);
                            }
                            uint16_t ev = fr8(eg, eo);        // 3482
                            if (ev < 0x80) {                  // 3487 delta time
                                fw16(sg, (uint16_t)(so + ST::EVNT_ptr), (uint16_t)(eo + 1));
                                fw16(sg, (uint16_t)(so + ST::interval_cnt), ev);
                                break;                        // 3450 -> 33BC
                            }
                            uint16_t fam = (uint16_t)(ev & 0xF0);
                            uint16_t chx = (uint16_t)(ev & 0xF);
                            uint8_t cl = fr8(eg, (uint16_t)(eo + 1));  // 3494
                            uint8_t dl2 = fr8(eg, (uint16_t)(eo + 2));
                            uint16_t adv;
                            int send = 0; uint16_t sendst = 0;
                            if (fam >= 0xF0) {                // 349C
                                adv = (chx == 0xF)
                                    ? v2_ailnat_xmidi_meta_3185(sg, so)   // 34DF
                                    : v2_ailnat_xmidi_sysex_3286(sg, so); // 34D2
                            } else if (fam >= 0xE0) {         // 34FD pitch
                                fw8(sg, (uint16_t)(so + ST::chan_pitch_l + chx), cl);
                                fw8(sg, (uint16_t)(so + ST::chan_pitch_h + chx), dl2);
                                wr8n((uint16_t)(chx + ail::global_pitch_l), cl);
                                wr8n((uint16_t)(chx + ail::global_pitch_h), dl2);
                                adv = 3; send = 1; sendst = fam;   // al = family
                            } else if (fam >= 0xD0) {         // 34A9 -> 351F
                                adv = 2; send = 1; sendst = fam;
                            } else if (fam >= 0xC0) {         // 3514 program
                                fw8(sg, (uint16_t)(so + ST::chan_program + chx), cl);
                                wr8n((uint16_t)(chx + ail::global_program), cl);
                                adv = 2; send = 1; sendst = fam;
                            } else if (fam >= 0xB0) {         // 34EC controller
                                v2_ailnat_xmidi_control_2ee9(sg, so, chx, cl, dl2);
                                adv = 3;
                            } else if (fam >= 0xA0) {         // 34BB -> 351F
                                adv = 3; send = 1; sendst = fam;
                            } else {                          // 0x90 note on
                                adv = v2_ailnat_xmidi_note_on_30cd(sg, so);  // 34C3
                            }
                            if (send) {                       // 351F common send
                                if (!(rd8n((uint16_t)(chx + ail::lock_status)) & 0x80)) {
                                    uint16_t st = (uint16_t)(sendst |
                                        fr8(sg, (uint16_t)(so + ST::chan_map + chx)));
                                    v2_ailnat_send_midi_message_2629(st, cl, dl2);
                                }
                            }
                            fw16(sg, (uint16_t)(so + ST::EVNT_ptr),    // 3534 advance
                                 (uint16_t)(fr16(sg, (uint16_t)(so + ST::EVNT_ptr)) + adv));
                            if (fr16(sg, (uint16_t)(so + ST::status)) != ail::SEQ_PLAYING)
                                goto next_handle;             // 3540 -> 33D4
                        }
                    }
                    // 33BC: another whole tempo step?
                    rem = (int16_t)(fr16(sg, (uint16_t)(so + ST::tempo_error)) - 0x64);
                }
                // 33C4: tempo ramp
                {
                    uint16_t cur = fr16(sg, (uint16_t)(so + ST::tempo_percent));
                    uint16_t tgt = fr16(sg, (uint16_t)(so + ST::tempo_target));
                    if (cur != tgt) {                         // 33CA -> 3543
                        uint32_t a2 = (uint32_t)(fr16(sg, (uint16_t)(so + ST::tempo_accum_l))
                                     | ((uint32_t)fr16(sg, (uint16_t)(so + ST::tempo_accum_h)) << 16));
                        a2 += 0x53;
                        uint32_t stp = (uint32_t)(fr16(sg, (uint16_t)(so + ST::tempo_period_l))
                                      | ((uint32_t)fr16(sg, (uint16_t)(so + ST::tempo_period_h)) << 16));
                        uint16_t cx = 0xFFFF;             // 3550 mov cx,-1
                        for (;;) {                            // 3553 count steps
                            cx = (uint16_t)(cx + 1);          // inc BEFORE the sub:
                            fw16(sg, (uint16_t)(so + ST::tempo_accum_l), (uint16_t)a2);   // n subs -> cx = n-1,
                            fw16(sg, (uint16_t)(so + ST::tempo_accum_h), (uint16_t)(a2 >> 16)); // so a single
                            a2 -= stp;                        // step applies NOTHING (jcxz)
                            if ((int32_t)a2 < 0) break;       // 3560 jge
                        }
                        // 3562: pushf/IRET pair — the branch below uses the
                        // ORIGINAL cur-vs-tgt compare, not the loop flags
                        if (cx != 0) {                        // 3569 jcxz
                            uint16_t nv;
                            if ((int16_t)cur < (int16_t)tgt) {        // 3571 jl
                                nv = (uint16_t)(cur + cx);            // 357B
                                if ((int16_t)nv > (int16_t)tgt) nv = tgt;
                            } else {
                                nv = (uint16_t)(cur - cx);            // 3573
                                if ((int16_t)nv < (int16_t)tgt) nv = tgt;
                            }
                            fw16(sg, (uint16_t)(so + ST::tempo_percent), nv);      // 3583
                        }
                    }
                }
                // 33CC: volume ramp
                {
                    uint16_t cur = fr16(sg, (uint16_t)(so + ST::vol_percent));
                    uint16_t tgt = fr16(sg, (uint16_t)(so + ST::vol_target));
                    if (cur != tgt) {                         // 33D2 -> 3589
                        uint32_t a2 = (uint32_t)(fr16(sg, (uint16_t)(so + ST::vol_accum_l))
                                     | ((uint32_t)fr16(sg, (uint16_t)(so + ST::vol_accum_h)) << 16));
                        a2 += 0x53;
                        uint32_t stp = (uint32_t)(fr16(sg, (uint16_t)(so + ST::vol_period_l))
                                      | ((uint32_t)fr16(sg, (uint16_t)(so + ST::vol_period_h)) << 16));
                        uint16_t cx = 0xFFFF;             // 3596 mov cx,-1
                        for (;;) {                            // 3599
                            cx = (uint16_t)(cx + 1);          // n subs -> cx = n-1
                            fw16(sg, (uint16_t)(so + ST::vol_accum_l), (uint16_t)a2);
                            fw16(sg, (uint16_t)(so + ST::vol_accum_h), (uint16_t)(a2 >> 16));
                            a2 -= stp;
                            if ((int32_t)a2 < 0) break;
                        }
                        if (cx != 0) {                        // 35AF jcxz 35D5
                            uint16_t nv;
                            if ((int16_t)cur < (int16_t)tgt) {        // 35B7 jl
                                nv = (uint16_t)(cur + cx);
                                if ((int16_t)nv > (int16_t)tgt) nv = tgt;
                            } else {
                                nv = (uint16_t)(cur - cx);
                                if ((int16_t)nv < (int16_t)tgt) nv = tgt;
                            }
                            fw16(sg, (uint16_t)(so + ST::vol_percent), nv);      // 35C9
                            v2_ailnat_xmidi_volume_2e8a(sg, so);
                        }
                    }
                }
            }
        next_handle:                              // 33D4
            left = (uint16_t)(left - 1);
            if (left == 0) break;
        }
    }
    wr16n(ail::service_active, (uint16_t)(rd16n(ail::service_active) - 1)); // 33D9
}

// ---------------------------------------------------------------------------
// 272D tail of the dispatcher: mark the dirty bits on every active slot of
// the channel and flush it through the register updater.
// ---------------------------------------------------------------------------
static void nat_mark_channel_272d(uint16_t ch, uint8_t bits) {
    for (uint16_t si = 0; si < ail::NUM_SLOTS; si++) {
        if (rd8n((uint16_t)(si + ail::S_status)) == ail::FREE) continue;
        if (rd8n((uint16_t)(si + ail::S_channel)) != (uint8_t)ch) continue;
        wr8n((uint16_t)(si + ail::S_update), (uint8_t)(rd8n((uint16_t)(si + ail::S_update)) | bits));
        v2_ailnat_update_voice_1b7c(si);          // 274A
    }
}

// ---------------------------------------------------------------------------
// 2629: MIDI event dispatcher (status, data1, data2).
// ---------------------------------------------------------------------------
// UX stage 11 (the SC-55 option, v2_midi.h): every dispatched channel message
// is mirrored to the MIDI lane before the OPL driver takes it — the lane is
// presentation only (no DS, no driver state), off unless the option or the
// V2_MIDI_DUMP check asks for it.
void v2_ailnat_send_midi_message_2629(uint16_t status, uint16_t d1, uint16_t d2) {
    v2_midi_event(status, d1, d2);
    uint16_t si = (uint16_t)(d1 & 0xFF);          // 262F
    uint16_t di = (uint16_t)(status & 0xF);       // channel
    uint16_t ax = (uint16_t)(status & 0xF0);      // family
    uint8_t  cl = (uint8_t)d2;                    // 2643 (ch=0)
    if (ax == 0xB0) {                             // 2699 controllers
        if (si == ail::PATCH_BANK_SEL) { wr8n((uint16_t)(di + ail::MIDI_bank), cl); return; }  // bank
        if (si == ail::VOICE_PROTECT) { wr8n((uint16_t)(di + ail::MIDI_vprot), cl); return; }  // protect
        if (si == ail::TIMBRE_PROTECT) {          // 26A8 timbre lock bit
            uint16_t t = rd8n((uint16_t)(di + ail::MIDI_timbre));
            if ((uint8_t)t == 0xFF) return;
            uint8_t v = (uint8_t)(rd8n((uint16_t)(t + ail::timb_attribs)) & 0xBF);
            if ((int8_t)cl >= 0x40) v = (uint8_t)(v | 0x40);   // jl = signed
            wr8n((uint16_t)(t + ail::timb_attribs), v);
            return;
        }
        uint8_t bits; uint16_t row;               // 26F2 the marking controllers
        if      (si == ail::MODULATION)  { bits = ail::U_AVEKM; row = ail::MIDI_mod; }      // modulation
        else if (si == ail::PART_VOLUME) { bits = ail::U_KSLTL; row = ail::MIDI_vol; }      // volume
        else if (si == ail::EXPRESSION)  { bits = ail::U_KSLTL; row = ail::MIDI_express; }  // expression
        else if (si == ail::PANPOT)      { bits = ail::U_FBC;   row = ail::MIDI_pan; }      // pan
        else if (si == ail::SUSTAIN) {            // 275B sustain pedal
            wr8n((uint16_t)(di + ail::MIDI_sus), cl);
            if ((int8_t)cl < 0x40)                // release edge only
                v2_ailnat_release_sustain_25ee(di);
            return;
        }
        else if (si == ail::RESET_ALL_CTRLS) {    // 279D reset all controllers
            wr8n((uint16_t)(di + ail::MIDI_sus), 0x00);
            v2_ailnat_release_sustain_25ee(di);
            wr8n((uint16_t)(di + ail::MIDI_mod), 0x00);
            wr8n((uint16_t)(di + ail::MIDI_express), 0x7F);
            wr8n((uint16_t)(di + ail::MIDI_pitch_l), ail::DEF_PITCH_L);
            wr8n((uint16_t)(di + ail::MIDI_pitch_h), ail::DEF_PITCH_H);
            nat_mark_channel_272d(di, (uint8_t)(ail::U_AVEKM | ail::U_KSLTL | ail::U_FREQ));
            return;
        }
        else if (si == ail::ALL_NOTES_OFF) {      // 2773 all notes off
            for (uint16_t s2 = 0; s2 < ail::NUM_SLOTS; s2++) {
                if (rd8n((uint16_t)(s2 + ail::S_status)) != ail::KEYON) continue;
                if (rd8n((uint16_t)(s2 + ail::S_channel)) != (uint8_t)di) continue;
                v2_ailnat_note_off_2477(di, rd16n((uint16_t)(s2 + ail::S_note)));
            }
            return;
        }
        else return;                              // 2727 unknown controller
        wr8n((uint16_t)(row + di), cl);           // 272A store
        nat_mark_channel_272d(di, bits);
        return;
    }
    if (ax == 0xC0) {                             // 26C9 program change
        wr8n((uint16_t)(di + ail::MIDI_program), (uint8_t)si);
        uint16_t r = v2_ailnat_index_timbre_15e9(
            (uint16_t)((rd8n((uint16_t)(di + ail::MIDI_bank)) << 8) | (uint8_t)si));
        wr8n((uint16_t)(di + ail::MIDI_timbre), (uint8_t)r);
        return;
    }
    if (ax == 0xE0) {                             // 2688 pitch wheel
        wr8n((uint16_t)(di + ail::MIDI_pitch_l), (uint8_t)si);
        wr8n((uint16_t)(di + ail::MIDI_pitch_h), cl);
        nat_mark_channel_272d(di, ail::U_FREQ);   // 2694 al=1 -> 272D
        return;
    }
    if (ax == 0x80) {                             // 2655 note off
        v2_ailnat_note_off_2477(di, si);
        return;
    }
    if (ax == 0x90) {                             // 265A note on (channels 1..9)
        if (di < ail::MIN_TRUE_CHAN - 1 || di > ail::MAX_REC_CHAN - 1) return;
        if (cl == 0) { v2_ailnat_note_off_2477(di, si); return; }  // 2669 jcxz
        v2_ailnat_note_on_24e4(di, si, (uint16_t)cl);
        return;
    }
    // any other family: 2683 exit
}

// ---------------------------------------------------------------------------
// fn surface — the driver entry points the game calls (plus their helpers).
// ---------------------------------------------------------------------------
// (The code segment the blob records as its own — fn64 stores cs at device_name_s, cs:0xD1, and returns the
// descriptor DDT as cs:0xC7 — is the instance's self_seg, V2NatWorld above.)
void v2_ailnat_set_self_seg(uint16_t seg) { g_natw->self_seg = seg; }
uint16_t v2_ailnat_self_seg(void) { return g_natw->self_seg; }
uint16_t v2_ailnat_last_dx(void) { return g_natw->last_dx; }

// 1383 set_IO_parms: the adapter's I/O addresses from the io base ([bp+6]): the Sound Blaster Pro's mixer chip at
// io+4 (address) / io+5 (data), the FM chip's address-and-status port at io, its data port at io+1.
void v2_ailnat_set_io_parms_1383(uint16_t io) {
    wr16n(ail::MIXADDR, (uint16_t)(io + 4));
    wr16n(ail::MIXDATA, (uint16_t)(io + 5));
    wr16n(ail::ADDR_STAT, io);
    wr16n(ail::DATA_OUT, (uint16_t)(io + 1));
}

// 1486: boot-time raw register write (long settle: 6 reads, then 0x2A).
static void nat_detect_send_1486(uint8_t reg, uint8_t val) {
    uint16_t dx = rd16n(ail::ADDR_STAT);
    if (g_natw->out) g_natw->out(dx, reg);
    for (int i = 0; i < 6; i++) if (g_natw->in) (void)g_natw->in(dx);
    dx = rd16n(ail::DATA_OUT);
    if (g_natw->out) g_natw->out(dx, val);
    dx = rd16n(ail::ADDR_STAT);
    for (int i = 0; i < 0x2A; i++) if (g_natw->in) (void)g_natw->in(dx);
}

// 1405: read the status register.
static uint8_t nat_read_status_1405(void) {
    return g_natw->in ? g_natw->in(rd16n(ail::ADDR_STAT)) : 0;
}

// 14AE: classic AdLib detect via timer 1 (status bits 0xE0: 0 -> 0xC0).
static uint16_t nat_detect_adlib_14ae(void) {
    nat_detect_send_1486(0x4, 0x60);               // mask timers
    nat_detect_send_1486(0x4, 0x80);               // reset IRQ
    uint16_t di = nat_read_status_1405();              // 14E7
    nat_detect_send_1486(0x2, 0xFF);               // timer 1 preset
    nat_detect_send_1486(0x4, 0x21);               // start timer 1
    uint16_t si = 0;
    for (uint16_t n = 0xC8; n; n--) si = nat_read_status_1405();   // 1523 wait loop
    nat_detect_send_1486(0x4, 0x60);
    nat_detect_send_1486(0x4, 0x80);
    si = (uint16_t)(si & 0xE0);                   // 1565
    di = (uint16_t)(di & 0xE0);
    return (di == 0 && si == 0xC0) ? 1 : 0;
}

// fn65 140E(drv, io) detect_device: the card is looked for and left as it was — the Ad Lib test on the FM ports
// (detect_Adlib), then the Sound Blaster Pro's mixer chip (CT-1345): its Mic Vol register, 0Ah, must take two
// toggled bits. The I/O cells are saved and restored around it.
uint16_t v2_ailnat_fn65_detect_device_140e(uint16_t io) {
    uint16_t s63F = rd16n(ail::MIXADDR), s641 = rd16n(ail::MIXDATA);   // 1416 save cells
    uint16_t s645 = rd16n(ail::ADDR_STAT), s643 = rd16n(ail::DATA_OUT);
    v2_ailnat_set_io_parms_1383(io);
    uint16_t ax = nat_detect_adlib_14ae();              // 1434
    if (ax != 0) {
        uint16_t dx = rd16n(ail::MIXADDR);               // 143D the mixer: select Mic Vol (0Ah)
        if (g_natw->out) { g_natw->out(dx, 0x0A);     // out dx,ax (word: AL,AH)
                         g_natw->out((uint16_t)(dx + 1), 0x00); }
        dx = rd16n(ail::MIXDATA);
        uint8_t st = g_natw->in ? g_natw->in(dx) : 0; // 144C
        uint8_t ah = st;
        uint8_t al = (uint8_t)(st ^ 0x6);
        if (g_natw->out) g_natw->out(dx, al);         // 1453
        al = g_natw->in ? g_natw->in(dx) : 0;         // 1456
        al = (uint8_t)(al ^ 0x6);
        int equal = (al == ah);                   // 1459 cmp; 145E..1463
        if (g_natw->out) g_natw->out(dx, ah);         // 145D restore
        ax = equal ? 1 : 0;                       // the register took the toggled bits: a Sound Blaster Pro
    }
    wr16n(ail::MIXADDR, s63F); wr16n(ail::MIXDATA, s641);       // 1466 restore cells
    wr16n(ail::ADDR_STAT, s645); wr16n(ail::DATA_OUT, s643);
    return ax;
}

// 1582: OPL3 register init — enable NEW (0x105=1), clear 4-op (0x104=0),
// then the whole register file from the tables at cs:0x34D / cs:0x442.
static void nat_reset_synth_1582(void) {
    nat_update_reg_13df(0x05, 0x01, 0x01);          // 1587 bx=0x105
    nat_update_reg_13df(0x04, 0x01, 0x00);          // 1590 bx=0x104
    wr8n(ail::conn_shadow, 0);
    for (uint16_t bx = 0x1; bx <= 0xF5; bx++)     // bank 0 from cs:[bx+0x34C]
        nat_update_reg_13df((uint8_t)bx, 0x00, rd8n((uint16_t)(bx + (ail::array0_init - 1))));
    for (uint16_t bx = 0x101; bx <= 0x1F5; bx++)  // bank 1 from cs:[bx+0x341]
        nat_update_reg_13df((uint8_t)bx, 0x01, rd8n((uint16_t)(bx + (ail::array1_init - 0x101))));
}

// 19BE: timbre system reset — LRU clock, slot tables, channel maps, rings.
static void nat_init_synth_19be(void) {
    wr16n(ail::note_event_l, 0); wr16n(ail::note_event_h, 0);
    for (uint16_t i = 0; i < ail::MAX_TIMBS; i++) wr8n((uint16_t)(i + ail::timb_attribs), 0);
    for (uint16_t i = 0; i < ail::NUM_CHANS; i++) {
        wr8n((uint16_t)(i + ail::MIDI_timbre), 0xFF);
        wr8n((uint16_t)(i + ail::MIDI_voices), 0);
        wr8n((uint16_t)(i + ail::MIDI_program), 0xFF);
        wr8n((uint16_t)(i + ail::MIDI_bank), 0);
    }
    for (uint16_t i = 0; i < ail::NUM_SLOTS; i++) wr8n((uint16_t)(i + ail::S_status), ail::FREE);
    for (uint16_t i = 0; i < ail::NUM_VOICES; i++) wr8n((uint16_t)(i + ail::V_channel), 0xFF);
    for (uint16_t i = 0; i < 0x80; i++) wr8n((uint16_t)(i + ail::RBS_timbres), 0xFF);
    wr16n(ail::TV_accum, 0); wr16n(ail::pri_accum, 0);
    wr8n(ail::vol_update, 0);
    wr16n(ail::rover_2op, 0xFFFF);                         // 1A41 ring cursors = -1
    wr16n(ail::rover_4op, 0xFFFF);
}

// 37D4: clear the XMIDI trigger callback.
void v2_ailnat_fnBE_cancel_callback_37d4(void) {
    wr16n(ail::trigger_fn, 0);
    wr16n((ail::trigger_fn + 2), 0);
}

// fn64 27C8: return the descriptor far pointer (cs:0xC7), recording cs.
uint16_t v2_ailnat_fn64_describe_driver_27c8(void) {
    wr16n(ail::device_name_s, g_natw->self_seg);    // 27D2 mov device_name_s,dx (27D0 mov dx,cs)
    g_natw->last_dx = g_natw->self_seg;
    return ail::DDT;                              // 27D7 lea ax,DDT
}

// fn66 35D8(drv, io, ...): install — clear sequencer state, build the
// controller remap, set the ports, init the chip, reset timbres and push
// the per-channel controller/program/pitch defaults.
void v2_ailnat_fn66_init_driver_35d8(uint16_t io) {
    wr16n(ail::service_active, 0);                             // 35E1
    wr16n(ail::sequence_count, 0);
    for (uint16_t i = 0; i < 0x60 * 2; i++) wr8n((uint16_t)(ail::global_controls + i), 0xFF);
    for (uint16_t i = 0; i < 0x80 * 2; i++) wr8n((uint16_t)(ail::ctrl_hash + i), 0xFF);
    for (uint16_t i = 0; i < 0x10 * 2; i++) wr8n((uint16_t)(ail::sequence_state + i), 0x00);
    for (uint16_t i = 0; i < 0x8 * 2; i++)  wr8n((uint16_t)(ail::lock_status + i), 0x00);
    for (uint16_t i = 0; i < 0x8 * 2; i++)  wr8n((uint16_t)(ail::active_notes + i), 0x00);
    {                                             // 361F controller remap rows
        uint16_t ax = 0;
        for (uint16_t si = 0; si < ail::NUM_CONTROLS; si++) {
            uint8_t ctl = rd8n((uint16_t)(si + ail::logged_ctrls));
            wr8n((uint16_t)(ctl + ail::ctrl_hash), (uint8_t)ax);
            ax = (uint16_t)(ax + ail::NUM_CHANS);
        }
    }
    v2_ailnat_set_io_parms_1383(io);                 // 3647 (extra args unused)
    nat_reset_synth_1582();                         // 364E
    nat_init_synth_19be();                      // 3652
    v2_ailnat_fnBE_cancel_callback_37d4();                    // 3656
    for (uint16_t si = 0; si < ail::NUM_CONTROLS; si++) {         // 3659 controller defaults
        for (uint16_t di = ail::MIN_TRUE_CHAN - 1; di <= ail::MAX_REC_CHAN - 1; di++) {
            uint16_t ax = (uint16_t)(di | 0xB0);
            uint16_t bx = rd8n((uint16_t)(si + ail::logged_ctrls));
            uint8_t cl = rd8n((uint16_t)(si + ail::ctrl_default));
            if (cl == 0xFF) break;                // 3670 je 3693 (next row)
            uint16_t dxr = bx;                    // ctl id
            bx = rd8n((uint16_t)(bx + ail::ctrl_hash));   // 3677 row offset
            bx = (uint16_t)(bx + di);
            wr8n((uint16_t)(bx + ail::global_controls), cl);    // global image
            v2_ailnat_send_midi_message_2629(ax, dxr, cl);     // 3687
        }
    }
    for (uint16_t di = ail::MIN_TRUE_CHAN - 1; di <= ail::MAX_REC_CHAN - 1; di++) {        // 3699 pitch + program
        wr8n((uint16_t)(di + ail::global_pitch_l), ail::DEF_PITCH_L);
        wr8n((uint16_t)(di + ail::global_pitch_h), ail::DEF_PITCH_H);
        v2_ailnat_send_midi_message_2629((uint16_t)(di | 0xE0), ail::DEF_PITCH_L, ail::DEF_PITCH_H);   // 36C3
        uint8_t pr = rd8n((uint16_t)(di + (ail::prg_default - 1)));               // 36C9
        if (pr != 0xFF) {
            wr8n((uint16_t)(di + ail::global_program), pr);
            v2_ailnat_send_midi_message_2629((uint16_t)(di | 0xC0), pr, 0);    // 36EA
        }
    }
    wr16n(ail::init_OK, 1);                             // 36F6 installed flag
}

// fn99 16D9: timbre cache size.
uint16_t v2_ailnat_fn99_get_cache_size_16d9(void) { return 0xE00; }

// fn9A 16F0(drv, off, seg, size): assign the timbre cache.
void v2_ailnat_fn9A_define_cache_16f0(uint16_t off, uint16_t seg,
                                              uint16_t size) {
    uint16_t no = (uint16_t)(off & 0xF);          // 16FB normalize
    uint16_t ns = (uint16_t)(seg + (off >> 4));
    wr16n(ail::cache_base, no);
    wr16n((ail::cache_base + 2), ns);
    wr16n(ail::cache_size, size);
    wr16n(ail::cache_end, 0);
}

// fn9B 1736(drv, handle): first timbre in the sequence's TIMB chunk that is
// not loaded yet — returns bank<<8|patch, or 0xFFFF when satisfied.
uint16_t v2_ailnat_fn9B_get_request_1736(uint16_t handle) {
    if (handle == 0xFFFF) return 0xFFFF;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    if (fr16(sg, (uint16_t)(so + (ST::TIMB + 2))) == 0) return 0xFFFF;   // 174B no TIMB
    uint16_t to = fr16(sg, (uint16_t)(so + ST::TIMB));                   // 1751 lds si,[si]
    uint16_t tg = fr16(sg, (uint16_t)(so + (ST::TIMB + 2)));
    if (fr16(tg, to) != 0x4954) return 0xFFFF;    // 'TI'
    if (fr16(tg, (uint16_t)(to + 0x2)) != 0x424D) return 0xFFFF;   // 'MB'
    uint16_t si = (uint16_t)(to + 8);             // 1760
    uint16_t di = fr16(tg, si);                   // count
    for (;;) {
        si = (uint16_t)(si + 2);                  // 1765
        uint16_t key = fr16(tg, si);
        if (v2_ailnat_index_timbre_15e9(key) == 0xFFFF)
            return key;                           // 177D not loaded yet
        di = (uint16_t)(di - 1);
        if (di == 0) return 0xFFFF;               // 1779
    }
}

// 1790: evict the least-recently-used unlocked timbre and compact the cache.
static void nat_delete_lru_1790(void) {
    uint16_t victim = 0xFFFF;                     // [bp-0x2]
    uint16_t lo = 0xFFFF, hi = 0xFFFF;            // ax/dx running minimum
    for (uint16_t si = 0; si < ail::MAX_TIMBS; si++) {      // 17A8
        uint8_t st = rd8n((uint16_t)(si + ail::timb_attribs));
        if (!(st & 0x80)) continue;
        if (st & 0x40) continue;                  // locked
        uint16_t h2 = rd16n((uint16_t)(si * 2 + ail::timb_hist_h));
        uint16_t l2 = rd16n((uint16_t)(si * 2 + ail::timb_hist_l));
        if (h2 > hi) continue;                    // 17BB ja
        if (h2 == hi && l2 > lo) continue;        // 17C4 ja
        lo = l2; hi = h2; victim = si;            // 17CB
    }
    if (victim == 0xFFFF) return;                 // 17E2
    uint16_t voff = rd16n((uint16_t)(victim * 2 + ail::timb_offsets));    // [bp-0x6]
    uint16_t base_o = rd16n(ail::cache_base), base_s = rd16n((ail::cache_base + 2));
    uint16_t vlen = fr16(base_s, (uint16_t)(base_o + voff));  // [bp-0x4]
    {   // 1805..181B compact: move the tail of the cache down over the victim
        uint16_t dst = (uint16_t)(base_o + voff);
        uint16_t src = (uint16_t)(dst + vlen);
        uint16_t cnt = (uint16_t)((uint16_t)(base_o + rd16n(ail::cache_end)) - src);
        for (uint16_t i = 0; i < cnt; i++)
            fw8(base_s, (uint16_t)(dst + i), fr8(base_s, (uint16_t)(src + i)));
    }
    wr8n((uint16_t)(victim + ail::timb_attribs), 0);          // 1820
    wr16n(ail::cache_end, (uint16_t)(rd16n(ail::cache_end) - vlen));
    for (uint16_t di = 0; di < ail::NUM_CHANS; di++) {      // 182E unlink patch maps
        uint8_t t = rd8n((uint16_t)(di + ail::MIDI_timbre));
        if (t != 0xFF && t == (uint8_t)victim)
            wr8n((uint16_t)(di + ail::MIDI_timbre), 0xFF);
    }
    for (uint16_t di = 0; di < 0x80; di++)        // 184E drum maps
        if (rd8n((uint16_t)(di + ail::RBS_timbres)) == (uint8_t)victim)
            wr8n((uint16_t)(di + ail::RBS_timbres), 0xFF);
    for (uint16_t si = 0; si < ail::MAX_TIMBS; si++) {      // 1868 shift later offsets
        if (!(rd8n((uint16_t)(si + ail::timb_attribs)) & 0x80)) continue;
        uint16_t o2 = rd16n((uint16_t)(si * 2 + ail::timb_offsets));
        if (o2 > voff)
            wr16n((uint16_t)(si * 2 + ail::timb_offsets), (uint16_t)(o2 - vlen));
    }
    uint16_t vabs = (uint16_t)(voff + base_o);    // 1892
    for (uint16_t si = 0; si < ail::NUM_SLOTS; si++) {      // 189C live slot pointers
        if (rd8n((uint16_t)(si + ail::S_status)) == ail::FREE) continue;
        uint16_t po = rd16n((uint16_t)(si * 2 + ail::S_timbre_off));
        if (po < vabs) continue;
        if (po == vabs) {                         // its timbre was evicted
            v2_ailnat_release_voice_1b11(si);     // 18B5
            wr8n((uint16_t)(si + ail::S_status), ail::FREE);
        } else {
            wr16n((uint16_t)(si * 2 + ail::S_timbre_off), (uint16_t)(po - vlen));
        }
    }
}

// fn9C 18DB(drv, bank, patch, off, seg): install a timbre into the cache.
void v2_ailnat_fn9C_install_timbre_18db(uint16_t bank, uint16_t patch,
                                                uint16_t off, uint16_t seg) {
    uint16_t slot = v2_ailnat_index_timbre_15e9(
        (uint16_t)(((bank & 0xFF) << 8) | (patch & 0xFF)));   // 18E7
    if (slot == 0xFFFF) {
        if ((off | seg) == 0) return;             // 1900 null source
        uint16_t di;
        for (;;) {
            for (di = 0; di < ail::MAX_TIMBS; di++)         // 190B free slot scan
                if (!(rd8n((uint16_t)(di + ail::timb_attribs)) & 0x80)) break;
            if (di == 0xC0) { nat_delete_lru_1790(); continue; }    // 1930
            uint16_t len = fr16(seg, off);        // 191F word [src]
            uint16_t end = (uint16_t)(len + rd16n(ail::cache_end));    // 1924
            if (end > rd16n(ail::cache_size)) { nat_delete_lru_1790(); continue; }
            uint16_t toff = rd16n(ail::cache_end);         // 1936 xchg
            wr16n(ail::cache_end, end);
            slot = di;
            wr8n((uint16_t)(di + ail::timb_num), (uint8_t)patch);     // 1944
            wr8n((uint16_t)(di + ail::timb_bank), (uint8_t)bank);
            wr8n((uint16_t)(di + ail::timb_attribs), 0x80);
            uint32_t lru = (uint32_t)(rd16n(ail::note_event_l) | ((uint32_t)rd16n(ail::note_event_h) << 16));
            wr16n(ail::note_event_l, (uint16_t)(lru + 1));    // 195F (stamp = pre-inc)
            wr16n(ail::note_event_h, (uint16_t)((lru + 1) >> 16));
            wr16n((uint16_t)(di * 2 + ail::timb_hist_l), (uint16_t)lru);
            wr16n((uint16_t)(di * 2 + ail::timb_hist_h), (uint16_t)(lru >> 16));
            wr16n((uint16_t)(di * 2 + ail::timb_offsets), toff);
            uint16_t dsto = (uint16_t)(rd16n(ail::cache_base) + toff);  // 197A
            uint16_t dsts = rd16n((ail::cache_base + 2));
            for (uint16_t i = 0; i < len; i++)    // 1981 rep movs
                fw8(dsts, (uint16_t)(dsto + i), fr8(seg, (uint16_t)(off + i)));
            break;
        }
    }
    for (uint16_t di = 0; di < ail::NUM_CHANS; di++) {      // 198B relink channels
        if (rd8n((uint16_t)(di + ail::MIDI_program)) != (uint8_t)patch) continue;
        if (rd8n((uint16_t)(di + ail::MIDI_bank)) != (uint8_t)bank) continue;
        wr8n((uint16_t)(di + ail::MIDI_timbre), (uint8_t)slot);
    }
}

// 2A3D(far, count): find the count-th 'FORM XMID' inside a CAT/FORM file.
// Returns the far pointer through *oseg:*ooff (0:0 = not found).
// bx: the caller's register, the handle that is free — for the instruction at 2B1Ah, below.
static void nat_find_seq_2a3d(uint16_t sg, uint16_t so, uint16_t count, uint16_t bx,
                               uint16_t* oseg, uint16_t* ooff) {
    uint16_t cx = (uint16_t)(count + 1);          // 2A46
    for (;;) {                                    // 2A4D top-level scan
        uint16_t t0 = fr16(sg, so), t1 = fr16(sg, (uint16_t)(so + 2));
        if ((t0 == 0x4143 && t1 == 0x2054) ||     // 'CA','T '
            (t0 == 0x4F46 && t1 == 0x4D52)) {     // 'FO','RM'
            if (fr16(sg, (uint16_t)(so + 8)) == 0x4D58 &&     // 'XM'
                fr16(sg, (uint16_t)(so + 0xA)) == 0x4449) {   // 'ID'
                // 2AC5: walk the members
                uint32_t rest = ((uint32_t)fr8(sg, (uint16_t)(so + 4)) << 24)
                              | ((uint32_t)fr8(sg, (uint16_t)(so + 5)) << 16)
                              | ((uint32_t)fr8(sg, (uint16_t)(so + 6)) << 8)
                              |  fr8(sg, (uint16_t)(so + 7));
                rest -= 5;                        // 2ACF
                if (fr16(sg, so) == 0x4F46 && fr16(sg, (uint16_t)(so + 2)) == 0x4D52) {
                    if (cx == 1) { *oseg = sg; *ooff = so; return; }  // 2AE8
                    *oseg = 0; *ooff = 0; return;                     // 2AED
                }
                so = (uint16_t)(so + 0xC);        // 2AEF skip the CAT header
                for (;;) {
                    if (fr16(sg, (uint16_t)(so + 8)) == 0x4D58 &&
                        fr16(sg, (uint16_t)(so + 0xA)) == 0x4449) {   // 2AF2
                        cx = (uint16_t)(cx - 1);  // 2B52 loop
                        if (cx == 0) { *oseg = sg; *ooff = so; return; }  // 2B54
                    }
                    uint32_t csz = ((uint32_t)fr8(sg, (uint16_t)(so + 4)) << 24)
                                 | ((uint32_t)fr8(sg, (uint16_t)(so + 5)) << 16)
                                 | ((uint32_t)fr8(sg, (uint16_t)(so + 6)) << 8)
                                 |  fr8(sg, (uint16_t)(so + 7));
                    csz += 8;                     // 2B0A
                    if ((int32_t)rest < (int32_t)csz) { *oseg = 0; *ooff = 0; return; }   // 2B10 sub / sbb / jl
                    rest -= csz;
                    // 2B1A mov bx, ds (8C DB) — as long as it stands there. A note that ends in the last entry of a
                    // sequence's queue with others sounding takes one off its first byte for each of those (nat_expire_notes_33ee);
                    // what that makes of it, 8Bh down to 84h, leaves bx as it is, and the walk goes on from the handle's
                    // paragraph. (With 83h the instructions behind it fall apart as well, and the original is lost.)
                    const uint16_t from = rd8n(0x2B1A) == 0x8C ? sg : bx;
                    uint32_t lin = ((uint32_t)from << 4) + so + csz;  // 2B1C
                    so = (uint16_t)(lin & 0xF);
                    sg = (uint16_t)(lin >> 4);
                }
            }
            // fall through: skip this whole chunk (e.g. FORM XDIR)
        } else { *oseg = 0; *ooff = 0; return; }  // 2A60 unknown tag
        uint32_t sz = ((uint32_t)fr8(sg, (uint16_t)(so + 4)) << 24)   // 2A7B
                    | ((uint32_t)fr8(sg, (uint16_t)(so + 5)) << 16)
                    | ((uint32_t)fr8(sg, (uint16_t)(so + 6)) << 8)
                    |  fr8(sg, (uint16_t)(so + 7));
        sz += 8;                                  // 2A85
        uint32_t lin = ((uint32_t)sg << 4) + so + sz;                 // 2A8B
        so = (uint16_t)(lin & 0xF);
        sg = (uint16_t)(lin >> 4);
    }
}

// 2B67(handle): reset the sequence state block to the XMID defaults.
static void nat_rewind_seq_2b67(uint16_t handle) {
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    for (uint16_t l = 0; l < ail::FOR_NEST; l++)
        fw16(sg, (uint16_t)(so + ST::FOR_loop_cnt + 2 * l), 0xFFFF);      // loop stack
    for (int bx = ail::NUM_CHANS - 1; bx >= 0; bx--) {           // 2B85
        fw8(sg, (uint16_t)(so + ST::chan_map + bx), (uint8_t)bx);     // identity map
        fw8(sg, (uint16_t)(so + ST::chan_program + bx), 0xFF);
        fw8(sg, (uint16_t)(so + ST::chan_pitch_l + bx), 0xFF);
        fw8(sg, (uint16_t)(so + ST::chan_pitch_h + bx), 0xFF);
        fw8(sg, (uint16_t)(so + ST::chan_indirect + bx), 0xFF);
    }
    for (int bx = ail::ctrl_log::SIZE - 1; bx >= 0; bx--)            // 2BA1 controller rows
        fw8(sg, (uint16_t)(so + ST::chan_controls + bx), 0xFF);
    for (int bx = ail::MAX_NOTES - 1; bx >= 0; bx--)            // 2BAC deferred notes
        fw8(sg, (uint16_t)(so + ST::note_chan + bx), 0xFF);
    fw16(sg, (uint16_t)(so + ST::cur_callback), 0xFFFF);      // 2BB7 callback value
    fw16(sg, (uint16_t)(so + ST::interval_cnt), 0);
    fw16(sg, (uint16_t)(so + ST::note_count), 0);
    fw16(sg, (uint16_t)(so + ST::vol_percent), ail::DEF_SYNTH_VOL);        // volume 100
    fw16(sg, (uint16_t)(so + ST::vol_target), ail::DEF_SYNTH_VOL);
    fw16(sg, (uint16_t)(so + ST::tempo_percent), 0x64);        // tempo 100%
    fw16(sg, (uint16_t)(so + ST::tempo_target), 0x64);
    fw16(sg, (uint16_t)(so + ST::tempo_error), 0);
    fw16(sg, (uint16_t)(so + ST::beat_count), 0);
    fw16(sg, (uint16_t)(so + ST::measure_count), 0);
    fw16(sg, (uint16_t)(so + ST::beat_fraction_l), 0x08D5);      // 2BE9 one beat interval
    fw16(sg, (uint16_t)(so + ST::beat_fraction_h), 0x0002);
    fw16(sg, (uint16_t)(so + ST::time_numerator), 4);           // 4/4
    fw16(sg, (uint16_t)(so + ST::time_fraction_l), 0x08D5);
    fw16(sg, (uint16_t)(so + ST::time_fraction_h), 0x0002);
    fw16(sg, (uint16_t)(so + ST::time_per_beat_l), 0x1200);      // 500000us<<4 (120 bpm)
    fw16(sg, (uint16_t)(so + ST::time_per_beat_h), 0x007A);
}

// fn97 37F6(drv, seq_off, seq_seg, index, state_off, state_seg, tbl_off,
// tbl_seg): register a sequence — find the XMID, bind the state block,
// locate TIMB/RBRN/EVNT and initialize. Returns the handle (0xFFFF = none).
uint16_t v2_ailnat_fn97_register_seq_37f6(uint16_t seq_off, uint16_t seq_seg,
                                                 uint16_t index,
                                                 uint16_t st_off, uint16_t st_seg,
                                                 uint16_t tbl_off, uint16_t tbl_seg) {
    uint16_t handle = 0xFFFF;                     // 3801 free handle scan
    for (uint16_t bx = 0, cx = ail::NSEQS; cx; bx += 4, cx--)
        if (rd16n((uint16_t)(bx + (ail::sequence_state + 2))) == 0) { handle = bx; break; }
    if (handle == 0xFFFF) return 0xFFFF;          // 3814
    uint16_t xg = 0, xo = 0;
    nat_find_seq_2a3d(seq_seg, seq_off, index, handle, &xg, &xo);    // 3827
    if (xg == 0) return 0xFFFF;                   // 382D
    uint16_t si = st_off, sgm = st_seg;           // 3843 lds [bp+0xE]
    wr16n((uint16_t)(handle + ail::sequence_state), si);
    wr16n((uint16_t)(handle + (ail::sequence_state + 2)), sgm);
    fw16(sgm, (uint16_t)(si + 0x2), 0);           // 3850
    fw16(sgm, (uint16_t)(si + 0x6), 0);
    fw16(sgm, (uint16_t)(si + 0xA), 0);
    uint32_t pos = 0xC;                           // [bp-0x4] first member
    for (;;) {                                    // 385F chunk walk
        uint32_t lin = ((uint32_t)xg << 4) + xo + pos;
        uint16_t co = (uint16_t)(lin & 0xF);
        uint16_t cg = (uint16_t)(lin >> 4);
        uint16_t t0 = fr16(cg, co), t1 = fr16(cg, (uint16_t)(co + 2));
        uint32_t csz = ((uint32_t)fr8(cg, (uint16_t)(co + 6)) << 8)   // 3899
                     |  fr8(cg, (uint16_t)(co + 7))
                     | ((uint32_t)fr8(cg, (uint16_t)(co + 5)) << 16)
                     | ((uint32_t)fr8(cg, (uint16_t)(co + 4)) << 24);
        pos += csz + 8;                           // 38A5 next member
        if (t0 == 0x4954 && t1 == 0x424D) {       // 'TI','MB'
            fw16(sgm, si, co);                    // 38C0
            fw16(sgm, (uint16_t)(si + 0x2), cg);
        } else if (t0 == 0x4252 && t1 == 0x4E52) {// 'RB','RN'
            fw16(sgm, (uint16_t)(si + 0x4), co);  // 38D6
            fw16(sgm, (uint16_t)(si + 0x6), cg);
        } else if (t0 == 0x5645 && t1 == 0x544E) {// 'EV','NT'
            fw16(sgm, (uint16_t)(si + 0x16), handle);         // 38F3
            fw16(sgm, (uint16_t)(si + 0x8), co);
            fw16(sgm, (uint16_t)(si + 0xA), cg);
            fw16(sgm, (uint16_t)(si + 0x12), tbl_off);        // 38FF
            fw16(sgm, (uint16_t)(si + 0x14), tbl_seg);
            fw16(sgm, (uint16_t)(si + 0x1C), 0);
            fw16(sgm, (uint16_t)(si + 0x18), 0);
            fw16(sgm, (uint16_t)(si + 0x1A), 0);
            wr16n(ail::sequence_count, (uint16_t)(rd16n(ail::sequence_count) + 1));     // 3917
            nat_rewind_seq_2b67(handle);        // 3920
            return handle;                        // 3926
        }
    }
}

// fn AB 3A15(drv, handle): stop — a playing sequence only: its notes flushed, the cleanup, status = stopped.
void v2_ailnat_fnAB_stop_seq_3a15(uint16_t handle) {
    if (handle == 0xFFFF) return;
    if (rd16n((uint16_t)(handle + (ail::sequence_state + 2))) == 0) return;      // 3A25
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    if (fr16(sg, (uint16_t)(so + ST::status)) != ail::SEQ_PLAYING) return;         // 3A32
    v2_ailnat_flush_note_queue_2ca0(sg, so);       // 3A3B
    v2_ailnat_reset_sequence_2cf4(sg, so);           // 3A44
    fw16(sg, (uint16_t)(so + ST::status), ail::SEQ_STOPPED);           // 3A4A stopped
}
// fn AA 3980(drv, handle): start — stop if playing, defaults, cursor to
// EVNT data (+8, normalized), status = playing.
void v2_ailnat_fnAA_start_seq_3980(uint16_t handle) {
    if (handle == 0xFFFF) return;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    if (fr16(sg, (uint16_t)(so + ST::status)) == ail::SEQ_PLAYING)     // 3995 playing
        v2_ailnat_fnAB_stop_seq_3a15(handle);         // 39A9
    nat_rewind_seq_2b67(handle);                // 39B3
    uint32_t lin = ((uint32_t)fr16(sg, (uint16_t)(so + (ST::EVNT + 2))) << 4)
                 + fr16(sg, (uint16_t)(so + ST::EVNT)) + 8;        // 39B9 EVNT+8
    fw16(sg, (uint16_t)(so + ST::EVNT_ptr), (uint16_t)(lin & 0xF));
    fw16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2)), (uint16_t)(lin >> 4));
    fw16(sg, (uint16_t)(so + ST::status), ail::SEQ_PLAYING);           // 39FF playing
    fw16(sg, (uint16_t)(so + ST::seq_started), 1);           // was-started
}

// 2DA7(seq): resume support — re-lock remapped channels, replay the
// per-sequence controller shadows and program/pitch images.
static void nat_restore_sequence_2da7(uint16_t sg, uint16_t so) {
    for (uint16_t di = 0; di < ail::NUM_CHANS; di++) {      // 2DB3 channel locks
        uint8_t l = fr8(sg, (uint16_t)(so + (ST::chan_controls + ail::ctrl_log::C_LOCK) + di));
        if (l == 0xFF) continue;
        if ((int8_t)l < 0x40) continue;
        uint16_t r = v2_ailnat_fnBF_lock_channel_3e20();           // 2DCF
        r = (uint16_t)(r - 1);
        if (r == 0xFFFF) r = di;
        fw8(sg, (uint16_t)(so + ST::chan_map + di), (uint8_t)r);
    }
    for (uint16_t row = 0; row < ail::NUM_CONTROLS; row++) {      // 2DE8 controller replay
        uint8_t ctl = rd8n((uint16_t)(row + ail::logged_ctrls));
        if (ctl == ail::CHAN_LOCK) continue;      // 2DF5 remap done above
        uint8_t roff = rd8n((uint16_t)(ctl + ail::ctrl_hash));
        for (uint16_t di = 0; di < ail::NUM_CHANS; di++) {
            uint8_t v = fr8(sg, (uint16_t)(so + ST::chan_controls + roff + di));
            if (v == 0xFF) continue;
            v2_ailnat_xmidi_control_2ee9(sg, so, di, ctl, v);     // 2E1D
        }
    }
    for (uint16_t di = 0; di < ail::NUM_CHANS; di++) {      // 2E32 pitch + program
        uint8_t lo = fr8(sg, (uint16_t)(so + ST::chan_pitch_l + di));
        if (lo != 0xFF) {
            uint8_t hi = fr8(sg, (uint16_t)(so + ST::chan_pitch_h + di));
            if (hi != 0xFF) {
                uint16_t st = (uint16_t)(fr8(sg, (uint16_t)(so + ST::chan_map + di)) | 0xE0);
                v2_ailnat_send_midi_message_2629(st, lo, hi);  // 2E53
            }
        }
        uint8_t pr = fr8(sg, (uint16_t)(so + ST::chan_program + di));
        if (pr != 0xFF) {
            uint16_t st = (uint16_t)(fr8(sg, (uint16_t)(so + ST::chan_map + di)) | 0xC0);
            v2_ailnat_send_midi_message_2629(st, pr, 0);       // 2E77
        }
    }
}

// fn AD 3A5B(drv, handle): resume a stopped-but-started sequence.
void v2_ailnat_fnAD_resume_seq_3a5b(uint16_t handle) {
    if (handle == 0xFFFF) return;
    if (rd16n((uint16_t)(handle + (ail::sequence_state + 2))) == 0) return;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    if (fr16(sg, (uint16_t)(so + ST::status)) != ail::SEQ_STOPPED) return;         // 3A78
    if (fr16(sg, (uint16_t)(so + ST::seq_started)) == 0) return;         // 3A7E
    nat_restore_sequence_2da7(sg, so);                // 3A87
    fw16(sg, (uint16_t)(so + ST::status), ail::SEQ_PLAYING);
}

// fn AE 3A9E(drv, handle): status word.
uint16_t v2_ailnat_fnAE_get_seq_status_3a9e(uint16_t handle) {
    if (handle == 0xFFFF) return 0xFFFF;          // ax unchanged in orig
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    return fr16(sg, (uint16_t)(so + ST::status));
}

// fn B0 3C31 / fn AF 3C57: tempo percent / volume getters.
uint16_t v2_ailnat_fnB0_get_rel_tempo_3c31(uint16_t handle) {
    if (handle == 0xFFFF) return 0xFFFF;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    return fr16(sg, (uint16_t)(so + ST::tempo_percent));
}
uint16_t v2_ailnat_fnAF_get_rel_volume_3c57(uint16_t handle) {
    if (handle == 0xFFFF) return 0xFFFF;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    return fr16(sg, (uint16_t)(so + ST::vol_percent));
}

// 32D3(lo, hi, div_lo, div_hi): unsigned 32/32 divide (shift-subtract),
// with the 16-bit DIV fast path of the original.
static uint32_t nat_ul_divide_32d3(uint32_t dividend, uint32_t divisor) {
    uint16_t ax = (uint16_t)dividend, dx = (uint16_t)(dividend >> 16);
    uint16_t bx = (uint16_t)divisor,  cx = (uint16_t)(divisor >> 16);
    if (cx == 0 && (dx == 0 || bx == 0)) {        // 32E5..32EF
        // div bx (16-bit): quotient must fit — in-domain dx < bx
        uint32_t q = ((uint32_t)dx << 16 | ax) / bx;
        return (uint16_t)q;                       // dx = 0
    }
    uint16_t si = 0, di = 0;                      // remainder
    for (int i = 0; i < 0x20; i++) {              // 32F3
        uint32_t acc = ((uint32_t)dx << 16) | ax;
        uint32_t rem = ((uint32_t)di << 16) | si;
        uint32_t nacc = (acc << 1) & 0xFFFFFFFFu;
        rem = ((rem << 1) | (acc >> 31)) & 0xFFFFFFFFu;
        ax = (uint16_t)nacc; dx = (uint16_t)(nacc >> 16);
        si = (uint16_t)rem;  di = (uint16_t)(rem >> 16);
        if (rem >= divisor) {                     // 3302..330A
            rem -= divisor;
            si = (uint16_t)rem; di = (uint16_t)(rem >> 16);
            ax = (uint16_t)(ax + 1);              // 3310 quotient bit
        }
    }
    return ((uint32_t)dx << 16) | ax;
}

// fn B2 3C7D / fn B1 3CF1: set tempo / volume target with a millisecond
// ramp (step = 10*ms / |diff| through the shared divider).
void v2_ailnat_fnB2_set_rel_tempo_3c7d(uint16_t handle, uint16_t target,
                                              uint16_t ms) {
    if (handle == 0xFFFF) return;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    fw16(sg, (uint16_t)(so + ST::tempo_target), target);      // 3C95
    if (ms == 0) { fw16(sg, (uint16_t)(so + ST::tempo_percent), target); return; }   // 3CE2
    int16_t diff = (int16_t)(target - fr16(sg, (uint16_t)(so + ST::tempo_percent)));
    if (diff == 0) return;                        // 3CA4
    uint16_t ad = (uint16_t)(diff < 0 ? -diff : diff);        // cwd/xor/sub
    uint32_t q = nat_ul_divide_32d3((uint32_t)10 * ms, ad);      // 3CC1
    if (q == 0) q = 1;                            // 3CCB
    fw16(sg, (uint16_t)(so + ST::tempo_period_l), (uint16_t)q);
    fw16(sg, (uint16_t)(so + ST::tempo_period_h), (uint16_t)(q >> 16));
    fw16(sg, (uint16_t)(so + ST::tempo_accum_l), 0);
    fw16(sg, (uint16_t)(so + ST::tempo_accum_h), 0);
}
void v2_ailnat_fnB1_set_rel_volume_3cf1(uint16_t handle, uint16_t target,
                                               uint16_t ms) {
    if (handle == 0xFFFF) return;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    fw16(sg, (uint16_t)(so + ST::vol_target), target);      // 3D09
    if (ms == 0) {                                // 3D56 instant
        fw16(sg, (uint16_t)(so + ST::vol_percent), target);
        v2_ailnat_xmidi_volume_2e8a(sg, so);
        return;
    }
    int16_t diff = (int16_t)(target - fr16(sg, (uint16_t)(so + ST::vol_percent)));
    if (diff == 0) return;
    uint16_t ad = (uint16_t)(diff < 0 ? -diff : diff);
    uint32_t q = nat_ul_divide_32d3((uint32_t)10 * ms, ad);      // 3D35
    if (q == 0) q = 1;
    fw16(sg, (uint16_t)(so + ST::vol_period_l), (uint16_t)q);
    fw16(sg, (uint16_t)(so + ST::vol_period_h), (uint16_t)(q >> 16));
    fw16(sg, (uint16_t)(so + ST::vol_accum_l), 0);
    fw16(sg, (uint16_t)(so + ST::vol_accum_h), 0);
}

// ---------------------------------------------------------------------------
// Non-game fns — the rest of the blob's fn table, ported for
// 100% surface coverage.
// ---------------------------------------------------------------------------
// fn96 3797: sequence state block size (the 0x208-byte struct).
uint16_t v2_ailnat_fn96_get_state_size_3797(void) { return 0x208; }

// fnBD 37AE(drv, cb_off, cb_seg): install the XMIDI trigger callback.
// The blob stores the CALLER's DS at cs:0x2955 — in the interpreter world
// that is the fn-frame ds (the blob paragraph), so the judged image carries
// the same convention through caller_ds.
void v2_ailnat_fnBD_install_callback_37ae(uint16_t cb_off, uint16_t cb_seg,
                                           uint16_t caller_ds) {
    wr16n(ail::trigger_ds, caller_ds);                     // 37B6 mov cs:0x2955,ds
    wr16n(ail::trigger_fn, cb_off);
    wr16n((ail::trigger_fn + 2), cb_seg);
}

// fnBA 27E6(drv, stat, d1, d2): send_cv_msg — an explicit Channel Voice message: the three words go to the MIDI
// dispatcher as they came, with the interrupts held off around the call.
void v2_ailnat_fnBA_send_cv_msg_27e6(uint16_t stat, uint16_t d1, uint16_t d2) {
    // 27EC pushf / 27ED cli — the port has no interrupt to hold off: a call and a tick never interleave
    v2_ailnat_send_midi_message_2629(stat, d1, d2);            // 27EE push [bp+0Ch] / 27F1 push [bp+0Ah] / 27F4 push [bp+8] / 27F8 call 2629 / 27FB add sp,6
    // 27FE POP_F — the flags as the caller had them
}

// fnBB 280A send_sysex_msg / fnBC 280F write_display: this driver has neither a System Exclusive receiver nor a
// display — the two procedures are empty in the blob (push bp; mov bp,sp; pop bp; retf).
void v2_ailnat_fnBB_send_sysex_msg_280a(void) {}
void v2_ailnat_fnBC_write_display_280f(void) {}

// 15D0: OPL3 disable (NEW bit off).
static void nat_shutdown_synth_15d0(void) {
    nat_update_reg_13df(0x05, 0x01, 0x00);          // 15D5 bx=0x105, cl=0
}

// fn68 3709(drv, x, y): uninstall — stop+release every registered sequence,
// re-init the register file, the (stubbed) BC call, OPL3 off, installed=0.
void v2_ailnat_fn68_shutdown_driver_3709(uint16_t x, uint16_t y) {
    (void)x; (void)y;
    if (rd16n(ail::init_OK) == 0) return;               // 3714 not installed
    uint16_t left = rd16n(ail::sequence_count);                // 3721
    if (left != 0) {
        uint16_t bx = 0;
        for (;;) {
            uint16_t cur = bx; bx = (uint16_t)(bx + 4);
            if (rd16n((uint16_t)(cur + (ail::sequence_state + 2))) == 0) continue;
            v2_ailnat_fnAB_stop_seq_3a15(cur);        // 3746
            v2_ailnat_fn98_release_seq_393c(cur);   // 3758
            left = (uint16_t)(left - 1);          // 375E
            if (left == 0) break;
        }
    }
    nat_reset_synth_1582();                         // 3763 silence the chip
    v2_ailnat_fnBC_write_display_280f();                   // 3778 (no-op in this blob)
    nat_shutdown_synth_15d0();                          // 377F
    wr16n(ail::init_OK, 0);                             // 3782
}

// fn9D 161C / fn9E 1662: lock / unlock a cached timbre (bank,patch);
// (0xFF,0xFF) applies to every slot.
void v2_ailnat_fn9D_protect_timbre_161c(uint16_t bank, uint16_t patch) {
    uint16_t key = (uint16_t)(((bank & 0xFF) << 8) | (patch & 0xFF));
    if (key == 0xFFFF) {                          // 162A all slots
        for (uint16_t bx = 0; bx < ail::MAX_TIMBS; bx++)
            wr8n((uint16_t)(bx + ail::timb_attribs), (uint8_t)(rd8n((uint16_t)(bx + ail::timb_attribs)) | 0x40));
        return;
    }
    uint16_t r = v2_ailnat_index_timbre_15e9(key);
    if (r == 0xFFFF) return;
    wr8n((uint16_t)(r + ail::timb_attribs), (uint8_t)(rd8n((uint16_t)(r + ail::timb_attribs)) | 0x40));
}
void v2_ailnat_fn9E_unprotect_timbre_1662(uint16_t bank, uint16_t patch) {
    uint16_t key = (uint16_t)(((bank & 0xFF) << 8) | (patch & 0xFF));
    if (key == 0xFFFF) {
        for (uint16_t bx = 0; bx < ail::MAX_TIMBS; bx++)
            wr8n((uint16_t)(bx + ail::timb_attribs), (uint8_t)(rd8n((uint16_t)(bx + ail::timb_attribs)) & 0xBF));
        return;
    }
    uint16_t r = v2_ailnat_index_timbre_15e9(key);
    if (r == 0xFFFF) return;
    wr8n((uint16_t)(r + ail::timb_attribs), (uint8_t)(rd8n((uint16_t)(r + ail::timb_attribs)) & 0xBF));
}

// fn9F 16A8: cache offset of a loaded timbre, plus one (0 = not cached).
uint16_t v2_ailnat_fn9F_timbre_status_16a8(uint16_t bank, uint16_t patch) {
    uint16_t key = (uint16_t)(((bank & 0xFF) << 8) | (patch & 0xFF));
    uint16_t r = v2_ailnat_index_timbre_15e9(key);   // 16B8
    uint16_t ax = r;
    if (r != 0xFFFF) ax = rd16n((uint16_t)(r * 2 + ail::timb_offsets));   // 16C7
    return (uint16_t)(ax + 1);                    // 16CC inc ax
}

// fnB3 3AC4 / fnB4 3AEA: metronome beat / measure getters.
uint16_t v2_ailnat_fnB3_get_beat_count_3ac4(uint16_t handle) {
    if (handle == 0xFFFF) return 0xFFFF;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    return fr16(sg, (uint16_t)(so + ST::beat_count));
}
uint16_t v2_ailnat_fnB4_get_bar_count_3aea(uint16_t handle) {
    if (handle == 0xFFFF) return 0xFFFF;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    return fr16(sg, (uint16_t)(so + ST::measure_count));
}

// fnC0 3B10(drv, handle, ch, newch) / fnC2 3B3C(drv, handle, ch): channel
// map setter / getter (1-based channels on the API side).
void v2_ailnat_fnC0_map_seq_channel_3b10(uint16_t handle, uint16_t ch,
                                            uint16_t newch) {
    if (handle == 0xFFFF) return;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    fw8(sg, (uint16_t)(so + ST::chan_map + (uint16_t)(ch - 1)), (uint8_t)(newch - 1));
}
uint16_t v2_ailnat_fnC2_true_seq_channel_3b3c(uint16_t handle, uint16_t ch) {
    if (handle == 0xFFFF) return 0xFFFF;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    return (uint16_t)(fr8(sg, (uint16_t)(so + ST::chan_map + (uint16_t)(ch - 1))) + 1);
}

// fnB5 3B69(drv, handle, branch_id): XMIDI branch — look the id up in the
// RBRN chunk, point the event cursor at the target (offset+8 inside EVNT,
// normalized), reset the delta, flush the pending notes, clear the loops.
void v2_ailnat_fnB5_branch_index_3b69(uint16_t handle, uint16_t id) {
    if (handle == 0xFFFF) return;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    if (fr16(sg, (uint16_t)(so + (ST::RBRN + 2))) == 0) return;          // 3B81 no RBRN
    uint16_t ro = fr16(sg, (uint16_t)(so + ST::RBRN));
    uint16_t rg = fr16(sg, (uint16_t)(so + (ST::RBRN + 2)));
    if (fr16(rg, ro) != 0x4252) return;           // 'RB'
    if (fr16(rg, (uint16_t)(ro + 0x2)) != 0x4E52) return;     // 'RN'
    uint16_t cx = fr16(rg, (uint16_t)(ro + 0x8)); // entry count
    uint16_t di = (uint16_t)(ro + 0xA);           // 3BA6
    for (;;) {
        if (fr8(rg, di) == (uint8_t)id) break;    // 3BAC
        di = (uint16_t)(di + 6);
        cx = (uint16_t)(cx - 1);
        if (cx == 0) return;                      // 3BB4 loop exhausted
    }
    uint32_t off = (uint32_t)(fr16(rg, (uint16_t)(di + 0x2))
                 | ((uint32_t)fr16(rg, (uint16_t)(di + 0x4)) << 16));
    off += 8;                                     // 3BC0
    uint32_t lin = ((uint32_t)fr16(sg, (uint16_t)(so + (ST::EVNT + 2))) << 4)
                 + fr16(sg, (uint16_t)(so + ST::EVNT)) + off;      // 3BC6 EVNT base
    fw16(sg, (uint16_t)(so + ST::EVNT_ptr), (uint16_t)(lin & 0xF));    // 3C01
    fw16(sg, (uint16_t)(so + (ST::EVNT_ptr + 2)), (uint16_t)(lin >> 4));
    fw16(sg, (uint16_t)(so + ST::interval_cnt), 0);           // 3C07
    v2_ailnat_flush_note_queue_2ca0(sg, so);       // 3C0F
    for (uint16_t l = 0; l < ail::FOR_NEST; l++)              // 3C15 loop stack
        fw16(sg, (uint16_t)(so + ST::FOR_loop_cnt + 2 * l), 0xFFFF);
}

// fnB6 3D6E(drv, handle, ch, ctl): controller shadow getter (sign-extended;
// 0x77 reads the callback value cell).
uint16_t v2_ailnat_fnB6_get_control_val_3d6e(uint16_t handle, uint16_t ch,
                                                uint16_t ctl) {
    if (handle == 0xFFFF) return 0xFFFF;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    if (ctl == ail::CALLBACK_TRIG)                // 3D88
        return fr16(sg, (uint16_t)(so + ST::cur_callback));
    uint8_t row = rd8n((uint16_t)((ctl & 0xFF) + ail::ctrl_hash));    // 3D92
    if (row == 0xFF) return 0xFFFF;               // ax unchanged (0xFFFF)
    uint16_t bx = (uint16_t)((uint16_t)(row + ch) - 1);       // 3D9C..3D9F
    return (uint16_t)(int16_t)(int8_t)fr8(sg, (uint16_t)(so + ST::chan_controls + bx)); // cbw
}

// fnB7 3DB1(drv, handle, ch, ctl, val): controller setter through the
// XMIDI interceptor (channel is 1-based on the API side).
void v2_ailnat_fnB7_set_control_val_3db1(uint16_t handle, uint16_t ch,
                                            uint16_t ctl, uint16_t val) {
    if (handle == 0xFFFF) return;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    v2_ailnat_xmidi_control_2ee9(sg, so, (uint16_t)(ch - 1), ctl, val);   // 3DD4
}

// fnB9 3DE6(drv, handle, ch): count the deferred notes of a channel.
uint16_t v2_ailnat_fnB9_get_chan_notes_3de6(uint16_t handle, uint16_t ch) {
    if (handle == 0xFFFF) return 0xFFFF;
    uint16_t so = rd16n((uint16_t)(handle + ail::sequence_state));
    uint16_t sg = rd16n((uint16_t)(handle + (ail::sequence_state + 2)));
    uint16_t ax = 0;
    uint8_t cl = (uint8_t)(ch - 1);               // 3E06
    for (uint16_t bx = 0; bx < ail::MAX_NOTES; bx++)
        if (fr8(sg, (uint16_t)(so + ST::note_chan + bx)) == cl) ax = (uint16_t)(ax + 1);
    return ax;
}

// The self-test of this port against the interpreter (V2_AILNAT_SELFTEST=1): compiled in test mode only.
#ifndef V2_ONLY
#include "v2_ail_native_selftest.inc"
#endif
