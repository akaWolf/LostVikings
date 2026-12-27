// v2_ail_native.h — what v2_ail_native.cpp gives the other modules: the NATIVE sequencer, a line-by-line port of
// SBPFM.ADV. Every function carries the name of the procedure it replicates, as the driver's source has it
// (v2_ail_driver.h), its blob address (the last hex number of its name) and, where it serves an AIL function code,
// the code (fnXX); the state lives in this instance's own copy of the blob image.
#pragma once
#include <cstdint>

// ---------------------------------------------------------------------------------------------------------------------
// The instance: the blob image, its port hooks (the unit judge's OUT capture and the real OPL feed), its far memory
// ---------------------------------------------------------------------------------------------------------------------
typedef void (*nat_out_fn)(uint16_t port, uint8_t val);
typedef uint8_t (*nat_in_fn)(uint16_t port);

// An instance is one driver. The functions below work on the instance in use: the game's own, unless another is
// selected around a call — the driver of a second engine of the process (v2_ail.cpp selects it under the
// driver's lock and puts the one before back).
struct V2NatWorld;
V2NatWorld* v2_ailnat_world_new();              // a new instance: nothing loaded, no hooks, no map
void v2_ailnat_world_delete(V2NatWorld* w);
V2NatWorld* v2_ailnat_use(V2NatWorld* w);       // w is in use from here (null: the game's own); returns the one that was
void v2_ailnat_attach(uint8_t* image, uint32_t size);     // the driver's image is this memory, 64K of it: its variables are stored there
void v2_ailnat_load(const uint8_t* blob, uint32_t size);  // ... or a copy of it in the instance's own buffer
void v2_ailnat_set_io(nat_out_fn o, nat_in_fn i);
void v2_ailnat_map_segment(uint16_t para, uint8_t* ptr, uint32_t size);   // far memory: a paragraph range of host memory
struct V2StateView;
void v2_ailnat_map_state(uint16_t para, const V2StateView& st);           // far memory: the game's DS at its paragraph, the state itself
void v2_ailnat_set_self_seg(uint16_t seg);   // the code segment the blob records as its own (fn64 stores cs)
uint16_t v2_ailnat_self_seg(void);
uint16_t v2_ailnat_last_dx(void);            // dx of the last call (far values return in dx:ax)
uint8_t* v2_ailnat_data();                   // the driver's resident memory (code + live data)
uint32_t v2_ailnat_size();                   // the image's length in it

// ---------------------------------------------------------------------------------------------------------------------
// The AIL functions, by code
// ---------------------------------------------------------------------------------------------------------------------
uint16_t v2_ailnat_fn64_describe_driver_27c8(void);
uint16_t v2_ailnat_fn65_detect_device_140e(uint16_t io);
void v2_ailnat_fn66_init_driver_35d8(uint16_t io);
void v2_ailnat_fn67_serve_driver_331e(void);                      // the timer tick
void v2_ailnat_fn68_shutdown_driver_3709(uint16_t x, uint16_t y);
uint16_t v2_ailnat_fn96_get_state_size_3797(void);
uint16_t v2_ailnat_fn97_register_seq_37f6(uint16_t seq_off, uint16_t seq_seg, uint16_t index, uint16_t st_off, uint16_t st_seg, uint16_t tbl_off, uint16_t tbl_seg);
void v2_ailnat_fn98_release_seq_393c(uint16_t handle_off);
uint16_t v2_ailnat_fn99_get_cache_size_16d9(void);
void v2_ailnat_fn9A_define_cache_16f0(uint16_t off, uint16_t seg, uint16_t size);
uint16_t v2_ailnat_fn9B_get_request_1736(uint16_t handle);
void v2_ailnat_fn9C_install_timbre_18db(uint16_t bank, uint16_t patch, uint16_t off, uint16_t seg);
void v2_ailnat_fn9D_protect_timbre_161c(uint16_t bank, uint16_t patch);
void v2_ailnat_fn9E_unprotect_timbre_1662(uint16_t bank, uint16_t patch);
uint16_t v2_ailnat_fn9F_timbre_status_16a8(uint16_t bank, uint16_t patch);
void v2_ailnat_fnAA_start_seq_3980(uint16_t handle);
void v2_ailnat_fnAB_stop_seq_3a15(uint16_t handle);
void v2_ailnat_fnAD_resume_seq_3a5b(uint16_t handle);
uint16_t v2_ailnat_fnAE_get_seq_status_3a9e(uint16_t handle);
uint16_t v2_ailnat_fnAF_get_rel_volume_3c57(uint16_t handle);
uint16_t v2_ailnat_fnB0_get_rel_tempo_3c31(uint16_t handle);
void v2_ailnat_fnB1_set_rel_volume_3cf1(uint16_t handle, uint16_t target, uint16_t ms);
void v2_ailnat_fnB2_set_rel_tempo_3c7d(uint16_t handle, uint16_t target, uint16_t ms);
uint16_t v2_ailnat_fnB3_get_beat_count_3ac4(uint16_t handle);
uint16_t v2_ailnat_fnB4_get_bar_count_3aea(uint16_t handle);
void v2_ailnat_fnB5_branch_index_3b69(uint16_t handle, uint16_t id);
uint16_t v2_ailnat_fnB6_get_control_val_3d6e(uint16_t handle, uint16_t ch, uint16_t ctl);
void v2_ailnat_fnB7_set_control_val_3db1(uint16_t handle, uint16_t ch, uint16_t ctl, uint16_t val);
uint16_t v2_ailnat_fnB9_get_chan_notes_3de6(uint16_t handle, uint16_t ch);
void v2_ailnat_fnBA_send_cv_msg_27e6(uint16_t stat, uint16_t d1, uint16_t d2);
void v2_ailnat_send_midi_message_2629(uint16_t status, uint16_t d1, uint16_t d2);   // no AIL function: the MIDI dispatcher fnBA hands its message to
void v2_ailnat_fnBB_send_sysex_msg_280a(void);
void v2_ailnat_fnBC_write_display_280f(void);
void v2_ailnat_fnBD_install_callback_37ae(uint16_t cb_off, uint16_t cb_seg, uint16_t caller_ds);
void v2_ailnat_fnBE_cancel_callback_37d4(void);
uint16_t v2_ailnat_fnBF_lock_channel_3e20(void);
void v2_ailnat_fnC0_map_seq_channel_3b10(uint16_t handle, uint16_t ch, uint16_t newch);
void v2_ailnat_fnC1_release_channel_3ea3(uint16_t ch_plus_1);
uint16_t v2_ailnat_fnC2_true_seq_channel_3b3c(uint16_t handle, uint16_t ch);

// V2_AILNAT_SELFTEST=1 (after the AIL boot): randomized unit sweeps of each ported function against the interpreter
// on an identical data image; any mismatch is fatal-loud. The test build's alone (v2_ail_native_selftest.inc).
int v2_ailnat_selftest(void);
