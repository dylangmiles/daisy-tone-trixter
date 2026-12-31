#!/usr/bin/env python3
"""gen_backing_loops.py -- synthesise drum backing loops for the SD card.

Writes seamless mono 16-bit WAVs to sdcard_template/tonetrix/backing/.

Everything is synthesised from damped sines and shaped noise -- no samples, no
licensing to inherit, and the grooves are editable as data (see STYLES).
Deterministic: the humanisation RNG is seeded per style, so re-running produces
byte-identical files.

Stdlib only, on purpose -- this runs without a venv.

Format: 48 kHz mono 16-bit PCM. 48 kHz because the engine runs at 96 kHz, so
playback is an exact 2x upsample; mono because wav_load_mono_f32() downmixes
anyway; 16-bit to keep the SD reads small (96 kB/s streamed).

  python3 tools/gen_backing_loops.py            # all styles
  python3 tools/gen_backing_loops.py rock       # one style
  python3 tools/gen_backing_loops.py rock --bpm 132 --bars 8
"""
import argparse, math, os, random, struct, sys, wave
from array import array

SR = 48000
OUT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                       "..", "sdcard_template", "tonetrix", "backing")
PEAK_DBFS = -6.0          # leave headroom; the loop is summed with the guitar

# Beat 1 of every bar is boosted by this factor so the downbeat is unmistakable to play
# to. Applied at render time rather than baked into each pattern, so it stays uniform
# across styles and is one number to change. Everything is peak-normalised afterwards,
# so the accent lifts the "1" relative to the rest rather than raising the whole loop.
# Beat 1 is marked two ways. The PING is the one you actually hear: a short
# inharmonic bell, deliberately NOT a kit voice, so the "1" differs in TIMBRE and not
# just in level -- a few dB of accent is easy to lose once a guitar is on top of it.
# The accent is kept small as reinforcement.
DOWNBEAT_ACCENT = 1.12
PING_LEVEL      = 0.55    # 0 = no ping, marker is the accent alone

# ---------------------------------------------------------------- primitives

def _lp(buf, cutoff):
    """One-pole low-pass, in place."""
    a = 1.0 - math.exp(-2.0 * math.pi * cutoff / SR)
    y = 0.0
    for i, x in enumerate(buf):
        y += a * (x - y)
        buf[i] = y

def _hp(buf, cutoff):
    """One-pole high-pass, in place (x - lowpass(x))."""
    a = 1.0 - math.exp(-2.0 * math.pi * cutoff / SR)
    y = 0.0
    for i, x in enumerate(buf):
        y += a * (x - y)
        buf[i] = x - y

def _noise(n, rng):
    return array('f', [rng.uniform(-1.0, 1.0) for _ in range(n)])

def _env(n, attack, decay):
    """Exponential decay with a short linear attack, as a list of gains."""
    at = max(1, int(attack * SR))
    out = array('f', bytes(4 * n))
    for i in range(n):
        a = i / at if i < at else 1.0
        out[i] = a * math.exp(-i / (decay * SR))
    return out

def _mix_into(dst, src, at, gain):
    # `at` MUST NOT go negative: dst[-n] is a silent write to the END of the buffer
    # in Python, which splices an attack transient onto the loop tail and clicks on
    # every repeat. Cost a -9 dBFS seam in folk104 before it was caught.
    src_start = 0
    if at < 0:
        src_start, at = -at, 0
    n = min(len(src) - src_start, len(dst) - at)
    for i in range(n):
        dst[at + i] += src[src_start + i] * gain

# ------------------------------------------------------------------- voices

def v_kick(rng):
    n = int(0.36 * SR)
    out = array('f', bytes(4 * n))
    env = _env(n, 0.0005, 0.085)
    phase = 0.0
    for i in range(n):
        # pitch sweep 120 -> 48 Hz, fast at first: the "thump then body"
        f = 48.0 + 72.0 * math.exp(-i / (0.028 * SR))
        phase += 2.0 * math.pi * f / SR
        out[i] = math.sin(phase) * env[i]
    click = _noise(int(0.004 * SR), rng)
    _hp(click, 1800.0)
    _mix_into(out, click, 0, 0.35)
    return out

def _snare(rng, decay, tone_gain, noise_gain):
    n = int(0.30 * SR)
    out = array('f', bytes(4 * n))
    env = _env(n, 0.0003, decay)
    p1 = p2 = 0.0
    for i in range(n):
        p1 += 2.0 * math.pi * 185.0 / SR
        p2 += 2.0 * math.pi * 330.0 / SR
        out[i] = (math.sin(p1) + 0.7 * math.sin(p2)) * env[i] * tone_gain
    nz = _noise(n, rng)
    _hp(nz, 900.0)
    _lp(nz, 7500.0)
    nenv = _env(n, 0.0002, decay * 1.5)
    for i in range(n):
        out[i] += nz[i] * nenv[i] * noise_gain
    return out

def v_snare(rng):        return _snare(rng, 0.075, 0.55, 0.9)
def v_snare_ghost(rng):  return _snare(rng, 0.030, 0.25, 0.4)

def v_rim(rng):
    n = int(0.07 * SR)
    out = array('f', bytes(4 * n))
    env = _env(n, 0.0002, 0.013)
    p = 0.0
    for i in range(n):
        p += 2.0 * math.pi * 1700.0 / SR
        out[i] = math.sin(p) * env[i] * 0.6
    nz = _noise(n, rng)
    _hp(nz, 2500.0)
    for i in range(n):
        out[i] += nz[i] * env[i] * 0.5
    return out

def _hat(rng, decay, cutoff=6500.0):
    n = int(max(0.09, decay * 4.0) * SR)
    nz = _noise(n, rng)
    _hp(nz, cutoff)
    _hp(nz, cutoff)          # cascade: steeper, more "metallic"
    env = _env(n, 0.0002, decay)
    return array('f', [nz[i] * env[i] for i in range(n)])

def v_hat(rng):       return _hat(rng, 0.018)
def v_hat_open(rng):  return _hat(rng, 0.115)

def v_brush(rng):
    """Brush swirl -- soft band-limited noise with a slow swell."""
    n = int(0.26 * SR)
    nz = _noise(n, rng)
    _hp(nz, 1200.0)
    _lp(nz, 5200.0)
    out = array('f', bytes(4 * n))
    for i in range(n):
        a = i / n
        out[i] = nz[i] * math.sin(math.pi * a) ** 1.6 * 0.5
    return out

def v_brush_hit(rng):
    """Brushed backbeat -- softer, shorter than a struck snare."""
    return _snare(rng, 0.045, 0.18, 0.55)

def v_ping(rng):
    """Downbeat marker: a short inharmonic bell, ~2.1 kHz with bell-ratio partials.

    Inharmonic on purpose -- a plain sine reads as a tuned note and fights the music,
    while bell ratios read as a percussion marker. Sits in a band the kit mostly
    leaves free, so it stays audible under a guitar without being loud.
    """
    n = int(0.22 * SR)
    out = array('f', bytes(4 * n))
    env = _env(n, 0.0004, 0.055)
    f0 = 2100.0
    for mult, g in ((1.0, 1.0), (2.76, 0.45), (5.40, 0.18)):
        ph = 0.0
        for i in range(n):
            ph += 2.0 * math.pi * f0 * mult / SR
            out[i] += math.sin(ph) * env[i] * g
    click = _noise(int(0.003 * SR), rng)
    _hp(click, 3000.0)
    _mix_into(out, click, 0, 0.25)
    m = max(abs(x) for x in out) or 1.0          # normalise: partials sum unpredictably
    for i in range(n):
        out[i] /= m
    return out

def v_clap(rng):
    """Handclap: three quick slaps a few ms apart, then a short room tail.

    The multi-slap flam is what makes it read as hands rather than a snare -- a
    single burst just sounds like a rimshot.
    """
    n = int(0.28 * SR)
    out = array('f', bytes(4 * n))
    for k, off in enumerate((0, int(0.009 * SR), int(0.018 * SR))):
        m = int(0.030 * SR)
        nz = _noise(m, rng)
        _hp(nz, 900.0)
        _lp(nz, 3200.0)
        env = _env(m, 0.0002, 0.008)
        g = (1.0, 0.80, 0.65)[k]
        for i in range(m):
            if off + i < n:
                out[off + i] += nz[i] * env[i] * g
    tail_off = int(0.018 * SR)
    m = n - tail_off
    nz = _noise(m, rng)
    _hp(nz, 1100.0)
    _lp(nz, 2600.0)
    env = _env(m, 0.001, 0.075)
    for i in range(m):
        out[tail_off + i] += nz[i] * env[i] * 0.45
    return out

def v_shaker(rng):
    """Shaker -- a short, bright, grainy 'chk', not a swell.

    Replaces v_brush where a shaker is wanted: v_brush's 260 ms sine-swell reads as a
    soft 'slumpf' under a guitar (2026-12-07). A real shaker is beads hitting the shell:
    a few ms of attack, ~40 ms of decay, all energy above ~3 kHz, and a grainy texture
    from many tiny bead clicks rather than smooth hiss.
    """
    n = int(0.11 * SR)
    nz = _noise(n, rng)
    # bead grain: sparse random impulses riding on a quieter hiss bed
    for i in range(n):
        nz[i] *= (1.0 if rng.random() < 0.18 else 0.35)
    _hp(nz, 3800.0)
    _hp(nz, 3800.0)
    _lp(nz, 11000.0)
    env = _env(n, 0.006, 0.032)
    return array('f', [nz[i] * env[i] * 0.9 for i in range(n)])

VOICES = {"ping": v_ping, "clap": v_clap, "kick": v_kick, "snare": v_snare, "ghost": v_snare_ghost,
          "rim": v_rim, "hat": v_hat, "hato": v_hat_open,
          "brush": v_brush, "brushit": v_brush_hit,
          "shaker": v_shaker}

# ------------------------------------------------------------------ grooves
# A pattern is {voice: [(step, velocity), ...]} on a grid of `div` steps per bar.
# `swing` shifts every odd step toward a triplet feel (0 = straight, 1 = full).

STYLES = {
    "country_blues": dict(
        fn="blues", bpm=92, bars=4, div=12, swing=0.0,   # 12 = triplet 8ths, shuffle is in the grid
        note="Shuffle in 12/8. Ride-style hat on the long-short triplet pairs.",
        pattern={
            "kick":  [(0, 1.0), (6, 0.85), (10, 0.5)],
            "snare": [(3, 0.95), (9, 1.0)],
            "ghost": [(5, 0.35), (8, 0.3), (11, 0.4)],
            "hat":   [(0, 0.7), (2, 0.45), (3, 0.6), (5, 0.45),
                      (6, 0.7), (8, 0.45), (9, 0.6), (11, 0.45)],
        },
        # Fill replaces hits from `fill_from` onward ONLY -- beats 1-3 keep the
        # groove, so the backbeat never disappears before the loop point.
        fill_from=9,
        fill={"snare": [(9, 0.9), (10, 0.7), (11, 0.95)]}),

    "rock": dict(
        fn="rock", bpm=120, bars=4, div=16, swing=0.0,
        note="Straight 8ths, backbeat on 2 and 4, open hat lift into the turnaround.",
        pattern={
            "kick":  [(0, 1.0), (6, 0.8), (8, 0.9), (14, 0.55)],
            "snare": [(4, 1.0), (12, 1.0)],
            "hat":   [(0, 0.75), (2, 0.5), (4, 0.7), (6, 0.5),
                      (8, 0.75), (10, 0.5), (12, 0.7), (14, 0.5)],
        },
        fill_from=8,
        fill={"snare": [(8, 0.85), (10, 0.8), (12, 0.9), (14, 1.0)],
              "hato":  [(14, 0.6)],
              "kick":  [(8, 0.9)]}),

    # Feels, not covers: these are generic grooves sized to play along with songs of
    # that character. Tempos are best estimates -- retune with --bpm against the record.
    "folk_rock": dict(
        fn="folkr", bpm=128, bars=4, div=16, swing=0.08,
        note="Gentle country-folk-rock: soft brushed backbeat, sparse kick, light 8ths.",
        pattern={
            "kick":    [(0, 0.90), (8, 0.75), (14, 0.40)],
            "brushit": [(4, 0.85), (12, 0.90)],
            "hat":     [(0, 0.40), (2, 0.28), (4, 0.36), (6, 0.28),
                        (8, 0.40), (10, 0.28), (12, 0.36), (14, 0.30)],
            "rim":     [(7, 0.22)],
        },
        fill_from=12,
        fill={"brushit": [(12, 0.85), (14, 0.90)],
              "hat":     [(12, 0.36), (13, 0.26), (14, 0.34), (15, 0.30)]}),

    "soul_pop": dict(
        fn="soul", bpm=150, bars=4, div=16, swing=0.0,
        note="Bright uptempo soul-pop: full kit, hard backbeat, driving straight 8ths.",
        pattern={
            "kick":  [(0, 1.0), (6, 0.70), (8, 0.85), (11, 0.55)],
            "snare": [(4, 1.0), (12, 1.0)],
            "ghost": [(7, 0.30), (15, 0.35)],
            "hat":   [(0, 0.72), (2, 0.46), (4, 0.66), (6, 0.46),
                      (8, 0.72), (10, 0.46), (12, 0.66), (14, 0.50)],
        },
        fill_from=12,
        fill={"snare": [(12, 0.90), (13, 0.75), (14, 0.95), (15, 0.85)],
              "hato":  [(12, 0.55)],
              "kick":  [(12, 0.90)]}),

    "rockabilly": dict(
        fn="rkbly", bpm=156, bars=4, div=16, swing=0.06,
        note="Rockabilly bounce: hard backbeat doubled by handclaps, driving 8ths.",
        pattern={
            "kick":  [(0, 1.0), (8, 0.90), (14, 0.50)],
            "snare": [(4, 0.95), (12, 0.95)],
            "clap":  [(4, 0.80), (12, 0.85)],   # the signature -- claps ON the backbeat
            "hat":   [(0, 0.62), (2, 0.42), (4, 0.56), (6, 0.42),
                      (8, 0.62), (10, 0.42), (12, 0.56), (14, 0.46)],
        },
        fill_from=12,
        fill={"snare": [(12, 0.95), (14, 0.85), (15, 0.95)],
              "clap":  [(12, 0.85), (14, 0.75)],
              "kick":  [(12, 0.90)]}),

    "folk_shuffle": dict(
        fn="folksh", bpm=76, bars=4, div=12, swing=0.0,
        note="Slow brushed shuffle in 12/8; swirl on the shuffle 'and'.",
        # div=12 puts the shuffle in the grid itself (triplet 8ths), so no swing
        # offset is needed -- same approach as country_blues.
        pattern={
            "kick":    [(0, 0.95), (6, 0.80)],
            "brushit": [(3, 0.90), (9, 0.95)],
            "brush":   [(2, 0.45), (5, 0.50), (8, 0.45), (11, 0.55)],
            "rim":     [(7, 0.25)],
        },
        fill_from=9,
        fill={"brushit": [(9, 0.90), (11, 0.85)],
              "brush":   [(10, 0.50)]}),

    "country_folk": dict(
        fn="folk", bpm=104, bars=4, div=16, swing=0.12,
        note="Light two-step with brushes: brushed backbeat, swirl on the offbeats.",
        pattern={
            "kick":    [(0, 0.9), (8, 0.85)],
            "brushit": [(4, 0.9), (12, 0.95)],
            "brush":   [(2, 0.5), (6, 0.5), (10, 0.5), (14, 0.55)],
            "rim":     [(7, 0.3), (15, 0.35)],
        },
        fill_from=10,
        fill={"brushit": [(12, 0.85), (14, 0.95)],
              "brush":   [(10, 0.6)]}),

    # ---- added 2026-10-06: bluegrass practice beds (generic, intermediate -> fast) ----------
    "bluegrass": dict(
        fn="grass", bpm=130, bars=4, div=16, swing=0.0,
        note="Bluegrass boom-chuck / train beat: bass on 1 and 3, crisp backbeat chop on 2 and 4, "
             "driving straight 8th hat. A practice pulse for flatpicking -- steady and relentless.",
        # Generic practice bed, not a tune. Bluegrass is drummerless, so this is the implied pulse:
        # the alternating bass 'boom' and the mandolin/snare 'chuck'. Generated at 120/150/180.
        pattern={
            "kick":  [(0, 0.95), (8, 0.90)],
            "snare": [(4, 0.90), (12, 0.95)],
            "hat":   [(0, 0.45), (2, 0.34), (4, 0.40), (6, 0.34),
                      (8, 0.45), (10, 0.34), (12, 0.40), (14, 0.36)],
        },
        fill_from=14,
        fill={"snare": [(14, 0.85)]}),

    # ---- added 2026-09-18 for the set list --------------------------------------------------
    "stomp_clap": dict(
        fn="stomp", bpm=71, bars=4, div=12, swing=0.0,
        note="Foot-stomp and handclap: kick on all four beats, claps on 2 and 4, nothing else. "
             "Shuffle grid so the claps can lean late.",
        # "Am I Wrong" (Keb' Mo') lives on exactly this: a stomped floor and a clap.
        pattern={
            "kick":  [(0, 1.0), (3, 0.80), (6, 0.90), (9, 0.80)],
            "clap":  [(3, 0.90), (9, 0.95)],
        },
        fill_from=9,
        fill={"clap": [(9, 0.95), (11, 0.70)]}),

    "delta": dict(
        fn="delta", bpm=92, bars=4, div=12, swing=0.0,
        note="Sparse Delta shuffle: kick on 1 and 3, rim on 2 and 4, a whisper of hat. Room for the guitar.",
        # Walking Blues / Cross Road Blues / Sweet Home Chicago: the guitar carries the groove,
        # the drums only mark the bar.
        pattern={
            "kick":  [(0, 0.95), (6, 0.75)],
            "rim":   [(3, 0.70), (9, 0.80)],
            "hat":   [(0, 0.30), (3, 0.22), (6, 0.30), (9, 0.24)],
        },
        fill_from=9,
        fill={"rim": [(9, 0.80), (11, 0.60)]}),

    "soul_light": dict(
        fn="soull", bpm=150, bars=4, div=16, swing=0.0,
        note="Soul-pop, simplified: kick 1 and 3, snare 2 and 4, straight closed hat, no ghosts, no fill.",
        # Brown Eyed Girl (2026-09-21): the full soul_pop bed was busy under a strummed acoustic.
        # Same tempo, half the notes -- the guitar carries the bounce.
        pattern={
            "kick":  [(0, 1.0), (8, 0.85)],
            "snare": [(4, 0.95), (12, 0.95)],
            "hat":   [(0, 0.55), (2, 0.38), (4, 0.50), (6, 0.38),
                      (8, 0.55), (10, 0.38), (12, 0.50), (14, 0.40)],
        },
        fill_from=14,
        fill={"snare": [(14, 0.80)]}),

    "slow_soul": dict(
        fn="ssoul", bpm=78, bars=4, div=16, swing=0.10,
        note="Slow soul groove: kick 1, kick pickup before 3, cross-stick on 2 and 4, light swung hat.",
        # Ain't No Sunshine (2026-09-21): a soft, held-back pocket -- the rim instead of a snare keeps
        # it intimate under a fingerpicked or lightly strummed acoustic.
        pattern={
            "kick":  [(0, 0.95), (7, 0.45), (8, 0.80)],
            "rim":   [(4, 0.75), (12, 0.80)],
            "hat":   [(0, 0.45), (2, 0.30), (4, 0.40), (6, 0.30),
                      (8, 0.45), (10, 0.30), (12, 0.40), (14, 0.34)],
        },
        fill_from=13,
        fill={"rim": [(13, 0.45), (14, 0.60), (15, 0.50)]}),

    "folk_drive": dict(
        fn="folkd", bpm=92, bars=4, div=16, swing=0.0,
        note="Driving acoustic folk-rock: kick on every beat, snare on 2 and 4, 8th hat -- steady, not busy.",
        # Can't Find My Way Home (2026-09-21): the record is a strummed acoustic pulse with a light
        # kit underneath; four-on-the-floor kick gives the drive, the snare keeps it a song.
        pattern={
            "kick":  [(0, 0.95), (4, 0.75), (8, 0.90), (12, 0.75)],
            "snare": [(4, 0.85), (12, 0.90)],
            "hat":   [(0, 0.55), (2, 0.36), (4, 0.50), (6, 0.36),
                      (8, 0.55), (10, 0.36), (12, 0.50), (14, 0.40)],
        },
        fill_from=14,
        fill={"snare": [(14, 0.70), (15, 0.80)]}),

    "compound68": dict(
        fn="rise", bpm=76, bars=4, div=6, beats=2, swing=0.0,
        note="True 6/8, felt in TWO: bass on the two pulses (1 and 4), light hat rolling the six "
             "eighths. bpm is the dotted-quarter pulse (76 = the House of the Rising Sun count).",
        # House of the Rising Sun (2026-09-21): folksh76 was a 12/8 shuffle counted in FOUR -- wrong
        # metre. This is a real 6/8 (two beats a bar), so you count 1-2-3-4-5-6, pulse on 1 and 4.
        pattern={
            "kick":  [(0, 0.90), (3, 0.70)],
            "rim":   [(3, 0.40)],
            "hat":   [(0, 0.40), (1, 0.26), (2, 0.26), (3, 0.34), (4, 0.26), (5, 0.28)],
        },
        fill_from=4,
        fill={"hat": [(4, 0.26), (5, 0.32)]}),

    "waltz34": dict(
        fn="waltz", bpm=100, bars=4, div=6, beats=3, swing=0.0,
        note="Gentle 3/4 waltz, oom-pah-pah: bass on 1, brushed chords on 2 and 3, light hat on eighths.",
        # Scarborough Fair (2026-09-22): S&G's is a delicate 3/4 waltz. Kept sparse -- the fingerpicking
        # carries it; the bed only marks ONE-two-three. bpm is the quarter (100 = the felt waltz pulse).
        pattern={
            "kick":    [(0, 0.90)],
            "brushit": [(2, 0.55), (4, 0.55)],
            "hat":     [(0, 0.36), (1, 0.24), (2, 0.32), (3, 0.24), (4, 0.32), (5, 0.26)],
        },
        fill_from=4,
        fill={"brushit": [(4, 0.55)], "hat": [(5, 0.30)]}),

    "ballad": dict(
        fn="ballad", bpm=62, bars=4, div=16, swing=0.0,
        note="Slow 4/4 ballad, as sparse as it gets: kick on 1, soft rim on 3, brushed 2 and 4 barely there.",
        # Desperado: the piano and voice carry it; the bed only keeps the bar honest.
        pattern={
            "kick":    [(0, 0.85)],
            "rim":     [(8, 0.45)],
            "brushit": [(4, 0.35), (12, 0.40)],
        },
        fill_from=12,
        fill={"brushit": [(12, 0.40), (14, 0.35)]}),

    # ---- added 2026-10-10 ---------------------------------------------------------------------
    "slow_12_8": dict(
        fn="slow128", bpm=60, bars=4, div=12, swing=0.0,
        note="Slow, spacious 12/8 ballad: kick on 1 with a soft pickup to 3, gentle rim backbeat on "
             "2 and 4, light triplet hat. Very sparse -- the song breathes. Brothers in Arms feel.",
        # div=12 = triplet 8ths in a slow 4/4. bpm is the quarter (60). The guitar and voice carry it;
        # the bed only marks the slow pulse and the triplet lilt.
        pattern={
            "kick": [(0, 0.90), (6, 0.50)],
            "rim":  [(3, 0.45), (9, 0.55)],
            "hat":  [(0, 0.30), (2, 0.18), (3, 0.26), (5, 0.18),
                     (6, 0.30), (8, 0.18), (9, 0.26), (11, 0.20)],
        },
        fill_from=9,
        fill={"rim": [(9, 0.55), (11, 0.40)]}),

    # ---- added 2026-09-27 for Dylan Miles originals ----------------------------------------
    "piedmont": dict(
        fn="pied", bpm=112, bars=4, div=16, swing=0.06,
        note="Gentle Piedmont fingerpicking blues: soft kick 1 and 3 (under the alternating bass), "
             "brushed backbeat 2 and 4, quiet even 8th hat, a whisper of lilt. Mississippi John Hurt feel.",
        # Strange Faces (Dylan Miles): Hurt-style even fingerpicking -- the picking hand carries the
        # groove, so the bed stays soft and steady and never shuffles hard.
        pattern={
            "kick":    [(0, 0.85), (8, 0.72)],
            "brushit": [(4, 0.72), (12, 0.80)],
            "hat":     [(0, 0.32), (2, 0.24), (4, 0.30), (6, 0.24),
                        (8, 0.32), (10, 0.24), (12, 0.30), (14, 0.26)],
            "rim":     [(7, 0.24)],
        },
        fill_from=14,
        fill={"brushit": [(14, 0.72)], "hat": [(14, 0.30), (15, 0.26)]}),

    "swamp_blues": dict(
        fn="swamp", bpm=81, bars=4, div=12, swing=0.0,
        note="Laid-back swamp-blues shuffle in 12/8: lazy fat backbeat, simple kick, greasy pocket, "
             "light hat. Slim Harpo / Lightnin' Slim feel -- sits back so the guitar drips over it.",
        # Howling for Home (Dylan Miles): a lazy 12/8 swamp shuffle; the pocket leans back, the backbeat
        # is fat, the kit stays out of the guitar's way. (Was briefly labelled "Swamp Dog", 2026-09-27.)
        pattern={
            "kick":  [(0, 0.95), (6, 0.80), (10, 0.45)],
            "snare": [(3, 0.92), (9, 0.98)],
            "ghost": [(8, 0.30), (11, 0.35)],
            "hat":   [(0, 0.52), (2, 0.36), (3, 0.48), (5, 0.36),
                      (6, 0.52), (8, 0.36), (9, 0.48), (11, 0.38)],
        },
        fill_from=9,
        fill={"snare": [(9, 0.95), (11, 0.75)]}),

    "hill_country": dict(
        fn="hill", bpm=120, bars=4, div=16, swing=0.05,
        note="Sparse hill-country stomp: kick on 1 and 3, hard backbeat on 2 and 4, a whisper of hat on "
             "the beats -- hypnotic and bare, the guitar drones over the top. Burnside / Junior Kimbrough.",
        # What's That in My Chicken Coop (Dylan Miles): a one-groove hill-country stomp. Simplified then
        # made SPARSE 2026-09-27 -- just a stomping kick and a 2 & 4 crack, nothing else, so nothing
        # competes with the droning guitar.
        pattern={
            "kick":  [(0, 1.0), (8, 0.85)],
            "snare": [(4, 1.0), (12, 1.0)],
            "hat":   [(0, 0.26), (4, 0.24), (8, 0.26), (12, 0.24)],
        },
        fill_from=14,
        fill={"snare": [(14, 0.85)]}),

    # ---- added 2026-10-28 --------------------------------------------------------------------
    "country_rock": dict(
        fn="moon", bpm=170, bars=4, div=16, swing=0.0,
        note="Straight-8th country rock: kick 1 and 3 with an 8th pickup into 3, snare 2 and 4, even "
             "8th hat. CCR feel -- kept light (no open hat, no crash) under a strummed acoustic.",
        # Bad Moon Rising (2026-10-28): the record is ~180 bpm. Generated at 100 and 120 (learning), 140
        # (practice) and 170 (almost full speed) for the acoustic -- the strum carries the chug, the bed keeps 2 & 4.
        pattern={
            "kick":  [(0, 0.95), (6, 0.45), (8, 0.85)],
            "snare": [(4, 0.85), (12, 0.90)],
            "hat":   [(0, 0.50), (2, 0.34), (4, 0.46), (6, 0.34),
                      (8, 0.50), (10, 0.34), (12, 0.46), (14, 0.38)],
        },
        fill_from=14,
        fill={"snare": [(14, 0.75), (15, 0.85)]}),

    # ---- added 2026-11-17 --------------------------------------------------------------------
    "hotel_cal": dict(
        fn="hotel", bpm=75, bars=4, div=16, swing=0.03,
        note="Slow, laid-back rock ballad in 4/4: kick on 1 with a push on the & of 2 into 3, firm "
             "backbeat on 2 and 4, steady 8th hat, a touch of lilt. Hotel California feel -- full kit "
             "but relaxed, sitting under the arpeggios. bpm is the quarter (~75 = the record).",
        # Hotel California (Eagles): a FEEL, not a cover -- generated at 60 (slow learning take) and
        # 75 (the record tempo). A guitar carries the song; the bed just keeps 1 and the 2 & 4 backbeat.
        pattern={
            "kick":  [(0, 0.95), (6, 0.55), (8, 0.70)],
            "snare": [(4, 1.00), (12, 1.00)],
            "hat":   [(0, 0.50), (2, 0.34), (4, 0.46), (6, 0.34),
                      (8, 0.50), (10, 0.34), (12, 0.46), (14, 0.40)],
        },
        fill_from=12,
        fill={"snare": [(12, 1.00), (14, 0.80)],
              "hat":   [(12, 0.46), (13, 0.30), (14, 0.40), (15, 0.32)]}),

    # ---- added 2026-12-01 --------------------------------------------------------------------
    "hoochie": dict(
        fn="hooch", bpm=132, bars=4, div=16, swing=0.0,
        note="Driving straight-8th hard rock: kick on 1 and 3 with 8th pushes (the & of 2 and of 3), "
             "hard backbeat on 2 and 4, steady accented 8th hat, snare run into the turnaround. "
             "Rock and Roll, Hoochie Koo feel -- harder than `rock`, still no crash under the riff.",
        # Rick Derringer "Rock and Roll, Hoochie Koo" (2026-12-01): a FEEL, not a cover. Rendered at
        # 100 / 112 / 122 (learning ramp) and 132 (~the record; an estimate, not measured -- nudge with --bpm).
        pattern={
            "kick":  [(0, 1.00), (6, 0.70), (8, 0.95), (10, 0.60)],
            "snare": [(4, 1.00), (12, 1.00)],
            "hat":   [(0, 0.72), (2, 0.48), (4, 0.66), (6, 0.48),
                      (8, 0.72), (10, 0.48), (12, 0.66), (14, 0.50)],
        },
        fill_from=12,
        fill={"snare": [(12, 1.00), (13, 0.70), (14, 0.85), (15, 0.95)],
              "kick":  [(12, 0.85)],
              "hato":  [(14, 0.55)]}),
    # ---- added 2026-12-07 --------------------------------------------------------------------
    "wonderful": dict(
        fn="wonder", bpm=96, bars=4, div=16, swing=0.06,
        note="Sparse slow-rock ballad: soft kick on 1 (and a lighter 3), cross-stick on 2 and 4, a quiet "
             "real shaker on the 8ths leaning on the 'and'. No fill. Wonderful Tonight feel.",
        # Wonderful Tonight (2026-12-07): folksh96 was too busy, and its brush swirl read as a 'slumpf'.
        # This bed only marks the pulse; the guitar carries the song. Straight-ish 8ths, a whisper of lilt.
        pattern={
            "kick":   [(0, 0.85), (8, 0.55)],
            "rim":    [(4, 0.55), (12, 0.60)],
            "shaker": [(0, 0.22), (2, 0.32), (4, 0.22), (6, 0.32),
                       (8, 0.22), (10, 0.32), (12, 0.22), (14, 0.34)],
        }),

    # ---- added 2026-12-31 --------------------------------------------------------------------
    "clearly": dict(
        fn="clear", bpm=122, bars=4, div=16, swing=0.05,
        note="Light reggae-pop lilt: kick on 1 and 3, cross-stick on 2 and 4, hat leaning on the "
             "offbeat 'and' (the skank), quiet shaker 16ths, soft rim pickup into the turnaround. "
             "I Can See Clearly Now feel -- bright and bouncy, not a one-drop.",
        # Johnny Nash "I Can See Clearly Now" (2026-12-31): a FEEL, not a cover. Rendered at 100 / 112
        # (learning ramp) and 122 (~the record; an estimate, not measured -- nudge with --bpm).
        pattern={
            "kick":   [(0, 0.90), (8, 0.75)],
            "rim":    [(4, 0.70), (12, 0.75)],
            "hat":    [(2, 0.48), (6, 0.48), (10, 0.48), (14, 0.50)],
            "shaker": [(0, 0.16), (1, 0.12), (3, 0.14), (5, 0.12), (7, 0.14),
                       (9, 0.12), (11, 0.14), (13, 0.12), (15, 0.14)],
        },
        fill_from=13,
        fill={"rim":  [(13, 0.40), (15, 0.55)],
              "hato": [(14, 0.45)]}),

    "boogie": dict(
        fn="boogie", bpm=112, bars=12, div=12, swing=0.0,
        note="12-bar shuffle boogie bed for practising the bass-line boogie: kick on all four (light, so the "
             "bass line owns the low end), snare 2 and 4, shuffled hat. 12 bars = one full form; bar 12 "
             "carries a small turnaround fill so you hear the form come round.",
        # 2026-12-07: generic medium boogie shuffle (div=12 puts the shuffle in the grid). Kick kept soft
        # and on the beat only -- your boogie riff (root-5-6-b7) supplies the moving bass.
        pattern={
            "kick":  [(0, 0.70), (3, 0.45), (6, 0.60), (9, 0.45)],
            "snare": [(3, 0.85), (9, 0.90)],
            "hat":   [(0, 0.55), (2, 0.38), (3, 0.50), (5, 0.38),
                      (6, 0.55), (8, 0.38), (9, 0.50), (11, 0.40)],
        },
        fill_from=9,
        fill={"snare": [(9, 0.90), (10, 0.55), (11, 0.75)]}),
}

# ----------------------------------------------------------------- rendering

def _verify_backbeat(name, buf, bpm, bars, div):
    """Every bar must keep its backbeat -- beats 2 and 4.

    A fill that replaces a whole voice for the final bar silently removes the
    groove's anchor right before the loop point, and the loop then *sounds* like
    it loses time on the wrap even though it is sample-exact. That shipped once.
    """
    if div % 4:            # 6/8 and other compound metres have no 2-&-4 backbeat to check
        return
    sr, spb = SR, 60.0 / bpm * 4.0
    step, half = spb * sr / div, int(0.022 * SR)
    floor = sorted(abs(x) for x in buf)[len(buf) // 2] or 1e-9
    weak = []
    for bar in range(bars):
        for beat, s_ in ((2, div // 4), (4, 3 * div // 4)):
            c = int((bar * div + s_) * step)
            seg = buf[max(0, c - half):min(len(buf), c + half)]
            if not seg or max(abs(x) for x in seg) < floor * 6:
                weak.append(f"bar {bar + 1} beat {beat}")
    if weak:
        print(f"    !! {name}: missing/weak backbeat at {', '.join(weak)} "
              f"-- the loop will sound like it drops time at the wrap")

def _check(name, cfg):
    if not cfg.get("fill"):
        return
    ff = cfg["fill_from"]
    for v, hits in cfg["fill"].items():
        for step, _ in hits:
            assert step >= ff, (f"{name}: fill {v} at step {step} is before fill_from={ff} "
                                f"-- it would double up with the kept pattern hit")

def render(name, cfg, bpm=None, bars=None, swing=None, accent=None, ping=None):
    _check(name, cfg)
    bpm  = bpm  or cfg["bpm"]
    bars = bars or cfg["bars"]
    div  = cfg["div"]
    # Swing is overridable because feel tracks tempo: the same pattern usually wants
    # more bounce as it slows down. Keeps one style serving a tempo range instead of
    # spawning a near-duplicate style per bpm.
    swing = cfg["swing"] if swing is None else swing
    accent = DOWNBEAT_ACCENT if accent is None else accent
    ping   = PING_LEVEL      if ping   is None else ping
    rng = random.Random(hash(name) & 0xffff)        # deterministic per style

    beats = cfg.get("beats", 4)                     # beats per bar; bpm IS this beat
    spb = 60.0 / bpm * beats                        # 4/4 -> 4; 6/8 felt in 2 -> beats=2, div=6
    loop_n = int(round(spb * bars * SR))
    tail_n = int(1.2 * SR)                          # decay that wraps around
    buf = array('f', bytes(4 * (loop_n + tail_n)))

    # Render each voice once, reuse at every hit.
    bank = {v: VOICES[v](rng) for v in
            set(list(cfg["pattern"]) + list(cfg.get("fill", {})))}
    ping_buf = VOICES["ping"](rng) if ping > 0.0 else None

    step_n = spb * SR / div
    for bar in range(bars):
        last = (bar == bars - 1)
        if ping_buf is not None:                        # mark beat 1 of every bar
            _mix_into(buf, ping_buf, int(bar * div * step_n), ping)
        layers = [cfg["pattern"]]
        if last and cfg.get("fill"):
            # Keep every pattern hit BEFORE fill_from -- including the backbeat --
            # and let the fill own the bar from there. Wiping the whole voice for
            # the bar (the original bug) dropped the beat-2 backbeat in all three
            # styles, which reads as the loop losing time at the wrap.
            ff = cfg["fill_from"]
            base = {v: [h for h in hits if h[0] < ff]
                    for v, hits in cfg["pattern"].items()}
            layers = [base, cfg["fill"]]
        for layer in layers:
            for voice, hits in layer.items():
                for step, vel in hits:
                    pos = step
                    if swing and step % 2 == 1:
                        pos += swing * 0.5
                    t = (bar * div + pos) * step_n
                    t += rng.uniform(-0.0016, 0.0016) * SR      # humanise timing
                    t = max(0.0, t)                             # never before the downbeat
                    v = vel * rng.uniform(0.93, 1.0)            # ...and velocity
                    if step == 0:
                        v *= accent                                # beat 1 of every bar
                    _mix_into(buf, bank[voice], int(t), v)

    # Wrap the overhang so the loop joins itself with no click and no cut decay.
    for i in range(tail_n):
        buf[i] += buf[loop_n + i]

    out = buf[:loop_n]
    dc = sum(out) / len(out)                    # the one-pole filters leave a small offset
    for i in range(loop_n):
        out[i] -= dc
    peak = max(abs(x) for x in out) or 1.0
    gain = (10.0 ** (PEAK_DBFS / 20.0)) / peak
    pcm = array('h', [max(-32768, min(32767, int(x * gain * 32767.0))) for x in out])

    # Short names: LFN is enabled (FF_MAX_LFN 128) so this is not a FAT limit --
    # it is the SH1106's 128 px row in the selection list. Kept <= 8 chars so the
    # names also survive a bare 8.3 filesystem.
    _verify_backbeat(name, out, bpm, bars, div)

    fn = f"{cfg['fn']}{bpm}.wav"
    path = os.path.join(OUT_DIR, fn)
    os.makedirs(OUT_DIR, exist_ok=True)
    with wave.open(path, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR)
        w.writeframes(pcm.tobytes())
    print(f"  {fn:28s} {bars} bars @ {bpm} bpm  swing {swing:.2f}  acc {accent:.2f}  ping {ping:.2f}  "
          f"{loop_n/SR:5.2f} s  {len(pcm)*2/1024:6.0f} kB  -- {cfg['note']}")
    return path

def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("styles", nargs="*",
                    help="styles to render (default: all): " + ", ".join(STYLES))
    ap.add_argument("--bpm", type=int, help="override tempo")
    ap.add_argument("--bars", type=int, help="override loop length in bars")
    ap.add_argument("--ping", type=float,
                    help=f"beat-1 bell level (default {PING_LEVEL}; 0 = off)")
    ap.add_argument("--accent", type=float,
                    help=f"beat-1 accent multiplier (default {DOWNBEAT_ACCENT}; 1.0 = off)")
    ap.add_argument("--swing", type=float,
                    help="override swing 0..1 (0 = straight, ~0.33 = full triplet feel). "
                         "Slower tempos generally want more.")
    a = ap.parse_args()
    names = a.styles or list(STYLES)
    for n in names:
        if n not in STYLES:
            ap.error(f"unknown style {n!r} -- choose from {', '.join(STYLES)}")
    print(f"Rendering {len(names)} loop(s) to sdcard_template/tonetrix/backing/ "
          f"({SR} Hz mono 16-bit, peak {PEAK_DBFS:.0f} dBFS)")
    for n in names:
        render(n, STYLES[n], a.bpm, a.bars, a.swing, a.accent, a.ping)

if __name__ == "__main__":
    sys.exit(main())
