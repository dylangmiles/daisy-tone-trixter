// audio/dsp_chain.h — per-CHANNEL, menu-ready DSP stage chains for Tone Trixie.
//
// ⚠ TWO CHANNELS since 2026-12-07 (CH B chain). Every chain call takes a channel (CH_A / CH_B); each
// channel owns its own stage INSTANCES (params + filter/comp/delay state), so A and B never share
// state. The preset LIST is shared (one presets.txt) -- a preset's `kind` says which channel can run it.
//
// ⚠ A preset's KIND fixes the channel's STRUCTURE (decided 2026-12-07, builder): it is baked into the
// preset, never a menu toggle, because it changes which stages exist at all.
//
//   kind    stages (in order)                       IR    into MAIN   phantom      channels
//   inst    in -> [IR] -> eq -> xfmr -> comp -> out  yes   yes         forced OFF   A and B
//   voice   in -> eq -> comp -> chorus -> reverb -> out  no  yes       preset       B only
//   ref     in (level only -- IR-training mic)       no    NO          preset       B only
//   off     (none -- CH B silent, skipped)           no    NO          off          B only
//
// `ref` is the measurement mic for deriving body IRs: only its in.level, and kept OUT of the main mix so
// a room mic never feeds the amp. It reaches only USB ch4/5.
// `off` is CH B's power-on state and an ordinary card preset: an empty XLR is ~+30 dB of preamp hiss, so
// an unused CH B must not be summed. Nothing is processed (USB ch5 = silence).
//
// ⚠ LEVELS (2026-12-07, builder): BOTH channels are just in.level -> chain -> out.level, summed into MAIN
// at unity. The old CH B board strip (b.trim before everything, b.mix into MAIN) was DROPPED: every level
// lives in the preset, so it travels with the mic.
//
// ⚠ BYPASS (g_dsp_bypass) bypasses BOTH channels (builder, 2026-12-07): each chain takes its dry path
// times that channel's byp.level.
//
// Console: every chain command is CHANNEL-PREFIXED -- "a.eq.mid_gain 3", "b.reverb on", "b.dump".
// No unprefixed stage commands (clean break 2026-12-07; the studio follows).
//
// All control entry points are foreground-only; the audio callback only calls dsp_chain_process,
// dsp_chain_in_gain and dsp_chain_ir_enabled.
#ifndef TT_DSP_CHAIN_H
#define TT_DSP_CHAIN_H

#include <stdbool.h>
#include <stddef.h>

enum { CH_A = 0, CH_B = 1, TT_N_CH = 2 };

typedef enum { KIND_INST = 0, KIND_VOICE = 1, KIND_REF = 2, KIND_OFF = 3 } tt_kind_t;
const char *dsp_chain_kind_name(int kind);   // "inst" / "voice" / "ref" / "off"
char        dsp_chain_ch_letter(int ch);     // 'a' / 'b'

typedef struct {
    const char *name;     // short token used by the UART/menu (e.g. "mid_gain")
    float       value;
    float       vmin, vmax, vstep;
    const char *unit;     // "dB", "Hz", ":1", "ms", "x" — for menu display
} Param;

typedef struct Stage Stage;
struct Stage {
    const char *name;        // stage token (e.g. "eq", "comp", "out")
    bool        enabled;     // per-stage on/off (bypass when false)
    Param      *params;
    int         n_params;
    bool        dirty;       // params changed -> recompute() before next process()
    void      (*recompute)(Stage *self, float fs);
    void      (*process)(Stage *self, float *buf, int n);
    void       *state;       // stage-specific working state
};

// Global passthrough for BOTH channels: when true every stage is skipped and each channel applies only
// its byp.level. Per-stage `enabled` flags are preserved.
extern volatile bool g_dsp_bypass;

// Build both chains for the sample rate. Allocates the voice-FX delay lines (heap = D2 SRAM) once.
void dsp_chain_init(float fs);

// Process one mono block of channel `ch` in place through its kind's enabled stages.
void dsp_chain_process(int ch, float *buf, int n);

// Channel's current kind (from the last preset loaded into it). CH_A is always KIND_INST; CH_B starts OFF.
int  dsp_chain_kind(int ch);

// Bypass make-up gain per channel, 0..8, 1.0 = true unity (preset key byp.level).
void  dsp_chain_set_byp_level(int ch, float g);
float dsp_chain_byp_level(int ch);
void  dsp_chain_set_comp_auto(int ch, bool on);   // comp auto-makeup (1/avg-GR) -- preset key comp.auto
bool  dsp_chain_comp_auto(int ch);

// IR gate for the host's convolver of channel `ch`: true only if the channel is INST, its IR flag is on
// AND global bypass is off. The convolution itself runs in main.cpp.
bool dsp_chain_ir_enabled(int ch);
void dsp_chain_set_ir_enabled(int ch, bool on);   // raw flag (host: "none" IR -> off)
bool dsp_chain_ir_on(int ch);                     // raw flag, ignores bypass/kind

// Input gain the host applies BEFORE the IR. 1.0 when the in stage is off or bypassed (a ref preset
// keeps its in.level even in bypass -- a measurement must not change level with the stomp).
float dsp_chain_in_gain(int ch);

// Comp meters per channel (read-and-reset peak hold). OLED copy and an independent host (studio) copy.
float dsp_chain_comp_gr_db(int ch);
float dsp_chain_comp_in_db(int ch);
float dsp_chain_comp_gr_db_host(int ch);
float dsp_chain_comp_gr_peek(int ch);       // OLED copy, raw linear, NOT reset (debug)
float dsp_chain_comp_in_db_host(int ch);

// --- Presets ----------------------------------------------------------------------------------------
// Plain data, from the built-in table or parsed from the SD card (audio/tt_store). `ir` names the IR
// (a WAV filename on the card), NULL = none. Only `inst` presets use it.
typedef struct {
    const char *name;
    const char *ir;                       // IR filename, or NULL = dry (no convolution)
    bool  in_on, eq_on, comp_on, out_on;
    float in_level;
    float lo_f, lo_g, mid_f, mid_g, mid_q, hi_f, hi_g;
    float thr, ratio, att, rel, mkup;
    float out_level;
    int   pga;                            // legacy ES8388 PGA (Pico). ⚠ IGNORED on the Daisy (TAC5242).
    float byp_level;                      // gain in BYPASS only, 0..8, <=0 = unity -- level-matches the A/B.
                                          // ⚠ Set 1.0 (or omit) for any measurement.
    float bk_level;                       // backing-track level 0..2, <=0 = leave unchanged (CH A presets)
    float dry_mix;                        // HP'd dry blended onto the wet IR, 0..1, <0 = leave unchanged
    bool  xfmr_on;                        // Neve-style transformer stage (inst)
    float xf_drive, xf_tilt, xf_bias, xf_hf_f, xf_hf_g, xf_mix;
    int   ir_norm, comp_auto;             // unity gain staging opt-ins
    // ⚠ 2026-12-07 CH B additions.
    int   kind;                           // tt_kind_t; absent = inst
    int   phantom;                        // 48 V for voice/ref presets: 1 on, 0 off. inst forces off.
    float hp_f, lp_f;                     // eq low-cut / high-cut (Hz); 0 = keep the stage seed (off)
    bool  chorus_on;
    float ch_rate, ch_depth, ch_delay, ch_mix;
    bool  reverb_on;
    float rv_size, rv_damp, rv_mix;
    // ⚠ 2026-12-30: second EQ peak `eq.mid2: [freq, gain, q]`; mid2_f 0 = not specified (flat seed).
    float mid2_f, mid2_g, mid2_q;
} Preset;

int         dsp_chain_preset_count(void);
const char *dsp_chain_preset_name(int idx);
const char *dsp_chain_preset_ir(int idx);              // "" if none
int         dsp_chain_preset_kind(int idx);            // tt_kind_t
const Preset *dsp_chain_preset(int idx);               // NULL out of range
int         dsp_chain_find_preset(const char *name);   // -1 if not found
bool        dsp_chain_preset_fits(int ch, int idx);    // can channel `ch` run preset `idx`?

// Apply preset idx to channel ch (sets kind + every stage's params/enables, marks them dirty).
// Returns 0 on success, -1 bad index, -2 kind not allowed on that channel (voice/ref/off on CH A).
// The host then resolves dsp_chain_preset_ir(idx) for that channel's convolver.
int         dsp_chain_load_preset(int ch, int idx);
// Switch CH B to the `off` kind without a preset (power-on state; no b.preset on the card). No-op on A.
void        dsp_chain_set_off(int ch);

// Replace the active preset list (e.g. from the SD card). `arr` must stay valid for the program's
// life. n<=0 restores the built-in table.
void          dsp_chain_install_presets(const Preset *arr, int n);
const Preset *dsp_chain_default_preset(void);          // seed for partially-specified SD presets

// The ACTIVE stage list of channel ch (depends on its kind) — for the menu, dump and the studio.
int    dsp_chain_stage_count(int ch);
Stage *dsp_chain_stage(int ch, int i);
Stage *dsp_chain_find_stage(int ch, const char *name);   // active stages only; NULL if absent
Param *dsp_chain_find_param(Stage *s, const char *name);

// Parse + apply one CHANNEL-PREFIXED command line. Returns true if recognised (replies via printf):
//   "a.<stage>.<param> <v>"  set (clamped)       "a.<stage>.<param>"  show
//   "a.<stage> on|off"       enable / disable    "a.dump"             that channel's stages
//   "bypass on|off"          global (both)       "dump"               both channels
//   "help"
bool dsp_chain_command(const char *line);

#endif // TT_DSP_CHAIN_H
