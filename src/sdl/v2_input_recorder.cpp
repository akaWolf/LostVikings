// V2_ONLY input record/replay. Drop-in wrapper for SDL_PollEvent.
//
// FRAME-BASED for deterministic replay: events tagged with the engine's game_frame
// (incremented in v2_phase_frame_begin). Replay injects events when game
// frame counter reaches the recorded frame — independent of system clock /
// FPS → identical game state on every replay → reliable bug reproduction.
//
// File format SDL-INDEPENDENT (action names) — future SDL-less replayers
// can parse same files.

#include "v2_input_recorder.h"
#include "app/log.h"
#include "v2_keymap.h"
#include "v2_coop.h"          // UX stage 8: `# coop N` headers, the `ACTION@k` events of players 2..3
#include "v2_net.h"           // UX stage 8 step 3: the lockstep batches
#include "v2_ui.h"            // 2026-10-06: the KEYS 1/2/3 option (v2_viking_keys_on)
#include <string>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <mutex>
#include <atomic>
#include "render.h"
#include "presenter.h"
#include "engine/engine.h"
#include "engine/loop.h"
#include "debug/vars.h"

// What this file takes from the other modules comes from the headers above, at file scope:
// an extern declaration INSIDE the anonymous namespace binds to (anonymous namespace)::name — the
// classic trap.

namespace {

enum Mode { MODE_DISABLED, MODE_RECORD, MODE_REPLAY };

Mode g_mode = MODE_DISABLED;
FILE* g_record_file = nullptr;
bool g_strict_replay = false;  // true = ignore real keyboard even after queue exhausted
int g_replay_viking_keys = -1; // the replay's '# viking_keys N' header (0 once a file is parsed without one; -1 = no replay)

// Action ↔ SDL_Keycode mapping is sourced from v2_keymap (runtime cfg).
// Recorder writes the action NAME — replay can resurrect the same logical
// action even if the user's physical binding changes between runs.
inline const char* sdl_key_to_action(SDL_Keycode k) { return v2_keymap_sdl_to_action(k); }
inline SDL_Keycode action_to_sdl_key(const char* n) { return v2_keymap_action_to_sdl(n); }

struct ReplayEvent {
    int      frame;  // the engine's game_frame at record time
    uint8_t  kind;   // 0=KEYDOWN, 1=KEYUP, 2=typematic repeat (KR)
    SDL_Keycode keycode;
    long     seq;    // sub_12352 call number that first saw it (-1 = legacy)
    uint8_t  player; // co-op: 0 = player 1 (the keyboard's action), 1 / 2 = `ACTION@2` / `ACTION@3` (that player's bits)
    uint16_t bits;   // 2026-10-06: a bits event (`B<4 hex>` — a game controller's bit of the input word); keycode SDLK_UNKNOWN then
};
// `ACTION@k` (k = 2 or 3, the player number as written): strips the suffix,
// returns the 0-based player; 0 without a suffix; -1 on a bad number
int split_player(char* action) {
    char* at = strchr(action, '@');
    if (!at) return 0;
    int k = atoi(at + 1);
    *at = 0;
    return (k >= 2 && k <= 3) ? k - 1 : -1;
}
// `B<4 hex>` (2026-10-06): a bits event — a game controller's bit(s) of the input word,
// applied the way the live pad path applies them (the tap accumulator + the held word
// for player 1, the player's accumulators for players 2..3), never through a keyboard
// key: no INT9 letter, no spec byte. Before, a pad's bit was recorded under the name
// of a keyboard key carrying it, so a replay typed that key's letter into the password
// screen, and a bit whose only keys carry a spec offset (X = 0x80, S's bit) had no
// name at all and was lost from recordings and from the lockstep batches.
bool parse_bits_token(const char* a, uint16_t* bits) {
    if (!a || a[0] != 'B' || strlen(a) != 5) return false;
    for (int i = 1; i < 5; i++) if (!isxdigit((unsigned char)a[i])) return false;
    *bits = (uint16_t)strtoul(a + 1, nullptr, 16);
    return true;
}
std::string bits_token(uint16_t bits) { char b[8]; snprintf(b, sizeof b, "B%04X", bits); return b; }
std::vector<ReplayEvent> g_replay_queue;
std::atomic<size_t> g_replay_pos{0};   // the game thread steps it; the window's event loop asks whether the replay still holds the keyboard
bool g_replay_exhausted_logged = false;
// Seq channel (level2 saga): the frame tag is too coarse — sub_12352 runs
// SEVERAL times per frame (sub_1086f audio loop re-enters it), each call
// re-publishes word_28896/28898, so WHICH call first sees an event decides
// whether the scene script observes it (an edge published to call #k is
// overwritten by call #k+1 before the VM pass reads it). Live loses taps
// that land between the "wrong" calls — replay must lose the SAME ones.
// Fix: tag every recorded event with the global 12352-call number and
// inject it right before the same-numbered call on replay. Legacy files
// (3 columns) keep the old FRAME_BEGIN drain path bit-for-bit.
bool g_replay_has_seq = false;

// RECORD mode: the render thread captures SDL key edges into this pending queue
// (action + kind only — NO frame tag). The game thread drains it inside
// sub_12352 (v2_input_record_drain) and writes each event tagged with the frame
// the game ACTUALLY reads input on (the engine's game_frame at that sub_12352 call).
//
// Why not tag on the render thread: the render thread observes the engine's game_frame
// asynchronously, so a key pressed inside a blocking wait-loop (which polls input
// but doesn't advance the frame counter) could be logged a frame LATE — after the
// loop already got the input and the main loop bumped the counter. That made the
// recorded frame one ahead of where the game reads it, so on replay the
// frame-gated event never became due while the loop sat on the frozen counter →
// deadlock. Tagging at the game-thread read makes record == replay.
struct PendingRec { std::string action; uint8_t kind; }; // kind 0=KD 1=KU 2=KR; action may carry `@k` (a pad of player k)
std::vector<PendingRec> g_pending_record;
std::mutex g_pending_mutex;

// UX stage 8 step 3 — the lockstep. This client's events wait here until the
// next read packs them into the batch of read n + delay (v2_net.h); the
// events applied at a read are the batches of every player for that read.
std::atomic<bool> g_net{false};             // set by the game thread, or by the menu's join thread (v2_net_join_async)
bool g_net_synced = false;                  // false: a joiner waiting for the host's image (its reads run free until then)
int  g_net_local = 0;                       // the player this client's keyboard is
std::vector<V2NetEvent> g_pending_net;      // under g_pending_mutex
long g_net_batches = 0, g_net_applied = 0;


void parse_replay_file(const char* path) {
    g_replay_viking_keys = 0;      // a replay without the header plays with the digits inert (the canon)
    FILE* f = fopen(path, "r");
    if (!f) {
        v2_log(Log::Input, "v2_input_recorder: replay file '%s' open FAILED — disabled\n", path);
        return;
    }
    char line[128];
    int parsed = 0, skipped = 0;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') {
            // `# coop N`: the recording is a 2- or 3-player game (v2_coop.h)
            int np = 0;
            if (sscanf(line, "# coop %d", &np) == 1) v2_coop_set_players(np);
            // `# viking_keys 1` (the first form) / `# options k=v ...`: the simulation options the
            // recording was made with (v2_options_sim_string) — applied over the replayer's cfg so the
            // replay plays the world it was recorded in; KEYS 123 follows the header, never the cfg
            int vk = 0;
            if (sscanf(line, "# viking_keys %d", &vk) == 1) g_replay_viking_keys = vk != 0;
            if (!strncmp(line, "# options ", 10)) { v2_options_sim_apply(line + 10); g_replay_viking_keys = v2_options.viking_keys.load() ? 1 : 0; }
            continue;
        }
        if (line[0] == '\n' || line[0] == '\0') continue;
        int frame;
        char k[4], action[40];
        long seq = -1;
        int n = sscanf(line, "%d %3s %39s %ld", &frame, k, action, &seq);
        if (n < 3) { skipped++; continue; }
        int player = split_player(action);      // `RIGHT@2`: player 2's RIGHT (co-op)
        if (player < 0) {
            v2_log(Log::Input, "v2_input_recorder: bad player in '%s' at f=%d — skipped\n", action, frame);
            skipped++; continue;
        }
        uint16_t bits = 0;
        const bool is_bits = parse_bits_token(action, &bits);   // `B0100`: a controller's bit, no key behind it
        SDL_Keycode kc = is_bits ? SDLK_UNKNOWN : action_to_sdl_key(action);
        if (!is_bits && kc == SDLK_UNKNOWN) {
            v2_log(Log::Input, "v2_input_recorder: unknown action '%s' at f=%d — skipped\n", action, frame);
            skipped++; continue;
        }
        uint8_t kind;
        if      (strcmp(k, "KD") == 0) kind = 0;
        else if (strcmp(k, "KU") == 0) kind = 1;
        else if (strcmp(k, "KR") == 0) kind = 2;  // typematic repeat
        else {
            v2_log(Log::Input, "v2_input_recorder: unknown kind '%s' at f=%d — skipped\n", k, frame);
            skipped++; continue;
        }
        ReplayEvent e{};
        e.frame = frame;
        e.kind = kind;
        e.keycode = kc;
        e.seq = (n == 4) ? seq : -1;
        e.player = (uint8_t)player;
        e.bits = is_bits ? bits : 0;
        g_replay_queue.push_back(e);
        parsed++;
    }
    fclose(f);
    // seq mode only when EVERY event carries the 4th column — a mixed file
    // would interleave two delivery disciplines, so it falls back to legacy.
    g_replay_has_seq = !g_replay_queue.empty();
    for (const auto& e : g_replay_queue)
        if (e.seq < 0) { g_replay_has_seq = false; break; }
    v2_log(Log::Input, "v2_input_recorder: replay loaded %d events from '%s' (%d skipped, %s delivery)\n",
            parsed, path, skipped, g_replay_has_seq ? "seq" : "legacy frame");
}

// Stable one-char names for keys outside the action keymap. Letters and
// digits DO affect the game even unmapped — the INT9 letter channel
// ([28C] = LUT[scancode]) feeds the password screen from EVERY keydown —
// so dropping them made recordings of letter-typed passwords unreplayable
// (the level3 recording lost its T/L/P presses entirely). The replay
// parser already resolves single-char names via parse_sdl_key.
const char* raw_key_name(SDL_Keycode k) {
    static char names[36][2];
    if ((k >= 'a' && k <= 'z')) { char* s = names[k - 'a'];      s[0] = (char)k; s[1] = 0; return s; }
    if ((k >= '0' && k <= '9')) { char* s = names[26 + k - '0']; s[0] = (char)k; s[1] = 0; return s; }
    return nullptr;
}

// A typematic repeat of this key does something in the game: it is a letter of the INT9 [28C] channel, or the
// game clears the key's byte itself after acting on it — the repeat's make code stores 1 there again
// (render.cpp, sdl_spec_state).
bool repeat_has_effect(SDL_Keycode sym) {
    if (sdl_int9_dos_scan(SDL_GetScancodeFromKey(sym))) return true;
    uint16_t key_val = 0, spec_off = 0;
    v2_keymap_lookup_sdl(sym, &key_val, &spec_off);
    return sdl_spec_game_clears(spec_off);
}

void log_keyboard_event(const SDL_Event* e) {
    if (!g_record_file) return;
    uint8_t kind;
    if (e->type == SDL_KEYDOWN && e->key.repeat) {
        // A live typematic repeat has two game effects: the INT9 [28C]
        // note, and the make code's 1 in the byte of a key the game clears
        // itself (render.cpp sdl_spec_state: S and M with ALT, F4) — press_edges
        // and the key bits are !repeat-gated in both event loops. Record
        // repeats of such keys as KR so replays feed the same series; repeats
        // of the other scancodes are live no-ops and stay unrecorded.
        if (!repeat_has_effect(e->key.keysym.sym))
            return;
        kind = 2;
    } else {
        kind = (uint8_t)(e->type == SDL_KEYDOWN ? 0 : 1);
    }
    const char* action = sdl_key_to_action(e->key.keysym.sym);
    if (!action) action = raw_key_name(e->key.keysym.sym);
    if (!action) return;  // truly irrelevant key (no action, no [28C] effect)
    // Don't write here (render thread): only capture the action + edge into the
    // pending queue. The game thread tags it with the read-frame in
    // v2_input_record_drain (called from sub_12352). See g_pending_record note.
    std::lock_guard<std::mutex> lk(g_pending_mutex);
    g_pending_record.push_back({action, kind});
}

// One event of this client, into the pending batch. The event format is the
// recorder's: an action name, `@k` behind it for a player other than the
// first (`RIGHT@2`). A client that is player k > 1 sends its own keyboard's
// game actions (the ones with key bits) as `ACTION@k`; its letters and spec
// keys stay at home (the host's keyboard drives the menus and passwords),
// and its TAB goes as player 1's — the pause / inventory screen of sub_11ba5
// is one shared screen, any player opens and closes it. A replay's events
// (the loopback bench: every instance reads the same 3-player file) are kept
// when their player is this one; the solo pipeline (no peers) keeps them all.
void net_push(uint8_t kind, std::string name) {
    std::lock_guard<std::mutex> lk(g_pending_mutex);
    g_pending_net.push_back(V2NetEvent{v2_frame_now(), kind, std::move(name)});
}
std::string with_player(const char* action, int player) {
    std::string n = action;
    if (player > 0) n += "@" + std::to_string(player + 1);
    return n;
}
void net_capture_impl(const SDL_Event* e, bool from_replay, int player) {
    uint8_t kind;
    if (e->type == SDL_KEYDOWN && e->key.repeat) {
        if (!repeat_has_effect(e->key.keysym.sym)) return;   // a live no-op
        kind = 2;
    } else {
        kind = (uint8_t)(e->type == SDL_KEYDOWN ? 0 : 1);
    }
    const char* action = sdl_key_to_action(e->key.keysym.sym);
    if (!action) action = raw_key_name(e->key.keysym.sym);
    if (!action) return;
    if (from_replay) {
        if (v2_net_peer_count() > 0 && player != g_net_local) return;
        net_push(kind, with_player(action, player));
        return;
    }
    if (!g_net_synced) return;                  // nothing before the join: the image replaces this world
    if (g_net_local > 0) {
        // a client's keyboard: its game actions (the keys with an input bit) go to the stream;
        // the letters and the spec-only keys stay home (the host runs the menus and passwords).
        // 2026-10-06: a key with BOTH a bit and a spec offset — S (use / talk + the SFX mute),
        // Ctrl (previous viking + the modifier), the digits of KEYS 1/2/3 — sends its bit too:
        // the spec part is local by construction (the apply path of players 2..3 takes bits
        // only), and dropping the whole key left a client without use / talk and the cycle key.
        uint16_t kv = 0, so = 0;
        v2_keymap_lookup_sdl(e->key.keysym.sym, &kv, &so);
        if (kv == 0) return;
        net_push(kind, with_player(action, (kv & INPUT_INVENTORY) ? 0 : g_net_local));
        return;
    }
    net_push(kind, action);
}
// A game controller's bits (this client's pad) into the batch, one `B<hex>` token per bit
// (the TAB bit goes as player 1's: the shared pause / inventory screen, as for the keyboard)
void net_capture_bits(uint16_t bits, bool down) {
    if (!g_net_synced) return;
    for (int b = 0; b < 16; b++) {
        const uint16_t bit = (uint16_t)(1u << b);
        if (!(bits & bit)) continue;
        net_push(down ? 0 : 1, with_player(bits_token(bit).c_str(), (bit & INPUT_INVENTORY) ? 0 : g_net_local));
    }
}
// a replay's bits event in a lockstep game: kept when its player is this one (the loopback
// bench reads one 3-player file everywhere), all of them in the solo pipeline — net_capture_impl's rule
void net_capture_bits_replay(uint16_t bits, uint8_t kind, int player) {
    if (v2_net_peer_count() > 0 && player != g_net_local) return;
    net_push(kind, with_player(bits_token(bits).c_str(), player));
}

// Replay clock: equals the frame counter on the normal path, but keeps
// ADVANCING inside blocking loops (pw screen, dialogs, viking-switch spins)
// where the engine's game_frame freezes — otherwise events timestamped past the
// loop entry would never become due and no replay could ever type a
// password. FRAME_BEGIN re-syncs it to the real frame; each blocking-tick
// drain advances it by one virtual frame.
long g_replay_clock = 0;

bool dequeue_due_replay(SDL_Event* out, int* player, uint16_t* bits) {
    if (g_replay_pos >= g_replay_queue.size()) {
        if (!g_replay_exhausted_logged && !g_replay_queue.empty()) {
            g_replay_exhausted_logged = true;
            v2_log(Log::Input, "v2_input_recorder: REPLAY queue exhausted at frame=%d\n",
                    g_engine.game_frame);
        }
        return false;
    }
    const ReplayEvent& e = g_replay_queue[g_replay_pos];
    if ((long)e.frame > g_replay_clock)
        return false;  // event gated to a future (virtual) frame — not due yet
    SDL_zerop(out);
    out->type = (e.kind == 1) ? SDL_KEYUP : SDL_KEYDOWN;
    out->key.keysym.sym = e.keycode;
    out->key.keysym.scancode = SDL_GetScancodeFromKey(e.keycode);
    out->key.repeat = (e.kind == 2) ? 1 : 0;   // KR = typematic repeat
    out->key.state = (e.kind == 1) ? SDL_RELEASED : SDL_PRESSED;
    out->key.timestamp = SDL_GetTicks();
    if (player) *player = e.player;
    if (bits) *bits = e.bits;
    g_replay_pos++;
    return true;
}

// A bits event (`B<hex>`, a controller's bit): applied as the live pad path applies it — the
// tap accumulator and the held word for player 1 (presenter.cpp's controller case), the
// player's accumulators for players 2..3 — through the KEYS 123 mask, with no INT9 letter and
// no spec byte. KR (typematic) does not exist for bits.
void apply_bits_event(uint16_t bits, bool down, int player, const char* via) {
    bits = v2_input_bits_mask(bits);
    if (!bits) return;
    static const bool drain_log = dbg::is_set("V2_DRAIN_LOG");
    if (drain_log)
        v2_log(Log::Input, "DRAIN-%s[f%d]: %s bits=%04X player=%d\n", via, g_engine.game_frame, down ? "KD" : "KU", bits, player + 1);
    if (player > 0) {
        if (g_v2_coop_players > 1) v2_coop_key(player, bits, down, false);
        return;
    }
    if (down) {
        sdl_input_press_edges.fetch_or(bits, std::memory_order_relaxed);
        input_keys |= bits; input_keys_v2 |= bits;
    } else {
        input_keys &= (uint16_t)~bits; input_keys_v2 &= (uint16_t)~bits;
    }
}

// Deterministic replay injection. The render-thread poll loop applied
// KD/KU replay events to sdl_spec_state/input_keys ASYNCHRONOUSLY to the
// game thread's frame_begin snapshot — under load an event tagged frame N
// landed in frame N+-1 (PSNAP flakes on [34]/[3C6] scratch words). In
// REPLAY mode the game thread now drains due events itself, right before
// every sdl_spec_snapshot_take(), applying them synchronously; the poll
// wrapper no longer hands KD/KU to the render loops (see below).
void apply_replay_event(const SDL_Event& e, const char* via, int player) {
    uint16_t key_val = 0, spec_off = 0;
    v2_keymap_lookup_sdl(e.key.keysym.sym, &key_val, &spec_off);
    key_val = v2_input_bits_mask(key_val);   // KEYS 1/2/3: the digits' bits only when the option is on for this world
    if (player > 0) {
        // `ACTION@k`: another player's action — its bits go to that player's
        // accumulators only. No keyboard stands behind it: no DOS words, no
        // INT9 letter, no spec latch.
        if (g_v2_coop_players > 1 && key_val) v2_coop_key(player, key_val, e.type == SDL_KEYDOWN, e.key.repeat != 0);
        return;
    }
    static const bool drain_log = dbg::is_set("V2_DRAIN_LOG");
    if (drain_log) {
        const char* site = v2_replay_drain_in_loop ? v2_replay_drain_site : nullptr;
        v2_log(Log::Input, "DRAIN-%s%s%s%s[f%d]: %s sym=%d key=%04X spec=%04X ik=%04X\n",
                via, site ? "(" : "", site ? site : "", site ? ")" : "",
                g_engine.game_frame, e.type == SDL_KEYDOWN ? "KD" : "KU",
                (int)e.key.keysym.sym, key_val, spec_off,
                (uint16_t)input_keys);
    }
    if (e.type == SDL_KEYDOWN) {
        // Replays must feed the INT9 letter channel too — the
        // password screen consumes [28C], not only key bits.
        sdl_int9_note_keydown(SDL_GetScancodeFromKey(e.key.keysym.sym));
        // A KR event mirrors the live typematic path exactly — the
        // event loops gate press_edges with !repeat, so a replayed repeat
        // contributes the [28C] note, the make code's 1 in the key's byte
        // (sdl_spec_key_event, as live) and the no-op key-bit OR below.
        if (e.key.repeat) {
            input_keys |= key_val; input_keys_v2 |= key_val;
            if (spec_off) sdl_spec_key_event(spec_off, true);
            return;
        }
        // Tap accumulator: BOTH live event loops OR every KEYDOWN
        // into sdl_input_press_edges so a KEYDOWN+KEYUP pair shorter than
        // one sub_12352 interval still lands as an edge. The drain skipped
        // it → any same-frame KD+KU pair in a recording (X11 autorepeat
        // emits Release+Press pairs with repeat=0, ~30 Hz — a held arrow
        // key on the password screen produces exactly that) collapsed to
        // state-no-change on replay and the press was LOST, so recorded
        // live runs diverged (level2 password typed a different word).
        // Physical presses reach this point (KR returned above), so no
        // !repeat filter is needed on the OR.
        if (key_val) sdl_input_press_edges.fetch_or(key_val, std::memory_order_relaxed);
        input_keys |= key_val; input_keys_v2 |= key_val;
    } else {
        input_keys &= (uint16_t)~key_val; input_keys_v2 &= (uint16_t)~key_val;
    }
    if (spec_off) sdl_spec_key_event(spec_off, e.type == SDL_KEYDOWN);
}

int v2_replay_drain_impl(void) {
    if (g_mode != MODE_REPLAY) return 0;
    // seq-delivery files are injected at the sub_12352 call sites
    // (v2_input_tick_12352) — the frame-clock drain must not double-apply.
    if (g_replay_has_seq) return 0;
    // clock: catch up to the real frame counter when it moves; advance one
    // virtual frame per drain call while it is frozen (blocking loops).
    if ((long)g_engine.game_frame > g_replay_clock)
        g_replay_clock = g_engine.game_frame;
    else
        g_replay_clock++;
    int applied = 0;
    SDL_Event e; int player = 0; uint16_t bits = 0;
    // "loop": delivered by a blocking loop's tick (v2_blocking_loop_tick sets the flag) rather
    // than by the frame-begin drain — the V2_DRAIN_LOG reader needs the distinction (below).
    while (dequeue_due_replay(&e, &player, &bits)) {
        if (bits) {                                            // a controller's bit (`B<hex>`)
            if (g_net.load()) net_capture_bits_replay(bits, e.type == SDL_KEYDOWN ? 0 : 1, player);
            else apply_bits_event(bits, e.type == SDL_KEYDOWN, player, v2_replay_drain_in_loop ? "loop" : "clk");
        }
        else if (g_net.load()) net_capture_impl(&e, true, player);   // lockstep: captured, applied at read + delay
        else apply_replay_event(e, v2_replay_drain_in_loop ? "loop" : "clk", player);
        applied++;
    }
    return applied;
}

} // namespace

// The bridge OUTSIDE the anonymous namespace: a function declared inside it has
// internal linkage — the symbol never exports.
int v2_replay_drain_to_state(void) { return v2_replay_drain_impl(); }
// Set by v2_blocking_loop_tick around its drain (engine/loop.cpp): the events it delivers are
// read by the loop's NEXT iteration (the read precedes the tick, as in the original), so
// a game-build recording made before that order lands them one iteration later than the
// live session did — the "loop" tag in V2_DRAIN_LOG names the events to move back a frame.
bool v2_replay_drain_in_loop = false;
const char* v2_replay_drain_site = nullptr;

// Global sub_12352 call counter — the seq-delivery coordinate. Incremented by
// v2_input_tick_12352 at the single input-read point of the running world
// (orig sub_12352 head in default/headless, the v2_read_input_12352_iter
// V2_ONLY branch in standalone). Diagnostics (V2_12352_LOG) print it too.
long g_sub12352_seq = 0;

// One call = one sub_12352 read. Placed at the TOP of the read, BEFORE the
// press_edges exchange, so that:
//  - RECORD: pending events captured so far are exactly the ones THIS call's
//    exchange/input_keys read will see first → tag them with this seq.
//  - REPLAY (seq files): inject every event tagged <= this seq right before
//    the read — each 12352 call then observes bit-for-bit what live saw,
//    including which call an intra-frame tap lands on (the sub_1086f re-entry
//    structure that made frame-tagged delivery too coarse).
void v2_input_tick_12352(void) {
    g_sub12352_seq++;
    if (g_mode == MODE_RECORD) {
        v2_input_record_drain();
        if (!g_net.load()) return;  // a networked game may record too: its read still needs the batches below
    }
    if (g_mode == MODE_REPLAY && g_replay_has_seq) {
        while (g_replay_pos < g_replay_queue.size() &&
               g_replay_queue[g_replay_pos].seq <= g_sub12352_seq) {
            const ReplayEvent& re = g_replay_queue[g_replay_pos];
            if (re.bits) {                                     // a controller's bit (`B<hex>`)
                if (g_net.load()) net_capture_bits_replay(re.bits, re.kind, re.player);
                else apply_bits_event(re.bits, re.kind == 0, re.player, "seq");
                g_replay_pos++;
                continue;
            }
            SDL_Event e; SDL_zerop(&e);
            e.type = (re.kind == 0) ? SDL_KEYDOWN : SDL_KEYUP;
            e.key.keysym.sym = re.keycode;
            e.key.keysym.scancode = SDL_GetScancodeFromKey(re.keycode);
            e.key.repeat = 0;
            e.key.state = (re.kind == 0) ? SDL_PRESSED : SDL_RELEASED;
            e.key.timestamp = SDL_GetTicks();
            if (g_net.load()) net_capture_impl(&e, true, re.player);   // lockstep: this read packs it, read + delay applies it everywhere
            else apply_replay_event(e, "seq", re.player);
            g_replay_pos++;
        }
        if (g_replay_pos >= g_replay_queue.size() && !g_replay_exhausted_logged &&
            !g_replay_queue.empty()) {
            g_replay_exhausted_logged = true;
            v2_log(Log::Input, "v2_input_recorder: REPLAY queue exhausted at frame=%d seq=%ld\n",
                    g_engine.game_frame, g_sub12352_seq);
        }
    }
    // UX stage 8 step 3 — the lockstep read: what this client captured since the
    // last read becomes its batch of read seq + delay (sent, and queued for
    // itself); then the batches of every player for THIS read are applied in
    // player order, through the same apply_replay_event a seq replay uses.
    if (g_net.load()) {
        // UX stage 8 tails — the image points, on the frame's main read only
        // (a wait loop's read would leave the joiner in another phase than
        // the host was in when it took the picture):
        //  - a joiner runs free until the host's image lands; then this read
        //    becomes the host's read m (the image was taken before batch m),
        //    the replay's earlier events and the keys pressed so far are
        //    dropped, and the client takes part from here;
        //  - the host with a joiner waiting takes the image here, before this
        //    read's batch is consumed, so the joiner gets batch m too;
        //  - the host's LOAD arrives as an image for everybody, applied here.
        if (!g_net_synced) {
            if (g_engine.input_main_read) {
                std::vector<uint8_t> img; long m = 0;
                if (v2_net_take_image(img, m)) {
                    v2_net_adopt_session();
                    if (v2_state_apply_image(img.data(), img.size()) != 0)
                        v2_log(Log::Input, "v2_input_recorder: LOCKSTEP: the host's image failed to load — this client is out of sync\n");
                    g_sub12352_seq = m;
                    g_replay_clock = g_engine.game_frame;
                    while (g_replay_pos < g_replay_queue.size() &&
                           (g_replay_has_seq ? g_replay_queue[g_replay_pos].seq <= m
                                             : (long)g_replay_queue[g_replay_pos].frame <= g_replay_clock))
                        g_replay_pos++;
                    { std::lock_guard<std::mutex> lk(g_pending_mutex); g_pending_net.clear(); }
                    g_net_synced = true;
                    v2_log(Log::Input, "v2_input_recorder: LOCKSTEP joined at read %ld, frame %d (%zu replay events before the join skipped)\n",
                            m, g_engine.game_frame, g_replay_pos.load());
                }
            }
            if (!g_net_synced) return;
        } else if (g_engine.input_main_read) {
            std::vector<uint8_t> img; long m = 0;
            if (v2_net_take_image(img, m)) {
                if (m != g_sub12352_seq) v2_log(Log::Input, "v2_input_recorder: LOCKSTEP: an image for read %ld applied at read %ld\n", m, g_sub12352_seq);
                if (v2_state_apply_image(img.data(), img.size()) != 0)
                    v2_log(Log::Input, "v2_input_recorder: LOCKSTEP: the loaded image failed — out of sync\n");
                else v2_log(Log::Input, "v2_input_recorder: LOCKSTEP: state image applied at read %ld, frame %d\n", g_sub12352_seq, g_engine.game_frame);
            }
            if (v2_net_snapshot_wanted()) {
                std::vector<uint8_t> snap;
                v2_state_serialize(snap);
                v2_net_send_image(g_sub12352_seq, snap, false);
            }
        }
        std::vector<V2NetEvent> batch;
        { std::lock_guard<std::mutex> lk(g_pending_mutex); batch.swap(g_pending_net); }
        v2_net_send_batch(g_sub12352_seq + v2_net_delay(), batch);
        g_net_batches++;
        std::vector<V2NetEvent> evs;
        if (!v2_net_wait_batch(g_sub12352_seq, evs)) return;
        for (const V2NetEvent& ne : evs) {
            char base[48];
            snprintf(base, sizeof base, "%s", ne.action.c_str());
            int player = split_player(base);
            uint16_t nb = 0;
            if (player >= 0 && parse_bits_token(base, &nb)) {   // a controller's bit (`B<hex>`), any player
                if (ne.kind != 2) apply_bits_event(nb, ne.kind == 0, player, "net");
                g_net_applied++;
                continue;
            }
            SDL_Keycode kc = (player < 0) ? SDLK_UNKNOWN : action_to_sdl_key(base);
            if (kc == SDLK_UNKNOWN) {
                static int warned = 0;
                if (warned++ < 5) v2_log(Log::Input, "v2_input_recorder: lockstep action '%s' unknown here — dropped (peers need the same action names)\n", ne.action.c_str());
                continue;
            }
            SDL_Event e; SDL_zerop(&e);
            e.type = (ne.kind == 1) ? SDL_KEYUP : SDL_KEYDOWN;
            e.key.keysym.sym = kc;
            e.key.keysym.scancode = SDL_GetScancodeFromKey(kc);
            e.key.repeat = (ne.kind == 2) ? 1 : 0;
            e.key.state = (ne.kind == 1) ? SDL_RELEASED : SDL_PRESSED;
            e.key.timestamp = SDL_GetTicks();
            apply_replay_event(e, "net", player);
            g_net_applied++;
        }
    }
}

// KEYS 1/2/3 (v2_input_recorder.h): on for this world?
int v2_viking_keys_on(void) {
    if (g_mode == MODE_REPLAY) return g_replay_viking_keys > 0;   // the recording's header, never the option
#ifdef V2_ONLY
    v2_options_ensure_loaded();
    return v2_options.viking_keys.load() ? 1 : 0;
#else
    return 0;   // the test build: the orig half has no such selection, the mirror must not either
#endif
}
uint16_t v2_input_bits_mask(uint16_t bits) {
    return v2_viking_keys_on() ? bits : (uint16_t)(bits & ~0x7u);
}

void v2_input_recorder_net(int local_player, int synced) {
    g_net_local = local_player;
    g_net_synced = synced != 0;
    g_net = true;
    v2_log(Log::Input, "v2_input_recorder: LOCKSTEP mode — this client is player %d, input delay %d read(s)%s\n",
            local_player + 1, v2_net_delay(), synced ? "" : "; waiting for the host's state image");
}
void v2_input_net_capture(const SDL_Event* e) {
    if (!g_net.load() || !e) return;
    if (e->type != SDL_KEYDOWN && e->type != SDL_KEYUP) return;
    net_capture_impl(e, false, 0);
}
void v2_input_net_capture_bits(uint16_t bits, int down) {
    if (!g_net.load()) return;
    net_capture_bits(bits, down != 0);
}
// RECORD mode: a game controller's bits as `B<hex>` tokens, one per bit (`B0100@2` for
// the pad of player 2) — a replay applies them as bits, exactly as the pad did
void v2_input_record_bits(int player, uint16_t bits, int down) {
    if (g_mode != MODE_RECORD || !g_record_file) return;
    for (int b = 0; b < 16; b++) {
        const uint16_t bit = (uint16_t)(1u << b);
        if (!(bits & bit)) continue;
        std::lock_guard<std::mutex> lk(g_pending_mutex);
        g_pending_record.push_back({with_player(bits_token(bit).c_str(), player), (uint8_t)(down ? 0 : 1)});
    }
}
// the menu: the simulation options are locked while a recording or a replay runs
int v2_input_recorder_mode(void) { return g_mode == MODE_RECORD ? 1 : g_mode == MODE_REPLAY ? 2 : 0; }

void v2_input_recorder_init(const char* record_file, const char* replay_file, int strict_replay) {
    g_strict_replay = (strict_replay != 0);
    bool have_rec = (record_file && record_file[0]);
    bool have_rep = (replay_file && replay_file[0]);
    if (have_rec && have_rep) {
        v2_log(Log::Input, "v2_input_recorder: --record-input and --replay-input are mutually exclusive — disabled\n");
        return;
    }
    if (have_rec) {
        g_record_file = fopen(record_file, "w");
        if (!g_record_file) {
            v2_log(Log::Input, "v2_input_recorder: record file '%s' open FAILED — disabled\n", record_file);
            return;
        }
        fprintf(g_record_file, "# Lost Vikings v2 input recording — frame-based, action names SDL-independent\n");
        fprintf(g_record_file, "# Format: <frame> <KD|KU|KR> <ACTION> <seq>  (frame = g_engine.game_frame;\n"
                               "# seq = global sub_12352 call number: replay injects the event right\n"
                               "# before the same-numbered input read — intra-frame exact delivery.\n"
                               "# KR = typematic repeat (#86): feeds the INT9 [28C] channel, and the byte of\n"
                               "# a key the game clears itself after acting on it (S and M with ALT, F4).\n"
                               "# 3-column files from older builds replay via the legacy frame clock.)\n");
        { char ob[192]; v2_options_sim_string(ob, sizeof ob);   // the options that shape this world: the replay plays with them, whatever the replayer's cfg
          fprintf(g_record_file, "# options %s\n", ob); }
        fflush(g_record_file);
        g_mode = MODE_RECORD;
        v2_log(Log::Input, "v2_input_recorder: RECORD mode → '%s'\n", record_file);
        return;
    }
    if (have_rep) {
        parse_replay_file(replay_file);
        if (!g_replay_queue.empty()) {
            g_mode = MODE_REPLAY;
            v2_log(Log::Input, "v2_input_recorder: REPLAY mode from '%s' (%zu events, %s after exhaustion)\n",
                    replay_file, g_replay_queue.size(),
                    g_strict_replay ? "STRICT: ignore real keyboard" : "live keyboard takes over");
        }
    }
}

int v2_input_poll_event(SDL_Event* e) {
    if (!e) return 0;

    if (g_mode == MODE_REPLAY) {
        // KD/KU replay events are now applied ON THE GAME THREAD via
        // v2_replay_drain_to_state() (called from sdl_spec_snapshot_take),
        // synchronously with the frame snapshot — never handed to the
        // render-thread loops (the async apply was the PSNAP flake source).
        bool keyboard_locked = g_strict_replay ||
                               (g_replay_pos < g_replay_queue.size());
        if (keyboard_locked) {
            while (SDL_PollEvent(e)) {
                if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) continue;
                return 1;  // pass through window/quit events
            }
            return 0;
        }
        // Queue exhausted + not strict → live keyboard takeover
        return SDL_PollEvent(e);
    }

    // Record / disabled: pure SDL pass-through; log keyboard in record mode.
    if (!SDL_PollEvent(e)) return 0;
    if (g_mode == MODE_RECORD) log_keyboard_event(e);
    return 1;
}

// RECORD mode: called from the game thread at the sub_12352 read head (via
// v2_input_tick_12352). Writes every pending key edge captured by the render
// thread, tagged with the frame (the engine's game_frame, wait-loop gating)
// AND the 12352 call number (seq column — intra-frame delivery coordinate;
// see g_sub12352_seq note). No-op outside RECORD mode.
static void record_drain_locked(void) {
    if (!g_record_file || g_pending_record.empty()) return;
    for (const auto& p : g_pending_record)
        fprintf(g_record_file, "%d %s %s %ld\n", g_engine.game_frame,
                p.kind == 0 ? "KD" : p.kind == 1 ? "KU" : "KR",
                p.action.c_str(), g_sub12352_seq);
    fflush(g_record_file);
    g_pending_record.clear();
}

void v2_input_record_drain(void) {
    if (g_mode != MODE_RECORD) return;
    std::lock_guard<std::mutex> lk(g_pending_mutex);
    record_drain_locked();
}

// Called where the process ends (app/leave.cpp), on whatever thread that is: the file is closed under the drain's lock —
// the game thread may be about to write.
void v2_input_recorder_shutdown(void) {
    std::lock_guard<std::mutex> lk(g_pending_mutex);
    if (g_record_file) {
        record_drain_locked();    // flush any key edges captured but not yet written
        // Persist the frame the recording session actually ended on, so the
        // replay can run for exactly the same number of frames (run to the last
        // frame reached during recording — not the last input event, not an
        // arbitrary tail). record.sh reads this for the .frames budget.
        // the engine's game_frame: engine/engine.h
        fprintf(g_record_file, "# end-frame %d\n", g_engine.game_frame);
        fclose(g_record_file);
        g_record_file = nullptr;
    }
    g_mode = MODE_DISABLED;
}
