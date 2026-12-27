// v2_ail_native_selftest.inc — the native sequencer's self-test: randomized unit sweeps of every ported function
// against the interpreter on an identical data image (V2_AILNAT_SELFTEST=1, run once after the AIL boot; any
// mismatch is reported and fails it). A part of v2_ail_native.cpp's translation unit in test mode: the file
// includes this one at its end under #ifndef V2_ONLY — the sweeps reach its static state, and the game is built
// without them (tests/ailnat_selftest.sh runs it on the canon binary).

// ---------------------------------------------------------------------------
// Self-test vs the interpreter (armed by V2_AILNAT_SELFTEST=1 after boot).
// ---------------------------------------------------------------------------

// OUT capture buffers (interp vs native)
static struct { uint16_t port; uint8_t val; } g_cap[2][4096];
static int g_capn[2]; static int g_capw = 0;
static void cap_out(uint16_t port, uint8_t val) {
    if (g_capn[g_capw] < 4096) g_cap[g_capw][g_capn[g_capw]++] = { port, val };
}
static uint8_t cap_in(uint16_t) { return 0; }

// far fixture: the unit sweeps point cs:0xD0B into the blob arena itself,
// so the native far view IS the native image at the same offsets. Sequence
// fixtures live in a separate 64K "game memory" segment range (para
// SEQFIX_PARA..+0xFFF, resolved linearly like the interp's mapped ranges) —
// one copy per executor so the judged runs can't contaminate each other.
// The range has to be nobody else's in the interpreter's map: it was the
// timbre bank's once (v2_ail_interp.cpp BANK_PARA), the port read nothing at
// all there, and for four months the sequencer's sweeps held two drivers
// against each other that found no sequence to play (`served` below).
static uint16_t g_fix_seg = 0;
static const uint16_t SEQFIX_PARA = 0xB000;
static uint8_t g_seqfix_i[0x10000];   // mapped into the interpreter
static uint8_t g_seqfix_n[0x10000];   // the native far view
static uint8_t nat_far_fixture_rd(uint16_t seg, uint16_t off) {
    if (seg == g_fix_seg) return g_natw->mem[off];
    uint32_t d = (uint32_t)(uint16_t)(seg - SEQFIX_PARA) << 4;
    if (seg >= SEQFIX_PARA && d + off < sizeof(g_seqfix_n))
        return g_seqfix_n[d + off];
    return 0;
}
static void nat_far_fixture_wr(uint16_t seg, uint16_t off, uint8_t val) {
    uint32_t d = (uint32_t)(uint16_t)(seg - SEQFIX_PARA) << 4;
    if (seg >= SEQFIX_PARA && d + off < sizeof(g_seqfix_n))
        g_seqfix_n[d + off] = val;
}

static uint32_t xr = 0x12345678;   // deterministic LCG for the sweeps
static uint32_t xrnd() { xr = xr * 1103515245u + 12345u; return xr >> 8; }

int v2_ailnat_selftest(void) {
    uint32_t isz = 0;
    uint8_t* idata = v2_ail_interp_data_raw(&isz);
    if (!idata || !isz) { fprintf(stderr, "AILNAT: no interp data\n"); return 0; }
    uint8_t* const live = g_natw->mem; const uint32_t live_size = g_natw->size;   // the game's driver: given back at the end
    v2_ailnat_load(idata, isz);
    // the sweeps randomize live driver state — snapshot the whole image and
    // restore it at the end so the diagnostic run stays non-destructive
    // The shadow blob lives in a full 64K arena (drv_copy) even though the
    // file itself is shorter — snapshot the whole arena so far fixtures
    // planted above the blob are part of the judged image too.
    static uint8_t isave[0x10000];
    uint32_t isave_n = 0x10000;
    memcpy(isave, idata, isave_n);

    void (*old_o)(uint16_t, uint8_t); uint8_t (*old_i)(uint16_t);
    v2_ail_interp_get_io_hooks(&old_o, &old_i);
    int fails = 0, cases = 0;

    // --- 13A8 / 13C4: OUT-stream equality over randomized args -------------
    for (int t = 0; t < 512; t++) {
        uint8_t op = (uint8_t)(xrnd() % 0x24);      // operator/voice index domain
        uint8_t rb = (uint8_t)(xrnd() & 0xFF);
        uint8_t vl = (uint8_t)(xrnd() & 0xFF);
        int use_voice = t & 1;
        g_capn[0] = g_capn[1] = 0;
        g_capw = 0;
        v2_ail_interp_set_io_hooks(cap_out, cap_in);
        {
            uint16_t args[3] = { op, rb, vl };
            v2_ail_interp_call(use_voice ? 0x13C4 : 0x13A8, args, 3);
        }
        v2_ail_interp_set_io_hooks(old_o, old_i);
        g_capw = 1;
        nat_out_fn so = g_natw->out; nat_in_fn si_ = g_natw->in;
        g_natw->out = cap_out; g_natw->in = cap_in;
        if (use_voice) v2_ailnat_send_byte_13c4(op, rb, vl);
        else           v2_ailnat_write_register_13a8(op, rb, vl);
        g_natw->out = so; g_natw->in = si_;
        cases++;
        if (g_capn[0] != g_capn[1] ||
            memcmp(g_cap[0], g_cap[1], sizeof(g_cap[0][0]) * g_capn[0]) != 0) {
            fails++;
            if (fails <= 4)
                fprintf(stderr, "AILNAT-DIFF %s op=%02X rb=%02X vl=%02X: "
                        "i[%d]=%03X/%02X n[%d]=%03X/%02X\n",
                        use_voice ? "13C4" : "13A8", op, rb, vl,
                        g_capn[0], g_cap[0][0].port, g_cap[0][0].val,
                        g_capn[1], g_cap[1][0].port, g_cap[1][0].val);
        }
    }

    // --- 15E9: slot search over randomized tables --------------------------
    for (int t = 0; t < 512; t++) {
        for (int s = 0; s < 0xC0; s++) {
            idata[0xC4B + s] = (uint8_t)(xrnd() & 0xFF);
            idata[0xACB + s] = (uint8_t)(xrnd() & 0x0F);
            idata[0xB8B + s] = (uint8_t)(xrnd() & 0x7F);
        }
        memcpy(g_natw->mem + 0xC4B, idata + 0xC4B, 0xC0);
        memcpy(g_natw->mem + 0xACB, idata + 0xACB, 0xC0);
        memcpy(g_natw->mem + 0xB8B, idata + 0xB8B, 0xC0);
        uint16_t ax = (uint16_t)(((xrnd() & 0x0F) << 8) | (xrnd() & 0x7F));
        uint16_t args[1] = { ax };
        uint16_t ri = v2_ail_interp_call(0x15E9, args, 1);
        uint16_t rn = v2_ailnat_index_timbre_15e9(ax);
        cases++;
        if (ri != rn) {
            fails++;
            if (fails <= 4)
                fprintf(stderr, "AILNAT-DIFF 15E9 ax=%04X: i=%04X n=%04X\n", ax, ri, rn);
        }
    }

    // --- 1B7C: register updater over randomized slot/channel/layer state ---
    for (int t = 0; t < 512; t++) {
        uint16_t sl = (uint16_t)(xrnd() % 0x14);
        memcpy(idata, isave, isave_n);   // hermetic case: pristine code+data
        // slot-state region (0xD95..0xE98: mode, voice, channel word, note,
        // transpose, B0 image, key image, dirty mask, controller offsets...)
        for (uint32_t a = 0xD95; a < 0xE99; a++) idata[a] = (uint8_t)(xrnd() & 0xFF);
        // both parameter layers + the per-channel controller rows
        for (uint32_t a = 0xE99; a < 0x1269; a++) idata[a] = (uint8_t)(xrnd() & 0xFF);
        idata[0xD1C] = (uint8_t)(xrnd() & 0xFF);       // 4-op connection image
        // voice byte: mostly the real domain 0..8; 0xFF = early exit; raw
        // bytes cover the out-of-domain reads too (identical on both sides)
        uint32_t vr = xrnd();
        if ((t & 7) == 0)      idata[0xDBD + sl] = 0xFF;
        else if ((t & 7) == 1) idata[0xDBD + sl] = (uint8_t)(vr & 0xFF);
        else                   idata[0xDBD + sl] = (uint8_t)(vr % 9);
        idata[0xDA9 + sl] = (uint8_t)(xrnd() & 0x3);   // voice mode 0..3
        memcpy(g_natw->mem, idata, isave_n);                 // identical full images
        g_capn[0] = g_capn[1] = 0;
        g_capw = 0;
        v2_ail_interp_set_io_hooks(cap_out, cap_in);
        { uint16_t args[1] = { sl }; v2_ail_interp_call(0x1B7C, args, 1); }
        v2_ail_interp_set_io_hooks(old_o, old_i);
        g_capw = 1;
        nat_out_fn so = g_natw->out; nat_in_fn si_ = g_natw->in;
        g_natw->out = cap_out; g_natw->in = cap_in;
        v2_ailnat_update_voice_1b7c(sl);
        g_natw->out = so; g_natw->in = si_;
        cases++;
        int bad = (g_capn[0] != g_capn[1] ||
                   memcmp(g_cap[0], g_cap[1], sizeof(g_cap[0][0]) * g_capn[0]) != 0);
        // whole-image equality (code included) — in-domain writes must match
        if (!bad) bad = memcmp(g_natw->mem, idata, isave_n) != 0;
        if (bad) {
            fails++;
            if (fails <= 4)
                fprintf(stderr, "AILNAT-DIFF 1B7C sl=%u outs i=%d n=%d mask i=%02X n=%02X e5d i=%02X n=%02X\n",
                        sl, g_capn[0], g_capn[1],
                        idata[0xE49 + sl], g_natw->mem[0xE49 + sl],
                        idata[0xE5D + sl], g_natw->mem[0xE5D + sl]);
        }
    }

    // --- 1A5A / 1B11 / 2155: voice management over randomized rings --------
    // Domain = the driver's own invariants (24E4/1A5A only ever produce
    // these): channel byte 0..15, voices 0..0x11 or 0xFF. Out-of-domain
    // bytes would aim cs:[ch+0x1339]/cs:[v+0x1349] writes into blob CODE —
    // the interp then executes the corrupted bytes while the native port
    // doesn't run from the image, so the judged outcomes can't stay equal.
    for (int t = 0; t < 512; t++) {
        memcpy(idata, isave, isave_n);   // hermetic case: pristine code+data
        // both parameter layers + per-channel controller rows
        for (uint32_t a = 0xE99; a < 0x1269; a++) idata[a] = (uint8_t)(xrnd() & 0xFF);
        idata[0xD1C] = (uint8_t)(xrnd() & 0xFF);
        // ring cursors + channel counts + voice occupancy + score rows
        idata[0xD18] = (uint8_t)(xrnd() % 0x12); idata[0xD19] = 0;
        idata[0xD1A] = (uint8_t)(xrnd() % 0x6);  idata[0xD1B] = 0;
        for (uint32_t a = 0x1339; a < 0x1390; a++) idata[a] = (uint8_t)(xrnd() & 0xFF);
        // slot rows: active, voice, mode, channel (low nibble), note,
        // transpose, velocity, sustain, dirty mask, B0/key/stereo images
        for (uint16_t sl2 = 0; sl2 < 0x14; sl2++) {
            idata[0xD95 + sl2] = (uint8_t)(xrnd() & 1);
            uint32_t vv = xrnd();
            idata[0xDBD + sl2] = (vv & 2) ? 0xFF : (uint8_t)(vv % 0x12);
            idata[0xDA9 + sl2] = (uint8_t)(xrnd() & 0x3);
            idata[0xDD1 + sl2] = (uint8_t)(xrnd() & 0x0F);
            idata[0xDE5 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE0D + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE21 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE35 + sl2] = (uint8_t)(xrnd() & 1);
            idata[0xE49 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE5D + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE71 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE85 + sl2] = (uint8_t)(xrnd() & 0xFF);
        }
        // occupancy ring in-domain: free (0xFF) or a channel key 0..15
        for (uint32_t a = 0x1349; a < 0x135B; a++)
            idata[a] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() & 0x0F);
        // domain guard for the steal selection (see v2_ailnat_update_priority_2155):
        // one active voiced slot on a 4-op-capable voice keeps the original's
        // uninitialized victim locals always-assigned
        uint8_t cap = 0;
        for (uint8_t v = 0; v < 0x12; v++) if (idata[0x5D7 + v]) { cap = v; break; }
        idata[0xD95 + 0] = 1; idata[0xDBD + 0] = cap; idata[0xDA9 + 0] = 1;
        memcpy(g_natw->mem, idata, isave_n);                 // identical full images
        uint16_t sl = (uint16_t)(xrnd() % 0x14);
        int op = (int)(xrnd() % 3);
        g_capn[0] = g_capn[1] = 0;
        g_capw = 0;
        v2_ail_interp_set_io_hooks(cap_out, cap_in);
        { uint16_t args[1] = { sl };
          v2_ail_interp_call(op == 0 ? 0x1A5A : op == 1 ? 0x1B11 : 0x2155,
                             args, op == 2 ? 0 : 1); }
        v2_ail_interp_set_io_hooks(old_o, old_i);
        g_capw = 1;
        nat_out_fn so = g_natw->out; nat_in_fn si_ = g_natw->in;
        g_natw->out = cap_out; g_natw->in = cap_in;
        if (op == 0)      v2_ailnat_assign_voice_1a5a(sl);
        else if (op == 1) v2_ailnat_release_voice_1b11(sl);
        else              v2_ailnat_update_priority_2155();
        g_natw->out = so; g_natw->in = si_;
        cases++;
        int bad = (g_capn[0] != g_capn[1] ||
                   memcmp(g_cap[0], g_cap[1], sizeof(g_cap[0][0]) * g_capn[0]) != 0);
        if (!bad) bad = memcmp(g_natw->mem, idata, isave_n) != 0;
        if (bad) {
            fails++;
            if (fails <= 4) {
                uint32_t da = 0;
                for (uint32_t a = 0; a < isave_n; a++)
                    if (g_natw->mem[a] != idata[a]) { da = a; break; }
                fprintf(stderr, "AILNAT-DIFF vmgmt op=%d sl=%u outs i=%d n=%d first-diff @%04X i=%02X n=%02X\n",
                        op, sl, g_capn[0], g_capn[1], da,
                        da ? idata[da] : 0, da ? g_natw->mem[da] : 0);
            }
        }
    }

    // --- MIDI layer: 2629/24E4/2477/25EE/2384/2299 over event streams ------
    // Timbre fixtures are planted INSIDE the 64K blob arena (above the code,
    // at 0x8000+) with cs:0xD0B pointing at them through the arena's own
    // paragraph — the interpreter resolves them natively and the far hook
    // gives the native port the identical view.
    g_fix_seg = v2_ail_interp_drv_para();
    v2_ailnat_set_far_read(nat_far_fixture_rd);
    for (int t = 0; t < 512; t++) {
        memcpy(idata, isave, isave_n);   // hermetic case
        // slot rows + layers + controllers + rings (driver-invariant domains)
        for (uint32_t a = 0xE99; a < 0x1269; a++) idata[a] = (uint8_t)(xrnd() & 0xFF);
        idata[0xD1C] = (uint8_t)(xrnd() & 0xFF);
        idata[0xD18] = (uint8_t)(xrnd() % 0x12); idata[0xD19] = 0;
        idata[0xD1A] = (uint8_t)(xrnd() % 0x6);  idata[0xD1B] = 0;
        for (uint32_t a = 0x1339; a < 0x1390; a++) idata[a] = (uint8_t)(xrnd() & 0xFF);
        for (uint16_t sl2 = 0; sl2 < 0x14; sl2++) {
            idata[0xD95 + sl2] = (uint8_t)(xrnd() & 1);
            uint32_t vv = xrnd();
            idata[0xDBD + sl2] = (vv & 2) ? 0xFF : (uint8_t)(vv % 0x12);
            idata[0xDA9 + sl2] = (uint8_t)(xrnd() & 0x3);
            idata[0xDD1 + sl2] = (uint8_t)(xrnd() & 0x0F);
            idata[0xDE5 + sl2] = (uint8_t)(xrnd() & 0x7F);
            idata[0xDF9 + sl2] = (uint8_t)(xrnd() & 0x7F);
            idata[0xE0D + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE21 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE35 + sl2] = (uint8_t)(xrnd() & 1);
            idata[0xE49 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE5D + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE71 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE85 + sl2] = (uint8_t)(xrnd() & 0xFF);
        }
        for (uint32_t a = 0x1349; a < 0x135B; a++)
            idata[a] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() & 0x0F);
        uint8_t cap = 0;
        for (uint8_t v = 0; v < 0x12; v++) if (idata[0x5D7 + v]) { cap = v; break; }
        idata[0xD95 + 0] = 1; idata[0xDBD + 0] = cap; idata[0xDA9 + 0] = 1;
        // timbre fixture: 8 records at 0x8000+, 0x40 apart; the offset table
        // and the far base both live in the judged image
        idata[0xD0B] = 0x00; idata[0xD0C] = 0x80;          // off = 0x8000
        idata[0xD0D] = (uint8_t)g_fix_seg; idata[0xD0E] = (uint8_t)(g_fix_seg >> 8);
        for (int r = 0; r < 8; r++) {
            uint32_t base = 0x8000u + (uint32_t)r * 0x40;
            idata[0x94B + 2 * r] = (uint8_t)(r * 0x40);
            idata[0x94C + 2 * r] = (uint8_t)((r * 0x40) >> 8);
            uint32_t k = xrnd() % 3;               // record type domain
            uint16_t tl = (k == 0) ? 0x0E : (k == 1) ? 0x19 : (uint16_t)(xrnd() & 0xFF);
            idata[base] = (uint8_t)tl; idata[base + 1] = (uint8_t)(tl >> 8);
            for (uint32_t o = 2; o < 0x20; o++) idata[base + o] = (uint8_t)(xrnd() & 0xFF);
        }
        // channel patch/bank/drum maps: fixture ids or misses
        for (uint16_t c2 = 0; c2 < 0x10; c2++) {
            idata[0x1289 + c2] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() % 8);
            idata[0x1299 + c2] = (uint8_t)(xrnd() & 0x7F);
            idata[0x12A9 + c2] = (uint8_t)(xrnd() & 0x7F);
        }
        for (uint16_t n2 = 0; n2 < 0x80; n2++)
            idata[0x12B9 + n2] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() % 8);
        // loaded-timbre tables for the 15E9 searches (bank 0x7F drums too)
        for (uint16_t s2 = 0; s2 < 0xC0; s2++) {
            idata[0xC4B + s2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xACB + s2] = (xrnd() & 1) ? 0x7F : (uint8_t)(xrnd() & 0x0F);
            idata[0xB8B + s2] = (uint8_t)(xrnd() & 0x7F);
        }
        memcpy(g_natw->mem, idata, isave_n);
        // random MIDI event (data bytes 7-bit, as the wire format guarantees)
        static const uint8_t fam[8] = {0x80,0x90,0x90,0xB0,0xB0,0xC0,0xE0,0xA0};
        static const uint8_t ctl[10] = {0x01,0x07,0x0A,0x0B,0x40,0x70,0x71,0x72,0x79,0x7B};
        uint16_t st = (uint16_t)(fam[xrnd() & 7] | (xrnd() & 0xF));
        uint16_t d1 = (uint16_t)(xrnd() & 0x7F);
        if ((st & 0xF0) == 0xB0 && (xrnd() & 3)) d1 = ctl[xrnd() % 10];
        uint16_t d2 = (uint16_t)(xrnd() & 0x7F);
        if ((xrnd() & 7) == 0) d2 = 0x40;          // pedal / lock edges
        if ((xrnd() & 7) == 1) d2 = 0;             // note-on-as-off edge
        g_capn[0] = g_capn[1] = 0;
        g_capw = 0;
        v2_ail_interp_set_io_hooks(cap_out, cap_in);
        { uint16_t args[3] = { st, d1, d2 }; v2_ail_interp_call(0x2629, args, 3); }
        v2_ail_interp_set_io_hooks(old_o, old_i);
        g_capw = 1;
        nat_out_fn so = g_natw->out; nat_in_fn si_ = g_natw->in;
        g_natw->out = cap_out; g_natw->in = cap_in;
        v2_ailnat_send_midi_message_2629(st, d1, d2);
        g_natw->out = so; g_natw->in = si_;
        cases++;
        int bad = (g_capn[0] != g_capn[1] ||
                   memcmp(g_cap[0], g_cap[1], sizeof(g_cap[0][0]) * g_capn[0]) != 0);
        if (!bad) bad = memcmp(g_natw->mem, idata, isave_n) != 0;
        if (bad) {
            fails++;
            if (fails <= 4) {
                uint32_t da = 0;
                for (uint32_t a = 0; a < isave_n; a++)
                    if (g_natw->mem[a] != idata[a]) { da = a; break; }
                fprintf(stderr, "AILNAT-DIFF midi st=%02X d1=%02X d2=%02X outs i=%d n=%d first-diff @%04X i=%02X n=%02X\n",
                        st, d1, d2, g_capn[0], g_capn[1], da,
                        da ? idata[da] : 0, da ? g_natw->mem[da] : 0);
            }
        }
    }
    v2_ailnat_set_far_read(nullptr);

    // --- sequencer: 331E tick over fixture sequences -----------------------
    // Sequence structs and XMID event streams live in a mapped 64K "game
    // memory" range (SEQFIX_PARA) — the interpreter resolves it through its
    // segment map (far-pointer normalization included), the native port
    // through the chained far hooks; each side gets its own copy.
    {
        static int mapped = 0;
        if (!mapped) {   // the interp keeps mappings — register once
            v2_ail_interp_map_segment(SEQFIX_PARA, g_seqfix_i, sizeof(g_seqfix_i));
            mapped = 1;
        }
    }
    int served = 0, registered = 0;       // the ticks that found a sequence to play, the registrations that found one in the file
    v2_ailnat_set_far_read(nat_far_fixture_rd);
    v2_ailnat_set_far_write(nat_far_fixture_wr);
    for (int t = 0; t < 384; t++) {
        memcpy(idata, isave, isave_n);   // hermetic case
        memset(g_seqfix_i, 0, sizeof(g_seqfix_i));
        // driver channel/slot state + timbre fixture (as the MIDI sweep)
        for (uint32_t a = 0xE99; a < 0x1269; a++) idata[a] = (uint8_t)(xrnd() & 0xFF);
        idata[0xD1C] = (uint8_t)(xrnd() & 0xFF);
        idata[0xD18] = (uint8_t)(xrnd() % 0x12); idata[0xD19] = 0;
        idata[0xD1A] = (uint8_t)(xrnd() % 0x6);  idata[0xD1B] = 0;
        for (uint32_t a = 0x1339; a < 0x1390; a++) idata[a] = (uint8_t)(xrnd() & 0xFF);
        for (uint16_t sl2 = 0; sl2 < 0x14; sl2++) {
            idata[0xD95 + sl2] = (uint8_t)(xrnd() & 1);
            uint32_t vv = xrnd();
            idata[0xDBD + sl2] = (vv & 2) ? 0xFF : (uint8_t)(vv % 0x12);
            idata[0xDA9 + sl2] = (uint8_t)(xrnd() & 0x3);
            idata[0xDD1 + sl2] = (uint8_t)(xrnd() & 0x0F);
            idata[0xDE5 + sl2] = (uint8_t)(xrnd() & 0x7F);
            idata[0xDF9 + sl2] = (uint8_t)(xrnd() & 0x7F);
            idata[0xE0D + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE21 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE35 + sl2] = (uint8_t)(xrnd() & 1);
            idata[0xE49 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE5D + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE71 + sl2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xE85 + sl2] = (uint8_t)(xrnd() & 0xFF);
        }
        for (uint32_t a = 0x1349; a < 0x135B; a++)
            idata[a] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() & 0x0F);
        uint8_t cap = 0;
        for (uint8_t v = 0; v < 0x12; v++) if (idata[0x5D7 + v]) { cap = v; break; }
        idata[0xD95 + 0] = 1; idata[0xDBD + 0] = cap; idata[0xDA9 + 0] = 1;
        idata[0xD0B] = 0x00; idata[0xD0C] = 0x80;
        idata[0xD0D] = (uint8_t)g_fix_seg; idata[0xD0E] = (uint8_t)(g_fix_seg >> 8);
        for (int r = 0; r < 8; r++) {
            uint32_t base = 0x8000u + (uint32_t)r * 0x40;
            idata[0x94B + 2 * r] = (uint8_t)(r * 0x40);
            idata[0x94C + 2 * r] = (uint8_t)((r * 0x40) >> 8);
            uint32_t k = xrnd() % 3;
            uint16_t tl = (k == 0) ? 0x0E : (k == 1) ? 0x19 : (uint16_t)(xrnd() & 0xFF);
            idata[base] = (uint8_t)tl; idata[base + 1] = (uint8_t)(tl >> 8);
            for (uint32_t o = 2; o < 0x20; o++) idata[base + o] = (uint8_t)(xrnd() & 0xFF);
        }
        for (uint16_t c2 = 0; c2 < 0x10; c2++) {
            idata[0x1289 + c2] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() % 8);
            idata[0x1299 + c2] = (uint8_t)(xrnd() & 0x7F);
            idata[0x12A9 + c2] = (uint8_t)(xrnd() & 0x7F);
        }
        for (uint16_t n2 = 0; n2 < 0x80; n2++)
            idata[0x12B9 + n2] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() % 8);
        for (uint16_t s2 = 0; s2 < 0xC0; s2++) {
            idata[0xC4B + s2] = (uint8_t)(xrnd() & 0xFF);
            idata[0xACB + s2] = (xrnd() & 1) ? 0x7F : (uint8_t)(xrnd() & 0x0F);
            idata[0xB8B + s2] = (uint8_t)(xrnd() & 0x7F);
        }
        // no game callback in the unit context (0x77 would far-call it)
        idata[0x2955] = idata[0x2956] = 0;
        idata[0x2957] = idata[0x2958] = 0;
        idata[0x2959] = idata[0x295A] = 0;
        // per-channel global images the tick reads/writes
        for (uint16_t c2 = 0; c2 < 0x10; c2++) {
            idata[0x295B + (xrnd() % 0x90)] = (uint8_t)(xrnd() & 0xFF);
            idata[0x29EB + c2] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() & 0x7F);
            idata[0x29FB + c2] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() & 0x7F);
            idata[0x2A0B + c2] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() & 0x7F);
            idata[0x299B + c2] = (uint8_t)(xrnd() & 0x7F);
        }
        for (uint16_t c2 = 0; c2 < 8; c2++) {
            idata[0x2A1B + c2] = (uint8_t)(xrnd() & 0x3);
            idata[0x2A2B + c2] = (uint8_t)(xrnd() & 0xC0);
        }
        idata[0x2A2B + 8] = (uint8_t)(xrnd() & 0xC0);
        // handles: 1..2 sequences
        int nseq = 1 + (int)(xrnd() & 1);
        idata[0x294F] = (uint8_t)nseq; idata[0x2950] = 0;
        idata[0x2953] = 0; idata[0x2954] = 0;
        for (int k = 0; k < nseq; k++) {
            uint32_t so = 0x100u + (uint32_t)k * 0x400;
            uint32_t ev = ((xrnd() & 7) == 0 ? 0x9000u : 0x1000u) + (uint32_t)k * 0x800;
            idata[0x292F + 4 * k] = (uint8_t)so; idata[0x2930 + 4 * k] = (uint8_t)(so >> 8);
            idata[0x2931 + 4 * k] = (uint8_t)SEQFIX_PARA;
            idata[0x2932 + 4 * k] = (uint8_t)(SEQFIX_PARA >> 8);
            uint8_t* q = g_seqfix_i;
            // ---- the sequence struct ----
            q[so + 0x1A] = ((xrnd() & 7) == 0) ? 2 : 1;       // status
            q[so + 0x1C] = (uint8_t)(xrnd() & 1);             // auto-release
            q[so + 0x1E] = (uint8_t)(xrnd() & 0x3);           // ticks to event
            q[so + 0x20] = 0;
            q[so + 0x24] = (uint8_t)(xrnd() & 0x7F);          // volume
            q[so + 0x26] = (uint8_t)(xrnd() & 0x7F);          // volume target
            q[so + 0x2C] = (uint8_t)(xrnd() | 1);             // ramp steps != 0
            q[so + 0x2D] = (uint8_t)(xrnd() & 0x7F);
            q[so + 0x32] = (uint8_t)(0x40 + (xrnd() & 0x3F)); // tempo percent
            q[so + 0x34] = (uint8_t)(0x40 + (xrnd() & 0x3F)); // tempo target
            q[so + 0x3A] = (uint8_t)(xrnd() | 1);             // tempo ramp step
            q[so + 0x3B] = (uint8_t)(xrnd() & 0x7F);
            q[so + 0x30] = (uint8_t)(xrnd() % 0x64);          // tempo acc
            q[so + 0x42] = (uint8_t)(1 + (xrnd() & 7));       // beats/measure
            uint32_t binc = 0x208D5u >> (xrnd() & 3);         // beat increment
            q[so + 0x44] = (uint8_t)binc; q[so + 0x45] = (uint8_t)(binc >> 8);
            q[so + 0x46] = (uint8_t)(binc >> 16); q[so + 0x47] = (uint8_t)(binc >> 24);
            q[so + 0x48] = (uint8_t)binc; q[so + 0x49] = (uint8_t)(binc >> 8);
            q[so + 0x4A] = (uint8_t)(binc >> 16); q[so + 0x4B] = (uint8_t)(binc >> 24);
            uint32_t per = 0x100000u + (xrnd() & 0xFFFFF);    // quarter period
            q[so + 0x4C] = (uint8_t)per; q[so + 0x4D] = (uint8_t)(per >> 8);
            q[so + 0x4E] = (uint8_t)(per >> 16); q[so + 0x4F] = (uint8_t)(per >> 24);
            for (int l = 0; l < 4; l++) {                     // loop stack empty
                q[so + 0x60 + 2 * l] = 0xFF; q[so + 0x61 + 2 * l] = 0xFF;
            }
            for (int c2 = 0; c2 < 0x10; c2++) {
                q[so + 0x68 + c2] = (xrnd() & 3) ? (uint8_t)c2
                                                 : (uint8_t)(xrnd() & 0xF);
                q[so + 0x78 + c2] = (uint8_t)(xrnd() & 0x7F); // program shadow
                q[so + 0x88 + c2] = (uint8_t)(xrnd() & 0x7F); // bend lo
                q[so + 0x98 + c2] = (uint8_t)(xrnd() & 0x7F); // bend hi
                q[so + 0xA8 + c2] = (xrnd() & 3) ? 0xFF
                                                 : (uint8_t)(xrnd() & 0x1F);
            }
            for (int o = 0xB8; o < 0x148; o++)                // controller rows
                q[so + o] = (xrnd() & 1) ? 0xFF : (uint8_t)(xrnd() & 0x7F);
            // preloaded deferred notes: a few, or the queue full to its last entry
            const bool crowd = (xrnd() & 7) == 0;
            int pend = crowd ? 0x20 + (int)(xrnd() & 0x3F) : (int)(xrnd() & 3);
            for (int o = 0; o < 0x20; o++) q[so + 0x148 + o] = 0xFF;
            for (int pn = 0; pn < pend; pn++) {
                int slot = (int)(xrnd() % 0x20);
                if (q[so + 0x148 + slot] != 0xFF) continue;
                q[so + 0x148 + slot] = (uint8_t)(xrnd() & 0xF);
                q[so + 0x168 + slot] = (uint8_t)(xrnd() & 0x7F);
                uint16_t dr = (uint16_t)(xrnd() & (crowd ? 0x7 : 0x3));
                q[so + 0x188 + slot * 2] = (uint8_t)dr;
                q[so + 0x189 + slot * 2] = 0;
                q[so + 0x1C8 + slot * 2] = crowd && (xrnd() & 7) == 0; q[so + 0x1C9 + slot * 2] = 0;   // 65536 ticks and more
                q[so + 0x20] = (uint8_t)(q[so + 0x20] + 1);
            }
            // indirection table for controller 0x73
            q[so + 0x12] = 0x00; q[so + 0x13] = 0x20;         // -> fix:0x2000
            q[so + 0x14] = (uint8_t)SEQFIX_PARA; q[so + 0x15] = (uint8_t)(SEQFIX_PARA >> 8);
            q[so + 0x16] = (uint8_t)k; q[so + 0x17] = 0;      // handle id
            // ---- the event stream ----
            q[so + 0xC] = (uint8_t)ev; q[so + 0xD] = (uint8_t)(ev >> 8);
            q[so + 0xE] = (uint8_t)SEQFIX_PARA; q[so + 0xF] = (uint8_t)(SEQFIX_PARA >> 8);
            uint32_t w = ev;
            int nev = 2 + (int)(xrnd() % 6);
            for (int e2 = 0; e2 < nev; e2++) {
                q[w++] = (uint8_t)(1 + (xrnd() & 0x3F));      // delta > 0
                uint32_t fpick = xrnd() % 10;
                uint8_t ch2 = (uint8_t)(1 + (xrnd() % 9));
                if (fpick < 4) {                              // note on + VLQ
                    q[w++] = (uint8_t)(0x90 | ch2);
                    q[w++] = (uint8_t)(xrnd() & 0x7F);
                    q[w++] = (uint8_t)(xrnd() & 0x7F);
                    uint32_t du = 1 + (xrnd() & 0xFF);
                    if (du > 0x7F) { q[w++] = (uint8_t)(0x80 | (du >> 7)); }
                    q[w++] = (uint8_t)(du & 0x7F);
                } else if (fpick < 7) {                       // controller
                    static const uint8_t cl6[12] = {0x01,0x07,0x0A,0x0B,0x40,0x6E,
                                                    0x6F,0x73,0x74,0x75,0x76,0x77};
                    q[w++] = (uint8_t)(0xB0 | ch2);
                    q[w++] = (xrnd() & 3) ? cl6[xrnd() % 12] : (uint8_t)(xrnd() & 0x7F);
                    q[w++] = (uint8_t)(xrnd() & 0x7F);
                } else if (fpick == 7) {                      // program / pitch
                    if (xrnd() & 1) {
                        q[w++] = (uint8_t)(0xC0 | ch2); q[w++] = (uint8_t)(xrnd() & 0x7F);
                    } else {
                        q[w++] = (uint8_t)(0xE0 | ch2);
                        q[w++] = (uint8_t)(xrnd() & 0x7F); q[w++] = (uint8_t)(xrnd() & 0x7F);
                    }
                } else if (fpick == 8) {                      // meta 51/58
                    if (xrnd() & 1) {
                        q[w++] = 0xFF; q[w++] = 0x51; q[w++] = 3;
                        q[w++] = (uint8_t)(xrnd() & 0x7F);
                        q[w++] = (uint8_t)(xrnd() & 0xFF); q[w++] = (uint8_t)(xrnd() & 0xFF);
                    } else {
                        q[w++] = 0xFF; q[w++] = 0x58; q[w++] = 4;
                        q[w++] = (uint8_t)(1 + (xrnd() & 7)); q[w++] = (uint8_t)(xrnd() & 7);
                        q[w++] = 0x18; q[w++] = 0x08;
                    }
                } else {                                      // sysex skip
                    q[w++] = 0xF0; q[w++] = 3;
                    q[w++] = 0x7E; q[w++] = 0x7F; q[w++] = 0xF7;
                }
            }
            q[w++] = (uint8_t)(1 + (xrnd() & 0x1F));          // final delta
            q[w++] = 0xFF; q[w++] = 0x2F; q[w++] = 0x00;      // end of track
            // 0x73 indirection table bytes
            for (int o = 0; o < 0x20; o++)
                g_seqfix_i[0x2000 + o] = (uint8_t)(xrnd() & 0x7F);
        }
        memcpy(g_natw->mem, idata, isave_n);
        memcpy(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i));
        int ticks = 1 + (int)(xrnd() & 3);
        g_capn[0] = g_capn[1] = 0;
        g_capw = 0;
        v2_ail_interp_set_io_hooks(cap_out, cap_in);
        for (int tk = 0; tk < ticks; tk++)
            v2_ail_interp_call(0x331E, (const uint16_t*)0, 0);
        served += memcmp(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i)) != 0;
        v2_ail_interp_set_io_hooks(old_o, old_i);
        g_capw = 1;
        nat_out_fn so_ = g_natw->out; nat_in_fn si_ = g_natw->in;
        g_natw->out = cap_out; g_natw->in = cap_in;
        for (int tk = 0; tk < ticks; tk++)
            v2_ailnat_fn67_serve_driver_331e();
        g_natw->out = so_; g_natw->in = si_;
        cases++;
        int bad = (g_capn[0] != g_capn[1] ||
                   memcmp(g_cap[0], g_cap[1], sizeof(g_cap[0][0]) * g_capn[0]) != 0);
        if (!bad) bad = memcmp(g_natw->mem, idata, isave_n) != 0;
        if (!bad) bad = memcmp(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i)) != 0;
        if (bad) {
            fails++;
            if (fails <= 4) {
                uint32_t da = 0xFFFFFFFFu;
                for (uint32_t a = 0; a < isave_n; a++)
                    if (g_natw->mem[a] != idata[a]) { da = a; break; }
                uint32_t sa = 0xFFFFFFFFu;
                for (uint32_t a = 0; a < sizeof(g_seqfix_i); a++)
                    if (g_seqfix_n[a] != g_seqfix_i[a]) { sa = a; break; }
                fprintf(stderr, "AILNAT-DIFF tick t=%d ticks=%d outs i=%d n=%d blob@%04X seq@%04X\n",
                        t, ticks, g_capn[0], g_capn[1],
                        (unsigned)da, (unsigned)sa);
            }
        }
    }

    // --- the tick's beat clock, 3393..33AE ---------------------------------
    // The sum of the beat's fraction and a tick's share against the beat's length, word by word: the high words
    // equal, one below, one above, the low words at the ends of the signed and of the unsigned range. One sequence
    // at tempo 100 (a step a tick) with no note and no event due: the clock alone. The two are compared behind
    // each of two ticks: a beat ended a tick early or late has the same count and fraction behind the second.
    {
        static const uint16_t EDGE[8] = {0x0000, 0x0001, 0x0620, 0x7FFF, 0x8000, 0x8001, 0x87D4, 0xFFFF};
        for (int t = 0; t < 96; t++) {
            memcpy(idata, isave, isave_n);
            memset(g_seqfix_i, 0, sizeof(g_seqfix_i));
            const uint16_t so = 0x100, per_h = 0x007B;
            const uint16_t sum_h = (uint16_t)(per_h + (t < 64 ? 0 : t < 80 ? -1 : 1));
            const uint16_t sum_l = EDGE[t < 64 ? t >> 3 : t & 7];
            const uint16_t per_l = EDGE[t < 64 ? t & 7 : (t >> 3) & 1 ? 7 - (t & 7) : t & 7];
            const uint32_t inc = 0x411AAu, was = (((uint32_t)sum_h << 16) | sum_l) - inc;
            idata[0x294F] = 1; idata[0x2950] = 0;                                   // one sequence
            idata[0x2953] = idata[0x2954] = 0;                                      // not inside a tick
            idata[0x2955] = idata[0x2956] = idata[0x2957] = idata[0x2958] = idata[0x2959] = idata[0x295A] = 0;
            idata[0x292F] = (uint8_t)so; idata[0x2930] = (uint8_t)(so >> 8);
            idata[0x2931] = (uint8_t)SEQFIX_PARA; idata[0x2932] = (uint8_t)(SEQFIX_PARA >> 8);
            uint8_t* const q = g_seqfix_i + so;
            q[0x1A] = 1;                                                            // playing
            q[0x1E] = 0x40;                                                         // no event due
            q[0x32] = q[0x34] = 100;                                                // the tempo and its target
            q[0x3E] = (uint8_t)(t & 3); q[0x40] = 7; q[0x42] = 4;                   // the beat, the measure, four beats to it
            st32(q + 0x44, inc); st32(q + 0x48, was);
            st16(q + 0x4C, per_l); st16(q + 0x4E, per_h);
            memcpy(g_natw->mem, idata, isave_n);
            memcpy(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i));
            bool same = true;
            for (int tk = 0; tk < 2 && same; tk++) {
                v2_ail_interp_call(0x331E, (const uint16_t*)0, 0);
                v2_ailnat_fn67_serve_driver_331e();
                same = memcmp(g_natw->mem, idata, isave_n) == 0 && memcmp(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i)) == 0;
            }
            cases++;
            if (!same) {
                fails++;
                const uint8_t* const n = g_seqfix_n + so;
                if (fails <= 4)
                    fprintf(stderr, "AILNAT-DIFF beat t=%d: %04X:%04X against %04X:%04X — the driver's beat %u, measure %u, fraction %08X, the port's %u, %u, %08X\n",
                            t, sum_h, sum_l, per_h, per_l, q[0x3E], q[0x40], ld32u(q + 0x48), n[0x3E], n[0x40], ld32u(n + 0x48));
            }
        }
    }
    v2_ailnat_set_far_read(nullptr);
    v2_ailnat_set_far_write(nullptr);

    // --- fn surface: boot -> register -> load timbres -> play -> fade ------
    // A full driver lifecycle on both executors: install (fn66), cache
    // assign (fn9A), sequence registration over a generated XMID file
    // (fn97), the fn9B/fn9C timbre load loop from bank-format records,
    // start (fnAA), ticks, a volume fade (fnB1), more ticks, stop (fnAB),
    // status reads — everything judged as one OUT stream + both images.
    v2_ailnat_set_far_read(nat_far_fixture_rd);
    v2_ailnat_set_far_write(nat_far_fixture_wr);
    v2_ailnat_set_self_seg(g_fix_seg);
    for (int t = 0; t < 128; t++) {
        memcpy(idata, isave, isave_n);
        memset(g_seqfix_i, 0, sizeof(g_seqfix_i));
        idata[0x2955] = idata[0x2956] = 0;
        idata[0x2957] = idata[0x2958] = 0;
        idata[0x2959] = idata[0x295A] = 0;
        // ---- XMID file fixture at seqfix:0x1000 ----
        uint8_t* q = g_seqfix_i;
        uint32_t xf = 0x1000;
        int use_cat = (int)(xrnd() & 1);
        uint32_t form = use_cat ? xf + 0xC : xf;
        // TIMB entries
        int ntimb = 1 + (int)(xrnd() % 3);
        uint32_t timb_len = 2 + 2 * (uint32_t)ntimb;
        // EVNT stream (build first to know its length)
        uint8_t ev[256]; uint32_t el = 0;
        int nev = 2 + (int)(xrnd() % 5);
        for (int e2 = 0; e2 < nev; e2++) {
            ev[el++] = (uint8_t)(1 + (xrnd() & 0x1F));
            uint8_t ch2 = (uint8_t)(1 + (xrnd() % 9));
            uint32_t fpick = xrnd() % 8;
            if (fpick < 4) {
                ev[el++] = (uint8_t)(0x90 | ch2);
                ev[el++] = (uint8_t)(xrnd() & 0x7F);
                ev[el++] = (uint8_t)(1 + (xrnd() & 0x7E));
                ev[el++] = (uint8_t)(1 + (xrnd() & 0x3F));   // short duration
            } else if (fpick < 6) {
                static const uint8_t cl7[8] = {0x01,0x07,0x0A,0x0B,0x40,0x74,0x75,0x76};
                ev[el++] = (uint8_t)(0xB0 | ch2);
                ev[el++] = cl7[xrnd() & 7];
                ev[el++] = (uint8_t)(xrnd() & 0x7F);
            } else if (fpick == 6) {
                ev[el++] = (uint8_t)(0xC0 | ch2);
                ev[el++] = (uint8_t)(xrnd() & 0x7F);
            } else {
                ev[el++] = (uint8_t)(0xE0 | ch2);
                ev[el++] = (uint8_t)(xrnd() & 0x7F);
                ev[el++] = (uint8_t)(xrnd() & 0x7F);
            }
        }
        ev[el++] = (uint8_t)(1 + (xrnd() & 0x1F));
        ev[el++] = 0xFF; ev[el++] = 0x2F; ev[el++] = 0x00;
        uint32_t form_len = 4 + (8 + timb_len) + (8 + el);    // XMID + chunks
        if (use_cat) {
            uint32_t cat_len = 4 + 8 + form_len;              // XMID + FORM
            q[xf+0]='C'; q[xf+1]='A'; q[xf+2]='T'; q[xf+3]=' ';
            q[xf+4]=(uint8_t)(cat_len>>24); q[xf+5]=(uint8_t)(cat_len>>16);
            q[xf+6]=(uint8_t)(cat_len>>8);  q[xf+7]=(uint8_t)cat_len;
            q[xf+8]='X'; q[xf+9]='M'; q[xf+10]='I'; q[xf+11]='D';
        }
        q[form+0]='F'; q[form+1]='O'; q[form+2]='R'; q[form+3]='M';
        q[form+4]=(uint8_t)(form_len>>24); q[form+5]=(uint8_t)(form_len>>16);
        q[form+6]=(uint8_t)(form_len>>8);  q[form+7]=(uint8_t)form_len;
        q[form+8]='X'; q[form+9]='M'; q[form+10]='I'; q[form+11]='D';
        uint32_t w = form + 0xC;
        q[w+0]='T'; q[w+1]='I'; q[w+2]='M'; q[w+3]='B';
        q[w+4]=(uint8_t)(timb_len>>24); q[w+5]=(uint8_t)(timb_len>>16);
        q[w+6]=(uint8_t)(timb_len>>8);  q[w+7]=(uint8_t)timb_len;
        q[w+8]=(uint8_t)ntimb; q[w+9]=0;
        uint8_t tp[3], tb[3];
        for (int i = 0; i < ntimb; i++) {
            tp[i] = (uint8_t)(xrnd() & 0x7F);
            tb[i] = (xrnd() & 1) ? 0x7F : (uint8_t)(xrnd() & 0x3);
            q[w + 10 + 2*i] = tp[i]; q[w + 11 + 2*i] = tb[i];
        }
        w += 8 + timb_len;
        q[w+0]='E'; q[w+1]='V'; q[w+2]='N'; q[w+3]='T';
        q[w+4]=(uint8_t)(el>>24); q[w+5]=(uint8_t)(el>>16);
        q[w+6]=(uint8_t)(el>>8);  q[w+7]=(uint8_t)el;
        memcpy(q + w + 8, ev, el);
        // ---- bank-format timbre sources at seqfix:0x5000 ----
        for (int i = 0; i < ntimb; i++) {
            uint32_t b2 = 0x5000u + (uint32_t)i * 0x40;
            uint16_t tl = (tb[i] == 0x7F) ? 0x19 : 0x0E;      // the timbres of bank 7Fh are made four-operator records
            q[b2] = (uint8_t)tl; q[b2+1] = (uint8_t)(tl >> 8);
            for (uint32_t o = 2; o < tl; o++) q[b2+o] = (uint8_t)(xrnd() & 0x7F);
        }
        memcpy(g_natw->mem, idata, isave_n);
        memcpy(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i));
        g_capn[0] = g_capn[1] = 0;
        int ticks1 = 1 + (int)(xrnd() & 3);
        int ticks2 = 1 + (int)(xrnd() & 3);
        uint16_t fade_ms = (uint16_t)(xrnd() & 0x3FF);
        uint16_t iax[4] = {0,0,0,0}, nax[4] = {0,0,0,0};
        // ---- interpreter side ----
        g_capw = 0;
        v2_ail_interp_set_io_hooks(cap_out, cap_in);
        { uint16_t a[2] = { 0 };
          iax[0] = v2_ail_interp_call(0x27C8, a, 1); }        // fn64
        { uint16_t a[2] = { 0, 0x388 };
          iax[1] = v2_ail_interp_call(0x140E, a, 2); }        // fn65 probe
        { uint16_t a[5] = { 0, 0x388, 0, 0, 0 };
          v2_ail_interp_call(0x35D8, a, 5); }                 // fn66 install
        { uint16_t a[4] = { 0, 0x4000, SEQFIX_PARA, 0xE00 };
          v2_ail_interp_call(0x16F0, a, 4); }                 // fn9A cache
        uint16_t ih;
        { uint16_t a[8] = { 0, (uint16_t)0x1000, SEQFIX_PARA, 0,
                            0x100, SEQFIX_PARA, 0x2000, SEQFIX_PARA };
          ih = v2_ail_interp_call(0x37F6, a, 8); }            // fn97 register
        for (int gu = 0; gu < 8 && ih != 0xFFFF; gu++) {      // fn9B/9C loop
            uint16_t a[2] = { 0, ih };
            uint16_t req = v2_ail_interp_call(0x1736, a, 2);
            if (req == 0xFFFF) break;
            int idx = 0;
            for (int i = 0; i < ntimb; i++)
                if (tp[i] == (uint8_t)req && tb[i] == (uint8_t)(req >> 8)) idx = i;
            uint16_t a2[5] = { 0, (uint16_t)(req >> 8), (uint16_t)(req & 0xFF),
                               (uint16_t)(0x5000 + idx * 0x40), SEQFIX_PARA };
            v2_ail_interp_call(0x18DB, a2, 5);                // fn9C load
        }
        if (ih != 0xFFFF) {
            uint16_t a[2] = { 0, ih };
            v2_ail_interp_call(0x3980, a, 2);                 // fnAA start
            for (int tk = 0; tk < ticks1; tk++)
                v2_ail_interp_call(0x331E, (const uint16_t*)0, 0);
            { uint16_t a3[4] = { 0, ih, 0, fade_ms };
              v2_ail_interp_call(0x3CF1, a3, 4); }            // fnB1 fade
            for (int tk = 0; tk < ticks2; tk++)
                v2_ail_interp_call(0x331E, (const uint16_t*)0, 0);
            iax[2] = v2_ail_interp_call(0x3A9E, a, 2);        // fnAE status
            v2_ail_interp_call(0x3A15, a, 2);                 // fnAB stop
            iax[3] = v2_ail_interp_call(0x3A9E, a, 2);
        }
        v2_ail_interp_set_io_hooks(old_o, old_i);
        // ---- native side ----
        g_capw = 1;
        nat_out_fn so_ = g_natw->out; nat_in_fn si_ = g_natw->in;
        g_natw->out = cap_out; g_natw->in = cap_in;
        nax[0] = v2_ailnat_fn64_describe_driver_27c8();
        nax[1] = v2_ailnat_fn65_detect_device_140e(0x388);
        v2_ailnat_fn66_init_driver_35d8(0x388);
        v2_ailnat_fn9A_define_cache_16f0(0x4000, SEQFIX_PARA, 0xE00);
        uint16_t nh = v2_ailnat_fn97_register_seq_37f6(0x1000, SEQFIX_PARA, 0,
                                                   0x100, SEQFIX_PARA,
                                                   0x2000, SEQFIX_PARA);
        for (int gu = 0; gu < 8 && nh != 0xFFFF; gu++) {
            uint16_t req = v2_ailnat_fn9B_get_request_1736(nh);
            if (req == 0xFFFF) break;
            int idx = 0;
            for (int i = 0; i < ntimb; i++)
                if (tp[i] == (uint8_t)req && tb[i] == (uint8_t)(req >> 8)) idx = i;
            v2_ailnat_fn9C_install_timbre_18db((uint16_t)(req >> 8),
                                            (uint16_t)(req & 0xFF),
                                            (uint16_t)(0x5000 + idx * 0x40),
                                            SEQFIX_PARA);
        }
        if (nh != 0xFFFF) {
            v2_ailnat_fnAA_start_seq_3980(nh);
            for (int tk = 0; tk < ticks1; tk++) v2_ailnat_fn67_serve_driver_331e();
            v2_ailnat_fnB1_set_rel_volume_3cf1(nh, 0, fade_ms);
            for (int tk = 0; tk < ticks2; tk++) v2_ailnat_fn67_serve_driver_331e();
            nax[2] = v2_ailnat_fnAE_get_seq_status_3a9e(nh);
            v2_ailnat_fnAB_stop_seq_3a15(nh);
            nax[3] = v2_ailnat_fnAE_get_seq_status_3a9e(nh);
        }
        g_natw->out = so_; g_natw->in = si_;
        cases++;
        registered += ih != 0xFFFF;
        int bad = (ih != nh || memcmp(iax, nax, sizeof(iax)) != 0);
        if (!bad) bad = (g_capn[0] != g_capn[1] ||
                   memcmp(g_cap[0], g_cap[1], sizeof(g_cap[0][0]) * g_capn[0]) != 0);
        if (!bad) bad = memcmp(g_natw->mem, idata, isave_n) != 0;
        if (!bad) bad = memcmp(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i)) != 0;
        if (bad) {
            fails++;
            if (fails <= 4) {
                uint32_t da = 0xFFFFFFFFu, sa = 0xFFFFFFFFu;
                for (uint32_t a = 0; a < isave_n; a++)
                    if (g_natw->mem[a] != idata[a]) { da = a; break; }
                for (uint32_t a = 0; a < sizeof(g_seqfix_i); a++)
                    if (g_seqfix_n[a] != g_seqfix_i[a]) { sa = a; break; }
                fprintf(stderr, "AILNAT-DIFF fnsurf t=%d h i=%04X n=%04X ax %04X/%04X %04X/%04X %04X/%04X %04X/%04X outs i=%d n=%d blob@%04X seq@%04X\n",
                        t, ih, nh, iax[0],nax[0], iax[1],nax[1],
                        iax[2],nax[2], iax[3],nax[3],
                        g_capn[0], g_capn[1], (unsigned)da, (unsigned)sa);
            }
        }
    }
    v2_ailnat_set_far_read(nullptr);
    v2_ailnat_set_far_write(nullptr);

    // --- the non-game surface over a full lifecycle ---------
    // Same lifecycle as the fn-surface sweep, with an RBRN chunk in the XMID
    // and a deterministic batch of the remaining fns judged by return value,
    // OUT stream and both images.
    v2_ailnat_set_far_read(nat_far_fixture_rd);
    v2_ailnat_set_far_write(nat_far_fixture_wr);
    v2_ailnat_set_self_seg(g_fix_seg);
    for (int t = 0; t < 96; t++) {
        memcpy(idata, isave, isave_n);
        memset(g_seqfix_i, 0, sizeof(g_seqfix_i));
        idata[0x2955] = idata[0x2956] = 0;
        idata[0x2957] = idata[0x2958] = 0;
        idata[0x2959] = idata[0x295A] = 0;
        uint8_t* q = g_seqfix_i;
        uint32_t form = 0x1000;
        int ntimb = 1 + (int)(xrnd() % 3);
        uint32_t timb_len = 2 + 2 * (uint32_t)ntimb;
        int nbr = 1 + (int)(xrnd() & 3);           // RBRN entries
        uint32_t rbrn_len = 2 + 6 * (uint32_t)nbr;
        uint8_t ev[256]; uint32_t el = 0;
        uint32_t ev_starts[8]; int nstarts = 0;
        int nev = 2 + (int)(xrnd() % 4);
        for (int e2 = 0; e2 < nev; e2++) {
            ev_starts[nstarts++] = el;             // branch targets must be
            ev[el++] = (uint8_t)(1 + (xrnd() & 0x1F));   // event-aligned
            uint8_t ch2 = (uint8_t)(1 + (xrnd() % 9));
            uint32_t fpick = xrnd() % 6;
            if (fpick < 3) {
                ev[el++] = (uint8_t)(0x90 | ch2);
                ev[el++] = (uint8_t)(xrnd() & 0x7F);
                ev[el++] = (uint8_t)(1 + (xrnd() & 0x7E));
                ev[el++] = (uint8_t)(1 + (xrnd() & 0x3F));
            } else if (fpick < 5) {
                static const uint8_t cl8[6] = {0x01,0x07,0x0A,0x0B,0x40,0x74};
                ev[el++] = (uint8_t)(0xB0 | ch2);
                ev[el++] = cl8[xrnd() % 6];
                ev[el++] = (uint8_t)(xrnd() & 0x7F);
            } else {
                ev[el++] = (uint8_t)(0xC0 | ch2);
                ev[el++] = (uint8_t)(xrnd() & 0x7F);
            }
        }
        ev[el++] = 0x40;                           // long tail delta
        ev[el++] = 0xFF; ev[el++] = 0x2F; ev[el++] = 0x00;
        uint32_t form_len = 4 + (8 + timb_len) + (8 + rbrn_len) + (8 + el);
        q[form+0]='F'; q[form+1]='O'; q[form+2]='R'; q[form+3]='M';
        q[form+4]=(uint8_t)(form_len>>24); q[form+5]=(uint8_t)(form_len>>16);
        q[form+6]=(uint8_t)(form_len>>8);  q[form+7]=(uint8_t)form_len;
        q[form+8]='X'; q[form+9]='M'; q[form+10]='I'; q[form+11]='D';
        uint32_t w = form + 0xC;
        q[w+0]='T'; q[w+1]='I'; q[w+2]='M'; q[w+3]='B';
        q[w+4]=(uint8_t)(timb_len>>24); q[w+5]=(uint8_t)(timb_len>>16);
        q[w+6]=(uint8_t)(timb_len>>8);  q[w+7]=(uint8_t)timb_len;
        q[w+8]=(uint8_t)ntimb; q[w+9]=0;
        uint8_t tp[3], tb[3];
        for (int i = 0; i < ntimb; i++) {
            tp[i] = (uint8_t)(xrnd() & 0x7F);
            tb[i] = (xrnd() & 1) ? 0x7F : (uint8_t)(xrnd() & 0x3);
            q[w + 10 + 2*i] = tp[i]; q[w + 11 + 2*i] = tb[i];
        }
        w += 8 + timb_len;
        q[w+0]='R'; q[w+1]='B'; q[w+2]='R'; q[w+3]='N';
        q[w+4]=(uint8_t)(rbrn_len>>24); q[w+5]=(uint8_t)(rbrn_len>>16);
        q[w+6]=(uint8_t)(rbrn_len>>8);  q[w+7]=(uint8_t)rbrn_len;
        q[w+8]=(uint8_t)nbr; q[w+9]=0;
        for (int i = 0; i < nbr; i++) {            // {id, pad, off32 into EVNT}
            q[w + 10 + 6*i] = (uint8_t)i;
            q[w + 11 + 6*i] = 0;
            uint32_t bo = ev_starts[xrnd() % (uint32_t)nstarts];
            q[w + 12 + 6*i] = (uint8_t)bo; q[w + 13 + 6*i] = (uint8_t)(bo >> 8);
            q[w + 14 + 6*i] = 0; q[w + 15 + 6*i] = 0;
        }
        w += 8 + rbrn_len;
        q[w+0]='E'; q[w+1]='V'; q[w+2]='N'; q[w+3]='T';
        q[w+4]=(uint8_t)(el>>24); q[w+5]=(uint8_t)(el>>16);
        q[w+6]=(uint8_t)(el>>8);  q[w+7]=(uint8_t)el;
        memcpy(q + w + 8, ev, el);
        for (int i = 0; i < ntimb; i++) {
            uint32_t b2 = 0x5000u + (uint32_t)i * 0x40;
            uint16_t tl = (tb[i] == 0x7F) ? 0x19 : 0x0E;
            q[b2] = (uint8_t)tl; q[b2+1] = (uint8_t)(tl >> 8);
            for (uint32_t o = 2; o < tl; o++) q[b2+o] = (uint8_t)(xrnd() & 0x7F);
        }
        memcpy(g_natw->mem, idata, isave_n);
        memcpy(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i));
        g_capn[0] = g_capn[1] = 0;
        // the deterministic fn batch parameters
        uint16_t p_bank = (xrnd() & 7) == 0 ? 0xFF : (uint16_t)(tb[0]);
        uint16_t p_patch = (p_bank == 0xFF) ? 0xFF : (uint16_t)(tp[0]);
        uint16_t p_ch = (uint16_t)(1 + (xrnd() % 9));
        uint16_t p_ctl = (uint16_t)((xrnd() & 1) ? 0x07 : 0x77);
        uint16_t p_val = (uint16_t)(xrnd() & 0x7F);
        uint16_t p_bid = (uint16_t)(xrnd() % (nbr + 1));   // sometimes missing
        uint16_t p_nch = (uint16_t)(1 + (xrnd() % 9));
        uint16_t p_st = (uint16_t)((xrnd() & 1 ? 0x90 : 0x80) | (1 + (xrnd() % 9)));
        uint16_t p_d1 = (uint16_t)(xrnd() & 0x7F);
        uint16_t p_d2 = (uint16_t)(xrnd() & 0x7F);
        int ticks1 = 1 + (int)(xrnd() & 3);
        uint16_t iax[12], nax[12];
        memset(iax, 0, sizeof(iax)); memset(nax, 0, sizeof(nax));
        // ---- interpreter side ----
        g_capw = 0;
        v2_ail_interp_set_io_hooks(cap_out, cap_in);
        { uint16_t a[5] = { 0, 0x388, 0, 0, 0 };
          v2_ail_interp_call(0x35D8, a, 5); }
        { uint16_t a[4] = { 0, 0x4000, SEQFIX_PARA, 0xE00 };
          v2_ail_interp_call(0x16F0, a, 4); }
        uint16_t ih;
        { uint16_t a[8] = { 0, (uint16_t)0x1000, SEQFIX_PARA, 0,
                            0x100, SEQFIX_PARA, 0x2000, SEQFIX_PARA };
          ih = v2_ail_interp_call(0x37F6, a, 8); }
        for (int gu = 0; gu < 8 && ih != 0xFFFF; gu++) {
            uint16_t a[2] = { 0, ih };
            uint16_t req = v2_ail_interp_call(0x1736, a, 2);
            if (req == 0xFFFF) break;
            int idx = 0;
            for (int i = 0; i < ntimb; i++)
                if (tp[i] == (uint8_t)req && tb[i] == (uint8_t)(req >> 8)) idx = i;
            uint16_t a2[5] = { 0, (uint16_t)(req >> 8), (uint16_t)(req & 0xFF),
                               (uint16_t)(0x5000 + idx * 0x40), SEQFIX_PARA };
            v2_ail_interp_call(0x18DB, a2, 5);
        }
        if (ih != 0xFFFF) {
            uint16_t ah2[2] = { 0, ih };
            v2_ail_interp_call(0x3980, ah2, 2);
            for (int tk = 0; tk < ticks1; tk++)
                v2_ail_interp_call(0x331E, (const uint16_t*)0, 0);
            { uint16_t a[1] = { 0 };
              iax[0] = v2_ail_interp_call(0x3797, a, 1); }             // 96
            { uint16_t a[3] = { 0, p_bank, p_patch };
              v2_ail_interp_call(0x161C, a, 3);                        // 9D
              iax[1] = v2_ail_interp_call(0x16A8, a, 3);               // 9F
              v2_ail_interp_call(0x1662, a, 3); }                      // 9E
            iax[2] = v2_ail_interp_call(0x3AC4, ah2, 2);               // B3
            iax[3] = v2_ail_interp_call(0x3AEA, ah2, 2);               // B4
            { uint16_t a[3] = { 0, ih, p_ch };
              iax[4] = v2_ail_interp_call(0x3DE6, a, 3); }             // B9
            { uint16_t a[4] = { 0, ih, p_ch, p_ctl };
              iax[5] = v2_ail_interp_call(0x3D6E, a, 4); }             // B6
            { uint16_t a[5] = { 0, ih, p_ch, 0x07, p_val };
              v2_ail_interp_call(0x3DB1, a, 5); }                      // B7
            { uint16_t a[4] = { 0, ih, p_ch, p_nch };
              v2_ail_interp_call(0x3B10, a, 4); }                      // C0
            { uint16_t a[3] = { 0, ih, p_ch };
              iax[6] = v2_ail_interp_call(0x3B3C, a, 3); }             // C2
            { uint16_t a[3] = { 0, ih, p_bid };
              v2_ail_interp_call(0x3B69, a, 3); }                      // B5
            { uint16_t a[3] = { 0, 0x1234, SEQFIX_PARA };
              v2_ail_interp_call(0x37AE, a, 3); }                      // BD
            v2_ail_interp_call(0x37D4, (const uint16_t*)0, 0);         // BE
            { uint16_t a[1] = { 0 };
              iax[7] = v2_ail_interp_call(0x3E20, a, 1);               // BF
              uint16_t a2[2] = { 0, iax[7] };
              v2_ail_interp_call(0x3EA3, a2, 2); }                     // C1
            { uint16_t a[4] = { 0, p_st, p_d1, p_d2 };
              v2_ail_interp_call(0x27E6, a, 4); }                      // BA
            v2_ail_interp_call(0x280A, (const uint16_t*)0, 0);         // BB
            for (int tk = 0; tk < ticks1; tk++)
                v2_ail_interp_call(0x331E, (const uint16_t*)0, 0);
            { uint16_t a[3] = { 0, 0, 0 };
              v2_ail_interp_call(0x3709, a, 3); }                      // 68
        }
        v2_ail_interp_set_io_hooks(old_o, old_i);
        // ---- native side ----
        g_capw = 1;
        nat_out_fn so_ = g_natw->out; nat_in_fn si_ = g_natw->in;
        g_natw->out = cap_out; g_natw->in = cap_in;
        v2_ailnat_fn66_init_driver_35d8(0x388);
        v2_ailnat_fn9A_define_cache_16f0(0x4000, SEQFIX_PARA, 0xE00);
        uint16_t nh = v2_ailnat_fn97_register_seq_37f6(0x1000, SEQFIX_PARA, 0,
                                                   0x100, SEQFIX_PARA,
                                                   0x2000, SEQFIX_PARA);
        for (int gu = 0; gu < 8 && nh != 0xFFFF; gu++) {
            uint16_t req = v2_ailnat_fn9B_get_request_1736(nh);
            if (req == 0xFFFF) break;
            int idx = 0;
            for (int i = 0; i < ntimb; i++)
                if (tp[i] == (uint8_t)req && tb[i] == (uint8_t)(req >> 8)) idx = i;
            v2_ailnat_fn9C_install_timbre_18db((uint16_t)(req >> 8),
                                            (uint16_t)(req & 0xFF),
                                            (uint16_t)(0x5000 + idx * 0x40),
                                            SEQFIX_PARA);
        }
        if (nh != 0xFFFF) {
            v2_ailnat_fnAA_start_seq_3980(nh);
            for (int tk = 0; tk < ticks1; tk++) v2_ailnat_fn67_serve_driver_331e();
            nax[0] = v2_ailnat_fn96_get_state_size_3797();
            v2_ailnat_fn9D_protect_timbre_161c(p_bank, p_patch);
            nax[1] = v2_ailnat_fn9F_timbre_status_16a8(p_bank, p_patch);
            v2_ailnat_fn9E_unprotect_timbre_1662(p_bank, p_patch);
            nax[2] = v2_ailnat_fnB3_get_beat_count_3ac4(nh);
            nax[3] = v2_ailnat_fnB4_get_bar_count_3aea(nh);
            nax[4] = v2_ailnat_fnB9_get_chan_notes_3de6(nh, p_ch);
            nax[5] = v2_ailnat_fnB6_get_control_val_3d6e(nh, p_ch, p_ctl);
            v2_ailnat_fnB7_set_control_val_3db1(nh, p_ch, 0x07, p_val);
            v2_ailnat_fnC0_map_seq_channel_3b10(nh, p_ch, p_nch);
            nax[6] = v2_ailnat_fnC2_true_seq_channel_3b3c(nh, p_ch);
            v2_ailnat_fnB5_branch_index_3b69(nh, p_bid);
            v2_ailnat_fnBD_install_callback_37ae(0x1234, SEQFIX_PARA, g_fix_seg);
            v2_ailnat_fnBE_cancel_callback_37d4();
            nax[7] = v2_ailnat_fnBF_lock_channel_3e20();
            v2_ailnat_fnC1_release_channel_3ea3(nax[7]);
            v2_ailnat_fnBA_send_cv_msg_27e6(p_st, p_d1, p_d2);
            v2_ailnat_fnBB_send_sysex_msg_280a();
            for (int tk = 0; tk < ticks1; tk++) v2_ailnat_fn67_serve_driver_331e();
            v2_ailnat_fn68_shutdown_driver_3709(0, 0);
        }
        g_natw->out = so_; g_natw->in = si_;
        cases++;
        registered += ih != 0xFFFF;
        int bad = (ih != nh || memcmp(iax, nax, sizeof(iax)) != 0);
        if (!bad) bad = (g_capn[0] != g_capn[1] ||
                   memcmp(g_cap[0], g_cap[1], sizeof(g_cap[0][0]) * g_capn[0]) != 0);
        if (!bad) bad = memcmp(g_natw->mem, idata, isave_n) != 0;
        if (!bad) bad = memcmp(g_seqfix_n, g_seqfix_i, sizeof(g_seqfix_i)) != 0;
        if (bad) {
            fails++;
            if (fails <= 4) {
                uint32_t da = 0xFFFFFFFFu, sa = 0xFFFFFFFFu;
                for (uint32_t a = 0; a < isave_n; a++)
                    if (g_natw->mem[a] != idata[a]) { da = a; break; }
                for (uint32_t a = 0; a < sizeof(g_seqfix_i); a++)
                    if (g_seqfix_n[a] != g_seqfix_i[a]) { sa = a; break; }
                int ax_d = -1;
                for (int i = 0; i < 12; i++) if (iax[i] != nax[i]) { ax_d = i; break; }
                fprintf(stderr, "AILNAT-DIFF nongame t=%d h i=%04X n=%04X ax#%d %04X/%04X outs i=%d n=%d blob@%04X seq@%04X\n",
                        t, ih, nh, ax_d,
                        ax_d >= 0 ? iax[ax_d] : 0, ax_d >= 0 ? nax[ax_d] : 0,
                        g_capn[0], g_capn[1], (unsigned)da, (unsigned)sa);
            }
        }
    }
    v2_ailnat_set_far_read(nullptr);
    v2_ailnat_set_far_write(nullptr);

    memcpy(idata, isave, isave_n);   // restore the live driver image
    v2_ailnat_attach(live, live_size);
    // (Of the 384 ticks one in eight has a sequence that is over: with one alone nothing is served.)
    if (served < 320 || registered != 128 + 96) {
        fails++;
        fprintf(stderr, "AILNAT-DIFF the sequencer's sweeps compare nothing: %d of 384 ticks found a sequence to play, %d of 224 registrations one in the file\n", served, registered);
    }
    fprintf(stderr, "AILNAT-SELFTEST: cases=%d fails=%d\n", cases, fails);
    return fails == 0;
}
