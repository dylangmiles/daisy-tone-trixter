// audio/dsp_chain.cpp — see dsp_chain.h for the design rationale.
//
// ⚠ PER-CHANNEL since 2026-12-07. The stage IMPLEMENTATIONS (eq, xfmr, comp, chorus, reverb, out) are
// shared code; every channel (s_ch[CH_A], s_ch[CH_B]) owns its own Param arrays + state, seeded from the
// const k_*_seed tables below. A channel's KIND picks which of its stages are in the active list.
//
// Coefficients recompute only when a param changes (dirty flag), and filter/comp state is preserved
// across recompute so a knob can be swept while playing without clicks.

#include "audio/dsp_chain.h"
#include "audio/biquad.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

volatile bool g_dsp_bypass = false;

static float g_fs = 48000.0f;

#define TT_PI 3.14159265358979f

const char *dsp_chain_kind_name(int kind) {
    return kind == KIND_VOICE ? "voice" : kind == KIND_REF ? "ref" : kind == KIND_OFF ? "off" : "inst";
}
char dsp_chain_ch_letter(int ch) { return ch == CH_B ? 'b' : 'a'; }

// ---------------------------------------------------------------------------
// Stage: 4-band EQ — low shelf, two mid peaks (mid, mid2), high shelf + optional low-cut / high-cut
// ⚠ mid2 added 2026-12-30 (targeting a note's fundamental AND its 3rd harmonic at once, e.g. G3 honk at
// 196 + 588 Hz). Seed gain 0 dB = flat, so presets without `eq.mid2` are unchanged. Both peaks reach
// 40 Hz-8 kHz with Q up to 10 (was mid 200 Hz-4 kHz, Q <= 4 -- couldn't reach a 196 Hz fundamental).
// ---------------------------------------------------------------------------
// Butterworth Q for the cuts. Off at the extreme of their range (hp_freq ≤ 25 Hz, lp_freq ≥ 19 kHz).
enum { EQ_LO_F, EQ_LO_G, EQ_MID_F, EQ_MID_G, EQ_MID_Q, EQ_MID2_F, EQ_MID2_G, EQ_MID2_Q, EQ_HI_F, EQ_HI_G, EQ_HP_F, EQ_LP_F, EQ_N };

static const Param k_eq_seed[EQ_N] = {   // voiced for warm open-G acoustic slide (K&K), dialed 2026-06-08
    { "lo_freq",   150.0f,   40.0f,   500.0f,   5.0f, "Hz" },   // +3 dB shelf: body/warmth
    { "lo_gain",     3.0f,  -15.0f,    15.0f,   0.5f, "dB" },
    { "mid_freq",  800.0f,   40.0f,  8000.0f,  10.0f, "Hz" },   // -3 dB scoop: de-honk, vocal mids
    { "mid_gain",   -3.0f,  -15.0f,    15.0f,   0.5f, "dB" },
    { "mid_q",       1.0f,    0.3f,    10.0f,   0.1f, "Q"  },
    { "mid2_freq", 600.0f,   40.0f,  8000.0f,  10.0f, "Hz" },   // second peak, flat (0 dB) unless a preset sets it
    { "mid2_gain",   0.0f,  -15.0f,    15.0f,   0.5f, "dB" },
    { "mid2_q",      2.0f,    0.3f,    10.0f,   0.1f, "Q"  },
    { "hi_freq",  1500.0f, 1500.0f, 12000.0f,  50.0f, "Hz" },   // -2 dB shelf: roll off slide scrape
    { "hi_gain",    -2.0f,  -15.0f,    15.0f,   0.5f, "dB" },
    { "hp_freq",    20.0f,   20.0f,   400.0f,   5.0f, "Hz" },   // low-cut (rumble/boom/plosives); 20 = off
    { "lp_freq", 20000.0f, 2000.0f, 20000.0f, 100.0f, "Hz" },   // high-cut (fizz/scrape); 20k = off
};

typedef struct { Biquad lo, mid, mid2, hi, hp, lp; bool hp_on, lp_on; } EqState;

static void eq_recompute(Stage *s, float fs) {
    EqState *st = (EqState *)s->state;
    const Param *p = s->params;
    // Preserve filter memory across retune so live knob sweeps don't click.
    float lz1 = st->lo.z1,  lz2 = st->lo.z2;
    float mz1 = st->mid.z1, mz2 = st->mid.z2;
    float nz1 = st->mid2.z1, nz2 = st->mid2.z2;
    float hz1 = st->hi.z1,  hz2 = st->hi.z2;
    float pz1 = st->hp.z1,  pz2 = st->hp.z2;
    float qz1 = st->lp.z1,  qz2 = st->lp.z2;
    biquad_lowshelf (&st->lo,  fs, p[EQ_LO_F].value,  0.707f,           p[EQ_LO_G].value);
    biquad_peaking  (&st->mid, fs, p[EQ_MID_F].value, p[EQ_MID_Q].value, p[EQ_MID_G].value);
    biquad_peaking  (&st->mid2, fs, p[EQ_MID2_F].value, p[EQ_MID2_Q].value, p[EQ_MID2_G].value);
    biquad_highshelf(&st->hi,  fs, p[EQ_HI_F].value,  0.707f,           p[EQ_HI_G].value);
    st->hp_on = p[EQ_HP_F].value > 25.0f;
    st->lp_on = p[EQ_LP_F].value < 19000.0f;
    if (st->hp_on) biquad_highpass(&st->hp, fs, p[EQ_HP_F].value, 0.707f);
    if (st->lp_on) biquad_lowpass (&st->lp, fs, p[EQ_LP_F].value, 0.707f);
    st->lo.z1 = lz1;  st->lo.z2 = lz2;
    st->mid.z1 = mz1; st->mid.z2 = mz2;
    st->mid2.z1 = nz1; st->mid2.z2 = nz2;
    st->hi.z1 = hz1;  st->hi.z2 = hz2;
    st->hp.z1 = pz1;  st->hp.z2 = pz2;
    st->lp.z1 = qz1;  st->lp.z2 = qz2;
}

static void eq_process(Stage *s, float *buf, int n) {
    EqState *st = (EqState *)s->state;
    for (int i = 0; i < n; i++) {
        float x = buf[i];
        if (st->hp_on) x = biquad_process(&st->hp, x);   // low-cut first (kill rumble before the rest)
        x = biquad_process(&st->lo,  x);
        x = biquad_process(&st->mid, x);
        x = biquad_process(&st->mid2, x);                 // flat at 0 dB; always run (no click on enable)
        x = biquad_process(&st->hi,  x);
        if (st->lp_on) x = biquad_process(&st->lp, x);    // high-cut last
        buf[i] = x;
    }
}

// ---------------------------------------------------------------------------
// Stage: Dynamics — feed-forward peak compressor (comp / limiter / sustain)
// ---------------------------------------------------------------------------
enum { CP_THRESH, CP_RATIO, CP_ATT, CP_REL, CP_MAKEUP, CP_N };

static const Param k_cp_seed[CP_N] = {   // defaults tuned for acoustic bottleneck slide (K&K)
    { "thresh",  -16.0f, -60.0f,    0.0f,  1.0f, "dB" },
    { "ratio",     3.5f,   1.0f,   20.0f,  0.5f, ":1" },
    { "attack",   22.0f,   1.0f,  100.0f,  1.0f, "ms" },
    { "release", 300.0f,  10.0f, 1000.0f, 10.0f, "ms" },
    { "makeup",    6.0f, -12.0f,   24.0f,  0.5f, "dB" },
};

typedef struct {
    float env;          // detector envelope (preserved across recompute)
    float gain;         // current gain factor (held between control-rate updates)
    float att, rel;     // one-pole coeffs
    float thr_lin;      // threshold, linear
    float slope;        // 1/ratio - 1  (<= 0)
    float makeup_lin;
    float gr_avg;       // running-average applied gain (~0.7 s) for auto-makeup; 1.0 = no reduction
    float auto_a;       // smoothing coeff for gr_avg
    bool  autom;        // auto-makeup (preset comp.auto): lift by 1/gr_avg instead of the fixed makeup
    // Meters: OLED pair + an independent HOST (studio) pair, each read-and-reset by its own reader.
    float gr_peak, in_peak, gr_host, in_host;
} CompState;
#define CP_GR_FLOOR 0.1f   // clamp gr_avg so auto-makeup caps at +20 dB

// Gain recomputed every CP_CTRL samples: the envelope moves on ms time constants, so ~6 kHz control
// rate is inaudible and avoids a per-sample powf (which blew the block budget on the Pico).
#define CP_CTRL 8

static void comp_recompute(Stage *s, float fs) {
    CompState *st = (CompState *)s->state;
    const Param *p = s->params;
    st->att        = expf(-1.0f / (fs * p[CP_ATT].value * 0.001f));
    st->rel        = expf(-1.0f / (fs * p[CP_REL].value * 0.001f));
    st->thr_lin    = powf(10.0f, p[CP_THRESH].value / 20.0f);
    st->slope      = (1.0f / p[CP_RATIO].value) - 1.0f;
    st->makeup_lin = powf(10.0f, p[CP_MAKEUP].value / 20.0f);
    st->auto_a     = 1.0f - expf(-(float)CP_CTRL / (fs * 0.7f));
    if (st->gr_avg < 1e-3f) st->gr_avg = 1.0f;
}

static void comp_process(Stage *s, float *buf, int n) {
    CompState *st = (CompState *)s->state;
    float env   = st->env;
    float gain  = st->gain;
    float grv   = st->gr_avg;
    const float thr    = st->thr_lin;
    const float slope  = st->slope;
    const float makeup = st->makeup_lin;
    const bool  autom  = st->autom;
    const float aa     = st->auto_a;
    float in_pk = 0.0f, gr_min = 1.0f;
    float mk = autom ? (1.0f / (grv < CP_GR_FLOOR ? CP_GR_FLOOR : grv)) : makeup;
    for (int i = 0; i < n; i++) {
        float x = buf[i];
        float a = fabsf(x);
        if (a > in_pk) in_pk = a;
        if (a > env) env = st->att * env + (1.0f - st->att) * a;
        else         env = st->rel * env + (1.0f - st->rel) * a;
        if ((i & (CP_CTRL - 1)) == 0) {
            gain = (env > thr && env > 1e-9f) ? powf(env / thr, slope) : 1.0f;
            if (gain < gr_min) gr_min = gain;
            grv += (gain - grv) * aa;
            if (autom) mk = 1.0f / (grv < CP_GR_FLOOR ? CP_GR_FLOOR : grv);
        }
        buf[i] = x * gain * mk;
    }
    st->env    = env;
    st->gain   = gain;
    st->gr_avg = grv;
    if (in_pk > st->in_peak) st->in_peak = in_pk;
    if (in_pk > st->in_host) st->in_host = in_pk;
    if (gr_min < st->gr_peak) st->gr_peak = gr_min;
    if (gr_min < st->gr_host) st->gr_host = gr_min;
}

// ---------------------------------------------------------------------------
// Stage: Neve-style transformer saturation (xfmr) — thickness and warmth (inst only)
//   lo = lowshelf(x, 200 Hz, +tilt); y = tanh(lo*drive + bias) - tanh(bias);
//   y = lowshelf(y, 200 Hz, -tilt) / gcomp; y = highshelf(y, hf); y = dcblock(y); out = mix*y + (1-mix)*x
//   gcomp = drive*(1 - tanh(bias)^2) keeps unity at low level. ⚠ No oversampling; drive capped 12 dB.
//   Brief: private/docs/daisy_slide_high_e_brief_2026-10-17.md. ⚠ Default mix 0 = neutral.
// ---------------------------------------------------------------------------
enum { XF_DRIVE, XF_TILT, XF_BIAS, XF_HF_F, XF_HF_G, XF_MIX, XF_N };

static const Param k_xf_seed[XF_N] = {
    { "drive",      6.0f,    0.0f,    12.0f,   0.5f, "dB" },
    { "tilt",       4.0f,    0.0f,    12.0f,   0.5f, "dB" },
    { "bias",       0.1f,    0.0f,     0.5f,  0.02f, "x"  },
    { "hf_freq",10000.0f, 2000.0f, 16000.0f, 100.0f, "Hz" },
    { "hf_gain",   -1.5f,   -6.0f,     0.0f,   0.5f, "dB" },
    { "mix",        0.0f,    0.0f,     1.0f,  0.05f, "x"  },
};

typedef struct {
    Biquad pre, de, hf;
    float  drive_lin, bias, tanh_bias, inv_gcomp, mix;
    float  dc_r, dc_x1, dc_y1;
} XfmrState;

static void xfmr_recompute(Stage *s, float fs) {
    XfmrState *st = (XfmrState *)s->state;
    const Param *p = s->params;
    float pz1 = st->pre.z1, pz2 = st->pre.z2;
    float dz1 = st->de.z1,  dz2 = st->de.z2;
    float hz1 = st->hf.z1,  hz2 = st->hf.z2;
    biquad_lowshelf (&st->pre, fs, 200.0f,            0.707f,  p[XF_TILT].value);
    biquad_lowshelf (&st->de,  fs, 200.0f,            0.707f, -p[XF_TILT].value);
    biquad_highshelf(&st->hf,  fs, p[XF_HF_F].value,  0.707f,  p[XF_HF_G].value);
    st->pre.z1 = pz1; st->pre.z2 = pz2;
    st->de.z1  = dz1; st->de.z2  = dz2;
    st->hf.z1  = hz1; st->hf.z2  = hz2;
    st->drive_lin = powf(10.0f, p[XF_DRIVE].value / 20.0f);
    st->bias      = p[XF_BIAS].value;
    st->tanh_bias = tanhf(st->bias);
    float gcomp   = st->drive_lin * (1.0f - st->tanh_bias * st->tanh_bias);
    st->inv_gcomp = (gcomp > 1e-6f) ? (1.0f / gcomp) : 1.0f;
    st->mix       = p[XF_MIX].value;
    st->dc_r      = 1.0f - (2.0f * TT_PI * 10.0f / fs);
}

static void xfmr_process(Stage *s, float *buf, int n) {
    XfmrState *st = (XfmrState *)s->state;
    const float mix = st->mix;
    if (mix <= 0.0f) return;
    const float drive = st->drive_lin, bias = st->bias, tb = st->tanh_bias;
    const float invg = st->inv_gcomp, r = st->dc_r;
    float x1 = st->dc_x1, y1 = st->dc_y1;
    for (int i = 0; i < n; i++) {
        float dry = buf[i];
        float lo  = biquad_process(&st->pre, dry);
        float y   = tanhf(lo * drive + bias) - tb;
        y         = biquad_process(&st->de, y) * invg;
        y         = biquad_process(&st->hf, y);
        float o   = y - x1 + r * y1;
        x1 = y; y1 = o;
        buf[i] = mix * o + (1.0f - mix) * dry;
    }
    st->dc_x1 = x1; st->dc_y1 = y1;
}

// ---------------------------------------------------------------------------
// Stage: Chorus (voice) — two modulated taps on one delay line, LFOs 180° apart, summed.
//   out = (1-mix)*x + mix*0.5*(tap0 + tap1). Delay line 2048 samples (42.7 ms) from the heap.
// ---------------------------------------------------------------------------
enum { CH_RATE, CH_DEPTH, CH_DELAY, CH_MIX, CH_N };

static const Param k_ch_seed[CH_N] = {
    { "rate",   0.8f, 0.05f,  5.0f, 0.05f, "Hz" },
    { "depth",  2.5f,  0.0f,  8.0f,  0.1f, "ms" },   // LFO swing around the base delay
    { "delay", 12.0f,  5.0f, 30.0f,  0.5f, "ms" },   // base delay
    { "mix",   0.35f,  0.0f,  1.0f, 0.05f, "x"  },
};

#define CHORUS_LEN 2048   // power of two; ≥ (30 + 8) ms at 48 kHz
typedef struct {
    float   *line;        // NULL = allocation failed -> stage passes through
    unsigned w;
    float    phase, inc;  // LFO phase [0,1) and per-sample increment
    float    base, depth, mix;   // in samples / samples / 0..1
} ChorusState;

// Cheap sine for an LFO: phase [0,1) -> [-1,1]. Parabolic, max error ~0.06 — inaudible on modulation.
static inline float lfo_sin(float ph) {
    float x = ph * 2.0f - 1.0f;                 // [-1,1) ~ [-pi,pi)
    return 4.0f * x * (1.0f - fabsf(x));         // ≈ sin(pi*x)
}

static void chorus_recompute(Stage *s, float fs) {
    ChorusState *st = (ChorusState *)s->state;
    const Param *p = s->params;
    st->inc   = p[CH_RATE].value / fs;
    st->base  = p[CH_DELAY].value * 0.001f * fs;
    st->depth = p[CH_DEPTH].value * 0.001f * fs;
    st->mix   = p[CH_MIX].value;
}

static inline float chorus_tap(const float *line, unsigned w, float d) {
    float    rp = (float)w - d;
    while (rp < 0.0f) rp += (float)CHORUS_LEN;
    unsigned i0 = (unsigned)rp;
    float    fr = rp - (float)i0;
    float    a  = line[i0 & (CHORUS_LEN - 1)];
    float    b  = line[(i0 + 1) & (CHORUS_LEN - 1)];
    return a + (b - a) * fr;
}

static void chorus_process(Stage *s, float *buf, int n) {
    ChorusState *st = (ChorusState *)s->state;
    if (!st->line || st->mix <= 0.0f) return;
    float *line = st->line;
    unsigned w = st->w;
    float ph = st->phase;
    const float inc = st->inc, base = st->base, depth = st->depth, mix = st->mix;
    for (int i = 0; i < n; i++) {
        float x = buf[i];
        line[w & (CHORUS_LEN - 1)] = x;
        float ph2 = ph + 0.5f; if (ph2 >= 1.0f) ph2 -= 1.0f;
        float d0 = base + depth * (0.5f + 0.5f * lfo_sin(ph));
        float d1 = base + depth * (0.5f + 0.5f * lfo_sin(ph2));
        float wet = 0.5f * (chorus_tap(line, w, d0) + chorus_tap(line, w, d1));
        buf[i] = (1.0f - mix) * x + mix * wet;
        w++;
        ph += inc; if (ph >= 1.0f) ph -= 1.0f;
    }
    st->w = w & (CHORUS_LEN - 1);
    st->phase = ph;
}

// ---------------------------------------------------------------------------
// Stage: Reverb (voice) — Schroeder/Moorer "Freeverb" topology, mono: 8 damped feedback combs in
// parallel -> 4 series allpasses. Jezar's public-domain tunings, rescaled 44.1 -> 48 kHz.
//   out = x + mix * wet   (dry level untouched -- a send, the way a vocal reverb is dialled)
// Lines total ~13.3 k floats (53 KB) from the heap (D2 SRAM) -- NOT DTCM (88% full), NOT SDRAM (random
// access per sample would miss the cache constantly).
// ---------------------------------------------------------------------------
enum { RV_SIZE, RV_DAMP, RV_MIX, RV_N };

static const Param k_rv_seed[RV_N] = {
    { "size",  0.55f, 0.0f, 1.0f, 0.05f, "x" },   // room size -> comb feedback 0.70..0.98
    { "damp",  0.45f, 0.0f, 1.0f, 0.05f, "x" },   // HF damping in the tail
    { "mix",   0.25f, 0.0f, 1.0f, 0.05f, "x" },   // wet send level
};

#define RV_NCOMB 8
#define RV_NAP   4
static const int k_rv_comb44[RV_NCOMB] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
static const int k_rv_ap44[RV_NAP]     = { 556, 441, 341, 225 };

typedef struct {
    float *comb[RV_NCOMB]; int comb_len[RV_NCOMB]; int comb_i[RV_NCOMB]; float comb_f[RV_NCOMB];
    float *ap[RV_NAP];     int ap_len[RV_NAP];     int ap_i[RV_NAP];
    float  fb, damp, mix;
    bool   ok;            // false = allocation failed -> stage passes through
} ReverbState;

static void reverb_recompute(Stage *s, float fs) {
    (void)fs;
    ReverbState *st = (ReverbState *)s->state;
    const Param *p = s->params;
    st->fb   = 0.70f + 0.28f * p[RV_SIZE].value;
    st->damp = 0.40f * p[RV_DAMP].value;
    st->mix  = p[RV_MIX].value;
}

static void reverb_process(Stage *s, float *buf, int n) {
    ReverbState *st = (ReverbState *)s->state;
    if (!st->ok || st->mix <= 0.0f) return;
    const float fb = st->fb, d1 = st->damp, d2 = 1.0f - st->damp, mix = st->mix;
    for (int i = 0; i < n; i++) {
        const float x  = buf[i];
        const float in = x * 0.015f;               // Freeverb fixed input gain
        float acc = 0.0f;
        for (int c = 0; c < RV_NCOMB; c++) {
            float *cb = st->comb[c];
            int    k  = st->comb_i[c];
            float  o  = cb[k];
            st->comb_f[c] = o * d2 + st->comb_f[c] * d1;
            cb[k] = in + st->comb_f[c] * fb;
            if (++k >= st->comb_len[c]) k = 0;
            st->comb_i[c] = k;
            acc += o;
        }
        for (int a = 0; a < RV_NAP; a++) {
            float *ab = st->ap[a];
            int    k  = st->ap_i[a];
            float  bo = ab[k];
            ab[k] = acc + bo * 0.5f;
            acc   = bo - acc;
            if (++k >= st->ap_len[a]) k = 0;
            st->ap_i[a] = k;
        }
        buf[i] = x + mix * 3.0f * acc;             // Freeverb wet scale 3
    }
    // Denormal guard: the damping filter state decays toward zero in silence.
    for (int c = 0; c < RV_NCOMB; c++)
        if (fabsf(st->comb_f[c]) < 1e-20f) st->comb_f[c] = 0.0f;
}

static bool reverb_alloc(ReverbState *st, float fs) {
    const float k = fs / 44100.0f;
    for (int c = 0; c < RV_NCOMB; c++) {
        st->comb_len[c] = (int)(k_rv_comb44[c] * k);
        st->comb[c] = (float *)calloc((size_t)st->comb_len[c], sizeof(float));
        if (!st->comb[c]) return false;
    }
    for (int a = 0; a < RV_NAP; a++) {
        st->ap_len[a] = (int)(k_rv_ap44[a] * k);
        st->ap[a] = (float *)calloc((size_t)st->ap_len[a], sizeof(float));
        if (!st->ap[a]) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Stage: Output level
// ---------------------------------------------------------------------------
enum { OUT_LEVEL, OUT_N };
static const Param k_out_seed[OUT_N] = {
    { "level", 1.0f, 0.0f, 2.0f, 0.05f, "x" },   // up to +6 dB
};
typedef struct { float lin; } OutState;
static void out_recompute(Stage *s, float fs) {
    (void)fs;
    ((OutState *)s->state)->lin = s->params[OUT_LEVEL].value;
}
static void out_process(Stage *s, float *buf, int n) {
    float lin = ((OutState *)s->state)->lin;
    for (int i = 0; i < n; i++) buf[i] *= lin;
}

// ---------------------------------------------------------------------------
// Stage: Input trim / mic gain. ⚠ in_process is a NO-OP: the HOST applies dsp_chain_in_gain() BEFORE
// the IR (signal order input -> in -> IR -> eq ...). The stage exists for metadata (dump/menu/command).
// Range 0..16 (+24 dB) since 2026-12-07 -- on CH B it is the mic gain after the INA163's fixed ~+30 dB.
// ---------------------------------------------------------------------------
enum { IN_LEVEL, IN_N };
static const Param k_in_seed[IN_N] = {
    { "level", 1.0f, 0.0f, 16.0f, 0.05f, "x" },
};
typedef struct { float lin; } InState;
static void in_recompute(Stage *s, float fs) {
    (void)fs;
    ((InState *)s->state)->lin = s->params[IN_LEVEL].value;
}
static void in_process(Stage *s, float *buf, int n) { (void)s; (void)buf; (void)n; }

// ---------------------------------------------------------------------------
// Channel = one set of stage instances + its active list
// ---------------------------------------------------------------------------
typedef struct {
    int   ch, kind;
    bool  ir_on;          // host-driven IR flag (a real IR selected)
    volatile float byp;   // bypass make-up
    Param in_p[IN_N], eq_p[EQ_N], xf_p[XF_N], cp_p[CP_N], ch_p[CH_N], rv_p[RV_N], out_p[OUT_N];
    InState in_st; EqState eq_st; XfmrState xf_st; CompState cp_st; ChorusState ch_st; ReverbState rv_st;
    OutState out_st;
    Stage in, eq, xfmr, comp, chorus, reverb, out;
    Stage *list[8];
    int    n;             // active stage count
} Chain;

static Chain s_ch[TT_N_CH];

static inline Chain *chan(int ch) { return &s_ch[(ch == CH_B) ? CH_B : CH_A]; }

static void stage_set(Stage *s, const char *name, bool en, Param *p, int np,
                      void (*rc)(Stage *, float), void (*pr)(Stage *, float *, int), void *st) {
    s->name = name; s->enabled = en; s->params = p; s->n_params = np; s->dirty = true;
    s->recompute = rc; s->process = pr; s->state = st;
}

// Rebuild the active stage list for the channel's kind.
static void chain_relist(Chain *c) {
    c->n = 0;
    if (c->kind == KIND_INST) {
        c->list[c->n++] = &c->in;   c->list[c->n++] = &c->eq;   c->list[c->n++] = &c->xfmr;
        c->list[c->n++] = &c->comp; c->list[c->n++] = &c->out;
    } else if (c->kind == KIND_VOICE) {
        c->list[c->n++] = &c->in;     c->list[c->n++] = &c->eq;     c->list[c->n++] = &c->comp;
        c->list[c->n++] = &c->chorus; c->list[c->n++] = &c->reverb; c->list[c->n++] = &c->out;
    } else if (c->kind == KIND_REF) {
        c->list[c->n++] = &c->in;                      // level only -- the reference stays unprocessed
    }
    // KIND_OFF: no stages (the host skips the channel entirely).
}

static void chain_seed(Chain *c) {
    memcpy(c->in_p,  k_in_seed,  sizeof k_in_seed);
    memcpy(c->eq_p,  k_eq_seed,  sizeof k_eq_seed);
    memcpy(c->xf_p,  k_xf_seed,  sizeof k_xf_seed);
    memcpy(c->cp_p,  k_cp_seed,  sizeof k_cp_seed);
    memcpy(c->ch_p,  k_ch_seed,  sizeof k_ch_seed);
    memcpy(c->rv_p,  k_rv_seed,  sizeof k_rv_seed);
    memcpy(c->out_p, k_out_seed, sizeof k_out_seed);
}

static void chain_build(Chain *c, int ch, float fs) {
    float    *cline = c->ch_st.line;               // keep heap buffers across a rebuild
    ReverbState rv  = c->rv_st;
    memset(c, 0, sizeof *c);
    c->ch = ch; c->kind = (ch == CH_B) ? KIND_OFF : KIND_INST; c->byp = 1.0f;   // CH B powers up OFF
    chain_seed(c);
    stage_set(&c->in,     "in",     true,  c->in_p,  IN_N,  in_recompute,     in_process,     &c->in_st);
    stage_set(&c->eq,     "eq",     false, c->eq_p,  EQ_N,  eq_recompute,     eq_process,     &c->eq_st);
    stage_set(&c->xfmr,   "xfmr",   false, c->xf_p,  XF_N,  xfmr_recompute,   xfmr_process,   &c->xf_st);
    stage_set(&c->comp,   "comp",   false, c->cp_p,  CP_N,  comp_recompute,   comp_process,   &c->cp_st);
    stage_set(&c->chorus, "chorus", false, c->ch_p,  CH_N,  chorus_recompute, chorus_process, &c->ch_st);
    stage_set(&c->reverb, "reverb", false, c->rv_p,  RV_N,  reverb_recompute, reverb_process, &c->rv_st);
    stage_set(&c->out,    "out",    true,  c->out_p, OUT_N, out_recompute,    out_process,    &c->out_st);
    c->cp_st.gain = 1.0f; c->cp_st.gr_peak = c->cp_st.gr_host = 1.0f;
    // Voice delay lines: CH B only (CH A never runs a voice preset). Allocated once, from the heap.
    if (ch == CH_B) {
        c->ch_st.line = cline ? cline : (float *)calloc(CHORUS_LEN, sizeof(float));
        if (rv.ok) c->rv_st = rv;
        else       c->rv_st.ok = reverb_alloc(&c->rv_st, fs);
        if (!c->ch_st.line || !c->rv_st.ok)
            printf("!! CH B voice FX: out of heap -- chorus/reverb will pass through\n");
    }
    Stage *all[] = { &c->in, &c->eq, &c->xfmr, &c->comp, &c->chorus, &c->reverb, &c->out };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) { all[i]->recompute(all[i], fs); all[i]->dirty = false; }
    chain_relist(c);
}

void dsp_chain_init(float fs) {
    g_fs = fs;
    for (int ch = 0; ch < TT_N_CH; ch++) chain_build(&s_ch[ch], ch, fs);
}

int dsp_chain_kind(int ch) { return chan(ch)->kind; }

int    dsp_chain_stage_count(int ch) { return chan(ch)->n; }
Stage *dsp_chain_stage(int ch, int i) { Chain *c = chan(ch); return (i >= 0 && i < c->n) ? c->list[i] : NULL; }

Stage *dsp_chain_find_stage(int ch, const char *name) {
    Chain *c = chan(ch);
    for (int i = 0; i < c->n; i++)
        if (strcmp(c->list[i]->name, name) == 0) return c->list[i];
    return NULL;
}

Param *dsp_chain_find_param(Stage *s, const char *name) {
    if (!s) return NULL;
    for (int i = 0; i < s->n_params; i++)
        if (strcmp(s->params[i].name, name) == 0) return &s->params[i];
    return NULL;
}

bool dsp_chain_ir_enabled(int ch) {
    Chain *c = chan(ch);
    return c->kind == KIND_INST && c->ir_on && !g_dsp_bypass;
}
void dsp_chain_set_ir_enabled(int ch, bool on) { chan(ch)->ir_on = on; }
bool dsp_chain_ir_on(int ch)                   { return chan(ch)->ir_on; }

float dsp_chain_in_gain(int ch) {
    Chain *c = chan(ch);
    if (!c->in.enabled || c->kind == KIND_OFF) return 1.0f;
    if (g_dsp_bypass && c->kind != KIND_REF) return 1.0f;
    return c->in_p[IN_LEVEL].value;
}

void dsp_chain_set_comp_auto(int ch, bool on) { chan(ch)->cp_st.autom = on; }
bool dsp_chain_comp_auto(int ch)              { return chan(ch)->cp_st.autom; }

static float gr_db(float *g) {
    float v = *g; *g = 1.0f;
    if (v >= 1.0f) return 0.0f;
    if (v < 1e-6f) v = 1e-6f;
    return 20.0f * log10f(v);
}
static float pk_db(float *p) {
    float v = *p; *p = 0.0f;
    if (v < 1e-6f) return -120.0f;
    return 20.0f * log10f(v);
}
float dsp_chain_comp_gr_db(int ch)      { return gr_db(&chan(ch)->cp_st.gr_peak); }
float dsp_chain_comp_in_db(int ch)      { return pk_db(&chan(ch)->cp_st.in_peak); }
float dsp_chain_comp_gr_peek(int ch)    { return chan(ch)->cp_st.gr_peak; }
float dsp_chain_comp_gr_db_host(int ch) { return gr_db(&chan(ch)->cp_st.gr_host); }
float dsp_chain_comp_in_db_host(int ch) { return pk_db(&chan(ch)->cp_st.in_host); }

void dsp_chain_set_byp_level(int ch, float g) {
    if (g < 0.f) g = 0.f;
    if (g > 8.f) g = 8.f;
    chan(ch)->byp = g;
}
float dsp_chain_byp_level(int ch) { return chan(ch)->byp; }

void dsp_chain_process(int ch, float *buf, int n) {
    Chain *c = chan(ch);
    // ⚠ Bypass (both channels): the dry path and optionally a make-up gain -- nothing else. Returning
    // early keeps "no stage runs in bypass" literally true (the OUT stage used to stay on: bypass was
    // LOUDER than engaged, 2026-09-07). Bypass is TRUE UNITY unless byp.level says otherwise.
    if (g_dsp_bypass) {
        const float g = c->byp;
        if (g != 1.0f)
            for (int i = 0; i < n; i++) buf[i] *= g;
        return;
    }
    for (int i = 0; i < c->n; i++) {
        Stage *s = c->list[i];
        if (!s->enabled) continue;
        if (s->dirty) { s->recompute(s, g_fs); s->dirty = false; }
        s->process(s, buf, n);
    }
}

// ---------------------------------------------------------------------------
// Presets — shared list; a channel loads one whose kind it can run.
// ---------------------------------------------------------------------------
static const Preset s_builtin[] = {
    // ⚠ BUILT-IN TABLE IS DEFAULT-ONLY (2026-10-18). Voiced presets live ONLY on the SD card
    // (sdcard_template/tonetrix/presets.txt). This entry is the NO-CARD FALLBACK and the inheritance
    // seed a partial SD preset borrows every omitted key from (dsp_chain_default_preset()).
    // "basically bypass": no IR, EQ off, comp OFF (params kept as a sane seed -- attack 1 ms), in/out unity.
    // name       ir    in    eq     cmp    out   in     lo_f lo_g mid_f mid_g mid_q hi_f  hi_g thr  ratio att rel mkup out    pga
    { "default",  NULL, true, false, false, true, 1.00f, 120, 0,   700,  0.0f, 1.0f, 3500, 0.0f, -18, 3.0f, 1,  250, 6,  1.00f, 0 },
};
#define N_BUILTIN ((int)(sizeof(s_builtin) / sizeof(s_builtin[0])))

static const Preset *s_presets = s_builtin;
static int           s_n_presets = N_BUILTIN;

void dsp_chain_install_presets(const Preset *arr, int n) {
    if (arr && n > 0) { s_presets = arr;       s_n_presets = n; }
    else              { s_presets = s_builtin; s_n_presets = N_BUILTIN; }
}

const Preset *dsp_chain_default_preset(void) { return &s_builtin[0]; }

int           dsp_chain_preset_count(void)   { return s_n_presets; }
const Preset *dsp_chain_preset(int idx)      { return (idx >= 0 && idx < s_n_presets) ? &s_presets[idx] : NULL; }
const char   *dsp_chain_preset_name(int idx) { const Preset *p = dsp_chain_preset(idx); return p ? p->name : ""; }
const char   *dsp_chain_preset_ir(int idx)   { const Preset *p = dsp_chain_preset(idx); return (p && p->ir) ? p->ir : ""; }
int           dsp_chain_preset_kind(int idx) { const Preset *p = dsp_chain_preset(idx); return p ? p->kind : KIND_INST; }

bool dsp_chain_preset_fits(int ch, int idx) {
    const Preset *p = dsp_chain_preset(idx);
    if (!p) return false;
    return ch == CH_B || p->kind == KIND_INST;     // CH A runs inst only; CH B runs every kind
}

int dsp_chain_find_preset(const char *name) {
    for (int i = 0; i < s_n_presets; i++)
        if (strcmp(s_presets[i].name, name) == 0) return i;
    return -1;
}

int dsp_chain_load_preset(int ch, int idx) {
    const Preset *p = dsp_chain_preset(idx);
    if (!p) return -1;
    if (!dsp_chain_preset_fits(ch, idx)) return -2;
    Chain *c = chan(ch);
    // Every param returns to its seed first, so nothing leaks from the previous preset; then the
    // preset's own values go on top. (The IR flag is the host's -- set from the IR it resolves.)
    chain_seed(c);
    c->kind = p->kind;
    c->in.enabled = p->in_on;  c->eq.enabled = p->eq_on;
    c->comp.enabled = p->comp_on;  c->out.enabled = p->out_on;
    c->in_p[IN_LEVEL].value  = p->in_level;
    c->eq_p[EQ_LO_F].value   = p->lo_f;  c->eq_p[EQ_LO_G].value  = p->lo_g;
    c->eq_p[EQ_MID_F].value  = p->mid_f; c->eq_p[EQ_MID_G].value = p->mid_g;
    c->eq_p[EQ_MID_Q].value  = p->mid_q;
    if (p->mid2_f > 0.f) {                                   // 0 = not specified = keep the flat seed
        c->eq_p[EQ_MID2_F].value = p->mid2_f; c->eq_p[EQ_MID2_G].value = p->mid2_g;
        if (p->mid2_q > 0.f) c->eq_p[EQ_MID2_Q].value = p->mid2_q;
    }
    c->eq_p[EQ_HI_F].value   = p->hi_f;  c->eq_p[EQ_HI_G].value  = p->hi_g;
    if (p->hp_f > 0.f) c->eq_p[EQ_HP_F].value = p->hp_f;     // 0 = not specified = off (seed 20 Hz)
    if (p->lp_f > 0.f) c->eq_p[EQ_LP_F].value = p->lp_f;
    c->cp_p[CP_THRESH].value = p->thr;   c->cp_p[CP_RATIO].value = p->ratio;
    c->cp_p[CP_ATT].value    = p->att;   c->cp_p[CP_REL].value   = p->rel;
    c->cp_p[CP_MAKEUP].value = p->mkup;
    c->out_p[OUT_LEVEL].value = p->out_level;
    c->cp_st.autom = (p->comp_auto != 0);
    // xfmr / chorus / reverb: zero = "not specified" -> keep the seed, so the stage is off but ready
    // to dial from the menu, and a degenerate value (hf_freq 0) is never written.
    c->xfmr.enabled = p->xfmr_on;
    if (p->xfmr_on || p->xf_mix > 0.f || p->xf_drive > 0.f) {
        c->xf_p[XF_DRIVE].value = p->xf_drive; c->xf_p[XF_TILT].value = p->xf_tilt;
        c->xf_p[XF_BIAS].value  = p->xf_bias;  c->xf_p[XF_HF_F].value = p->xf_hf_f;
        c->xf_p[XF_HF_G].value  = p->xf_hf_g;  c->xf_p[XF_MIX].value  = p->xf_mix;
    }
    c->chorus.enabled = p->chorus_on;
    if (p->ch_rate  > 0.f) c->ch_p[CH_RATE].value  = p->ch_rate;
    if (p->ch_depth > 0.f) c->ch_p[CH_DEPTH].value = p->ch_depth;
    if (p->ch_delay > 0.f) c->ch_p[CH_DELAY].value = p->ch_delay;
    if (p->ch_mix   > 0.f) c->ch_p[CH_MIX].value   = p->ch_mix;
    c->reverb.enabled = p->reverb_on;
    if (p->rv_size > 0.f) c->rv_p[RV_SIZE].value = p->rv_size;
    if (p->rv_damp > 0.f) c->rv_p[RV_DAMP].value = p->rv_damp;
    if (p->rv_mix  > 0.f) c->rv_p[RV_MIX].value  = p->rv_mix;
    // Param ranges: clamp whatever the card said.
    Stage *all[] = { &c->in, &c->eq, &c->xfmr, &c->comp, &c->chorus, &c->reverb, &c->out };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
        for (int j = 0; j < all[i]->n_params; j++) {
            Param *q = &all[i]->params[j];
            if (q->value < q->vmin) q->value = q->vmin;
            if (q->value > q->vmax) q->value = q->vmax;
        }
        all[i]->dirty = true;
    }
    c->byp = (p->byp_level > 0.f) ? (p->byp_level > 8.f ? 8.f : p->byp_level) : 1.0f;
    chain_relist(c);
    return 0;
}

void dsp_chain_set_off(int ch) {
    if (ch != CH_B) return;
    Chain *c = chan(ch);
    c->kind = KIND_OFF; c->ir_on = false; c->byp = 1.0f;
    chain_relist(c);
}

// ---------------------------------------------------------------------------
// Console: channel-prefixed commands
// ---------------------------------------------------------------------------
static void chain_dump(int ch) {
    Chain *c = chan(ch);
    printf("--- CH %c chain: kind=%s  bypass=%s  byp.level=%.2f  comp.auto=%d ---\n",
           ch == CH_B ? 'B' : 'A', dsp_chain_kind_name(c->kind), g_dsp_bypass ? "on" : "off",
           (double)c->byp, c->cp_st.autom ? 1 : 0);
    if (c->n == 0) printf("  (no stages: dry reference, not mixed into MAIN)\n");
    for (int i = 0; i < c->n; i++) {
        Stage *s = c->list[i];
        printf("[%c.%s] %s\n", dsp_chain_ch_letter(ch), s->name, s->enabled ? "on" : "off");
        for (int j = 0; j < s->n_params; j++) {
            Param *p = &s->params[j];
            printf("    %c.%s.%-8s = %8.3g %-3s  [%g..%g]\n", dsp_chain_ch_letter(ch),
                   s->name, p->name, (double)p->value, p->unit, (double)p->vmin, (double)p->vmax);
        }
    }
}

static void chain_help(void) {
    printf("DSP commands (every chain command names its channel, a. or b.):\n"
           "  a.<stage>.<param> <val>   set   (e.g. a.eq.mid_gain 3.5, b.reverb.mix 0.3)\n"
           "  a.<stage>.<param>         show\n"
           "  a.<stage> on|off          enable/disable a stage\n"
           "  a.dump | b.dump | dump    stages + params (dump = both + board)\n"
           "  bypass on|off             BOTH channels dry (each x its byp.level)\n"
           "  stages by kind:  inst  = in eq xfmr comp out (+IR)\n"
           "                   voice = in eq comp chorus reverb out\n"
           "                   ref   = none (dry mic, kept out of MAIN)\n");
}

bool dsp_chain_command(const char *line) {
    char buf[64];
    strncpy(buf, line, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\r' || buf[len - 1] == '\n' || buf[len - 1] == ' '))
        buf[--len] = '\0';
    char *p = buf;
    while (*p == ' ') p++;
    if (*p == '\0') return false;

    char *arg = strchr(p, ' ');
    if (arg) { *arg = '\0'; arg++; while (*arg == ' ') arg++; }

    if (strcmp(p, "help") == 0) { chain_help(); return true; }
    if (strcmp(p, "dump") == 0) { chain_dump(CH_A); chain_dump(CH_B); return true; }
    if (strcmp(p, "bypass") == 0) {
        if (arg) g_dsp_bypass = (strcmp(arg, "on") == 0);
        printf("bypass=%s (both channels)\n", g_dsp_bypass ? "on" : "off");
        return true;
    }

    // Channel prefix.
    int ch;
    if      ((p[0] == 'a' || p[0] == 'A') && p[1] == '.') ch = CH_A;
    else if ((p[0] == 'b' || p[0] == 'B') && p[1] == '.') ch = CH_B;
    else return false;
    const char cl = dsp_chain_ch_letter(ch);
    p += 2;

    if (strcmp(p, "dump") == 0) { chain_dump(ch); return true; }

    char *dot = strchr(p, '.');
    if (dot) {
        *dot = '\0';
        const char *sname = p, *pname = dot + 1;
        Stage *s = dsp_chain_find_stage(ch, sname);
        if (!s) { printf("? CH %c (%s) has no stage '%s'\n", cl - 32, dsp_chain_kind_name(chan(ch)->kind), sname); return true; }
        Param *pr = dsp_chain_find_param(s, pname);
        if (!pr) { printf("? no param '%c.%s.%s'\n", cl, sname, pname); return true; }
        if (arg) {
            float v = strtof(arg, NULL);
            if (v < pr->vmin) v = pr->vmin;
            if (v > pr->vmax) v = pr->vmax;
            pr->value = v;
            s->dirty = true;
        }
        printf("%c.%s.%s=%.3g %s\n", cl, sname, pname, (double)pr->value, pr->unit);
        return true;
    }

    // Bare stage token -> enable/disable. ONLY on/off, so a malformed command can't disable a stage.
    Stage *s = dsp_chain_find_stage(ch, p);
    if (!s) return false;
    if (arg) {
        if (strcmp(arg, "on") == 0)       s->enabled = true;
        else if (strcmp(arg, "off") == 0) s->enabled = false;
        else { printf("? '%c.%s' takes on|off (got '%s') -- to set a param use '%c.%s.<param> <val>'\n",
                      cl, p, arg, cl, p); return true; }
    }
    printf("%c.%s=%s\n", cl, p, s->enabled ? "on" : "off");
    return true;
}
