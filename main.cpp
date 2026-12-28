// Tone Trixter — Daisy Seed3 bring-up diagnostics.
//
// Purpose: prove the board is alive and correctly wired BEFORE any audio or DSP code exists.
// Every check here answers one question and reports pass/fail on its own, so a failure points at
// a specific joint rather than "it doesn't work".
//
// This follows the project's hard-won bench rule: separate the variables. On the Pico build,
// three separate faults (a compressor left on, an uncompensated probe, a debug probe radiating
// into a high-Z input) each produced a believable-but-wrong answer because more than one thing
// was in play at once. Diagnostics exist to make that impossible.
//
// Flash:  make program-dfu   (hold BOOT, tap RESET, then run)
// Watch:  screen /dev/tty.usbmodem* 115200   — or any serial terminal at 115200

#include "daisy_seed.h"
#include "util/hal_map.h"   // GetHALPort/GetHALPin -- I2cBusRecover re-muxes the I2C pins
#include "board.h"

// ⚠ NO extern "C" wrapper: dsp_chain.cpp compiles as C++ here, so both sides must agree on
// linkage. The header is C-style but the translation unit is C++.
#include "audio/dsp_chain.h"
#include "audio/biquad.h"
#include "audio/tt_store.h"
#include "audio/wav_load.h"
#include "audio/tuner.h"
#include "audio/menu.h"
#include "audio/app_hooks.h"
#include "audio/oled_shim.h"
#include "audio/backing.h"
#include "audio/usb_msc.h"
#include "audio/usb_audio.h"
#include "audio/looper.h"
#include "audio/recorder.h"
#include "audio/takes.h"
extern "C" {
#include "ff.h"
#include "ff_gen_drv.h"
extern const Diskio_drvTypeDef tt_sd_driver;
}
#include "TwoStageFFTConvolver.h"
#include <errno.h>

#include <cstdio>
#include <cmath>
#include <cstring>
#include <strings.h>   // strcasecmp
#include <cstdlib>
#include <cstdarg>

// ---------------------------------------------------------------------------------------------
// ⚠⚠ CONSOLE OUTPUT NEVER BLOCKS (2026-12-08) -- the cause of the watchdog resets.
// libDaisy's Logger switches to BLOCKING after its first two successful sends
// (Logger::TransmitBuf -> TransmitSync = `while(!Transmit()) {}`, no timeout). If the Mac is not
// draining the CDC port at that moment -- studio restarting, USB re-enumerating, port closed -- ANY
// PrintLine spins forever: the foreground freezes, audio (an ISR) plays on, the IWDG resets. Six hangs
// on 2026-12-07/08 during preset changes (which print several lines); the TIM7 PC sampler caught it
// in LoggerImpl::Transmit called from TransmitSync.
// So every console line goes through TtPrintLine: wait at most kConWaitUs for the CDC TX to be free,
// then DROP the line and fail fast (one try per line) until a send succeeds again. `constat` shows drops.
// ⚠ Do not call hw.PrintLine / daisy::Logger directly anywhere -- it reintroduces the hang.
// ⚠ Foreground only (not reentrant, and the wait polls).
extern "C" uint8_t  CDC_Transmit_FS(uint8_t* buf, uint16_t len);
extern "C" uint32_t tt_shim_now_us(void);
static constexpr uint32_t kConWaitUs = 20000;     // a healthy host drains a line in ~1 ms
static char     g_con_buf[2][512];                // double-buffered: CDC keeps reading the buffer after OK
static int      g_con_w        = 0;
static bool     g_con_stalled  = false;
static uint32_t g_con_dropped  = 0, g_con_stalls = 0, g_con_sent = 0;
static void ConSend(int n)
{
    uint8_t* b = (uint8_t*)g_con_buf[g_con_w];
    if(CDC_Transmit_FS(b, (uint16_t)n) == 0) { g_con_w ^= 1; g_con_stalled = false; g_con_sent++; return; }
    if(g_con_stalled) { g_con_dropped++; return; }   // host not reading: don't wait again per line
    const uint32_t t0 = tt_shim_now_us();
    while(tt_shim_now_us() - t0 < kConWaitUs)
        if(CDC_Transmit_FS(b, (uint16_t)n) == 0) { g_con_w ^= 1; g_con_sent++; return; }
    g_con_stalled = true;
    g_con_stalls++;
    g_con_dropped++;
}
static void TtPrintLine(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void TtPrintLine(const char* fmt, ...)
{
    char*   b   = g_con_buf[g_con_w];
    const int cap = (int)sizeof(g_con_buf[0]) - 2;
    va_list va;
    va_start(va, fmt);
    int n = vsnprintf(b, (size_t)cap + 1, fmt, va);
    va_end(va);
    if(n < 0) n = 0;
    if(n > cap) n = cap;
    b[n++] = '\r';
    b[n++] = '\n';
    ConSend(n);
}

// printf → USB console. dsp_chain.cpp (shared with the Pico) reports through printf; newlib's default
// _write is a stub here (found 2026-09-18). Route stdout a line at a time through TtPrintLine.
extern "C" int _write(int fd, const char* buf, int len)
{
    static char line[160];
    static int  n = 0;
    (void)fd;
    for(int i = 0; i < len; i++)
    {
        const char c = buf[i];
        if(c == '\n' || n == (int)sizeof(line) - 1)
        {
            line[n] = 0;
            TtPrintLine("%s", line);
            n = 0;
            if(c != '\n') line[n++] = c;
        }
        else if(c != '\r')
            line[n++] = c;
    }
    return len;
}

using namespace daisy;

static DaisySeed hw;

// ---------------------------------------------------------------------------------------------
// OLED readout.
//
// ⚠ THIS EXISTS SO THE BOARD CAN BE DIAGNOSED WITHOUT USB. Audio work must run from the 9 V jack:
// on USB the Daisy back-feeds VIN to ~4.9 V, which puts the op-amp daughter's Vref (1.57 V) ABOVE
// its common-mode ceiling (1.41 V) -- the exact out-of-spec condition that measured 8.9 % THD on
// the 5 V build. Every audio result taken on USB power would be wrong, and wrong in a way that
// looks like a front-end fault. The serial console only exists on USB, so it cannot be the way the
// board reports during audio testing.
static bool oled_ok = false;

// Boot-check results, kept so a short press of the encoder switch can re-print them. ⚠ The boot
// report itself is routinely LOST: StartLog(false) starts printing before the USB CDC device has
// enumerated, so the host attaches mid-banner and everything before that point never arrives
// (seen as "===========$$"). On-demand re-print is the fix; blocking on the host is not.
static bool g_board_ok = false, g_i2c_ok = false, g_sd_ok = false;

// ---------------------------------------------------------------------------------------------
// Audio passthrough + input meter.
//
// AUDIO IN 1 -> AUDIO OUT 1 and 2, unmodified. No DSP, no gain: this measures the ANALOGUE PATH
// and nothing else, so anything it shows is the front end, the jacks or the codec.
//
// ⚠ Test the codec BEFORE the daughter is fitted, by linking daughter pin 4 (gate-in) to pin 3
// (out) in the socket. That bypasses the buffer and proves the Daisy's own audio in/out. Fit the
// daughter after, and any change is unambiguously the front end.
//
// ⚠ 0 dBFS here is the CODEC's full scale (±1.8 V at the pin), NOT the buffer's clean limit. The
// op-amp daughter rev D clears ~2.5 V at a 8.86 V rail, so the converter clips first -- which is
// the intended design, clipping in the fixable place rather than the buffer.
// ---- DSP chain, ported from the RP2350 build ----------------------------------------------
//
// dsp_chain.cpp, biquad.h and the HiFi-LoFi FFTConvolver compiled for the H750 with NO changes --
// the Pico implementation was written against stdio/string/stdlib/math only.
//
// ⚠ ORDER MATTERS, and it matches the Pico: IR convolution FIRST, then the chain
// (EQ -> Dynamics -> Output level). See dsp_chain.h and pico/main.cpp:1622.
//
// ⚠ DEFAULT BOOT STATE IS COMPLETE PASSTHROUGH -- global bypass on, no IR. The pedal always starts
// transparent, so anything measured at boot reflects the FRONT END ALONE with no DSP on top of it.
// That matters while the analogue path is still being characterised.
//
// ⚠ The IR is NOT embedded. It lives on the SD card and is loaded when a preset asks for one, so
// nothing here costs flash until it is actually wanted.
//
// ⚠ PER CHANNEL since 2026-12-07 (CH B chain). Each channel has its own convolver + IR state; CH B uses
// it only when its preset is kind `inst` (the stomp box). Convolver memory comes from the heap (D2 SRAM).
// ⚠ BOUNDED HEAP (2026-12-07). The heap starts at `end` = RAM_D2 (0x30008000, linker script) and
// libnosys's _sbrk has NO limit check -- an overrun walked silently off the end of D2 SRAM. With CH B the
// heap now holds two convolvers (~70 KB each at 4096 taps) + the CH B reverb/chorus (~61 KB), so it is
// bounded here: an overrun makes malloc fail (convolver init reports it / the watchdog recovers) instead
// of corrupting memory. `dump` prints the high-water mark.
static constexpr uintptr_t kHeapLimit = 0x30048000u;   // end of RAM_D2 (256 KB)
static char*               g_heap_top = nullptr;
extern "C" void* _sbrk(ptrdiff_t incr)
{
    extern char end;
    if(!g_heap_top)
        g_heap_top = &end;
    if((uintptr_t)(g_heap_top + incr) > kHeapLimit)
    {
        errno = ENOMEM;
        return (void*)-1;
    }
    char* prev = g_heap_top;
    g_heap_top += incr;
    return prev;
}
static uint32_t HeapUsed(void) { extern char end; return g_heap_top ? (uint32_t)(g_heap_top - &end) : 0u; }

struct ChanIr
{
    fftconvolver::TwoStageFFTConvolver conv;
    volatile bool  active       = false;    // false until an IR is loaded -- the callback's gate
    int            len          = 0;        // taps loaded
    char           name[64]     = "none";   // full IR path
    volatile float dry          = 0.f;      // HP'd dry blend onto the wet IR, 0..1 (preset ir.dry)
    Biquad         dry_hp;                  // 2.5 kHz high-pass for that blend
    bool           norm         = false;    // preset ir.norm: normalise to 0 dB in-band on load
    float          norm_applied = 1.0f;     // the scale the last load applied
};
static ChanIr g_irc[TT_N_CH];

// ---- SD card: presets and IRs ---------------------------------------------------------------
//
// ⚠ Everything here is OPTIONAL. No card, no presets, no IR -- the pedal still boots and passes
// audio. A missing SD card must never be the difference between a working pedal and a dead one.
static FATFS g_fs;
static char  g_sd_path[4]     = {0};
static bool  g_sd_mounted     = false;
static int   g_preset_count   = 0;

// ⚠ 4096 taps of scratch, matching the Pico's SD_IR_MAX_TAPS. The convolver COPIES the IR in, so
// this buffer is only needed during load -- but it stays static because 16 KB on the stack would
// overflow it.
// ⚠ Per channel, in SDRAM (2026-12-07): was one 16 KB buffer in DTCM. It also keeps each channel's raw
// taps for `a.irtaps` / `b.irtaps` (the studio overlay) -- read only in the foreground, so SDRAM is fine.
static constexpr int kIrMaxTaps = 4096;
static float         g_ir_taps[TT_N_CH][kIrMaxTaps] __attribute__((section(".sdram_bss")));

// Scanned /tonetrix/ir/ for the menu IR picker (added 2026-10-18 -- was a stub that only ever listed
// the current preset's IR). The menu list is: index 0 = synthetic "none" (dry), indices 1..count =
// these scanned .wav basenames. ⚠ A pick is LIVE ONLY -- not written to the card -- and selecting a
// preset reloads that preset's own IR over it (same not-saved semantics as the IR-dry / BYP rows).
#define IR_MAX_FILES 24
static char g_ir_files[IR_MAX_FILES][32];       // basenames including ".wav"
static int  g_ir_file_count = 0;

// ⚠ The OUTCOME of the SD phase, captured as it happens. The boot report is routinely lost to USB
// CDC enumeration, so a failure reason that only prints at boot is a reason nobody reads. This has
// now bitten three times (block size, the SD check, and the SD result itself) -- so the rule is:
// every check records its verdict here, and PrintFullReport() shows it.
static char g_sd_status[64] = "not attempted";
// Current preset of each channel (index into the shared preset list). CH B starts on none (-1) until a
// preset is loaded into it -- an unloaded CH B is an `inst` chain with default params, i.e. dry.
static int  g_preset_idx[TT_N_CH] = {0, -1};

// ⚠ CHANNEL FOCUS -- which channel the encoder + menu are editing. Double-click on home toggles it.
static int  g_focus = CH_A;

// ⚠ libDaisy's Encoder owns A/B/SW and does the quadrature decoding. The raw-GPIO monitoring that
// proved those joints during bring-up has served its purpose -- keeping both would fight over the
// pins. Footswitches stay raw GPIO.
static Encoder g_enc;

// Tuner. ⚠ Fed from the RAW INPUT, before any DSP: you tune the string, not the compressed and
// EQ'd version of it. Gated behind g_tuner_on so its autocorrelation costs nothing when unused --
// on the Pico the equivalent was a `tuner on/off` command for the same reason.
static volatile bool g_tuner_on = false;
static bool          g_gr_on    = true;    // GR band on the home screen

// ⚠ METER REPAINTS ARE AN EMI SOURCE. Every home-screen refresh drives an I2C burst on SDA/SCL, and
// on this layout the audio-in run passes within a few pitches of them -- ~12.7 mm of exposed 1 MOhm
// node, which the pinmap already flagged as the thing to suspect first if pickup showed up. It has:
// a low blip in time with the meter refresh, and a buzz on menu changes (2026-09-09).
//
// The same fault ran the V1 build, where the GR meter shipped defaulting OFF for exactly this reason
// ([[project_home_gr_meter_crosstalk]]). The real fix is layout -- a ground guard between the audio
// run and the I2C pair -- but the cheap firmware lever is to repaint LESS.
//
// ⚠ `meters off` freezes the periodic repaint entirely: the home screen then updates only on a real
// event (preset change, footswitch, encoder), so a silent pedal sends NOTHING on the bus. That is
// the state to measure in -- you cannot characterise a noise floor while the display is repainting
// into the input.
static bool g_meters_on = true;
// ⚠ The 5 s status heartbeat defaults OFF now — it kept a connected console busy. `heartbeat on` brings
// it back when debugging; `status` prints the same state on demand either way.
static bool g_heartbeat = false;

// ⚠ STATS SCREEN — LONG PRESS from home, short click to leave.
//
// ⚠ Long press beats double-click here, and the reason is latency. A double-click can only be
// detected by DEFERRING the first click, which put ~300 ms on every menu-open. A long press is
// resolved from the duration the button was already held, so a short click still acts the instant
// it is released and nothing is delayed. It also matches the gesture already on this pedal:
// hold 2 s = DFU.
//
// Thresholds are chosen so there is NO dead zone and no way to trip DFU by accident:
//     release < 2000 ms    -> click   (open the menu / select)
//     release 2000-4000 ms -> stats (panel shows "release for STATS")
//     held 4000-5000 ms    -> DFU countdown ("release to cancel"), no action on release
//     held    >= 5000 ms   -> DFU, which fires WHILE HELD, so holding
//                           past the stats window never also opens stats.
//
// ⚠ Note the tension: this screen repaints, so reading it is not a silent-bus state. It is for
// checking bk underruns and CPU without a laptop -- NOT for judging crosstalk. Use `meters off`.
static bool               g_stats_screen = false;
static constexpr uint32_t kStatsHoldMs   = 2000;   // release after this -> stats
static constexpr uint32_t kStatsMaxMs    = 4000;   // ...and before this
static constexpr uint32_t kDfuHoldMs     = 5000;   // ⚠ 5 s, not 2. DFU is barely used -- the normal
                                                   // flow is `make flash-wait` then a power cycle --
                                                   // so it has no business owning the short end of
                                                   // the hold, where the useful gestures live.

// ⚠ File-scope so the `i2c` command can re-initialise the bus at runtime. Kept together because
// re-initing the controller without re-initing the panel leaves the SH1106 half-configured.
static I2CHandle         g_i2c_h;
static I2CHandle::Config g_i2c_cfg;
static int               g_i2c_khz = 400;

static bool SetI2cKhz(int khz);   // defined below, once g_oled_dirty is in scope

// ⚠ 1000 ms, was 500. Halves the repaint rate, and the meters are glanceable data rather than
// something you track continuously -- the tuner is what you watch, and it has its own 100 ms branch.
static constexpr uint32_t kHomeRefreshMs = 1000;
static bool          g_in_menu  = false;

// ⚠ The menu times out back to the home screen. A pedal left sitting in a settings screen shows
// nothing a player needs mid-song -- no level, no preset, no clip indicator -- and the one moment
// you would notice that is the moment you cannot do anything about it. Any encoder activity
// restarts the clock, so it only fires when the menu has genuinely been abandoned.
// ⚠ 5 s -> 60 s (2026-10-28): 5 s kicked the player out mid-edit while dialling presets -- reading a
// value, playing a few bars to judge it, then reaching back for the knob takes longer than that.
static constexpr uint32_t kMenuIdleMs = 60000;
static uint32_t           g_menu_at   = 0;

// ⚠ DOUBLE-CLICK ON HOME = TOGGLE CHANNEL FOCUS A <-> B (2026-12-07), with NO added latency. The first
// click opens the menu at once, as always; a second click within kDblClickMs, with no turn in between,
// closes it again and flips the focus. That second click would have landed on "< back" (the menu opens
// there) and gone home anyway, so the gesture costs nothing and steals nothing. (The 300 ms deferral
// that ruled double-click out for the stats screen -- see kStatsHoldMs -- does not arise.)
static constexpr uint32_t kDblClickMs     = 350;
static uint32_t           g_menu_opened_at = 0;
static bool               g_menu_turned    = false;

// ⚠ QUICK VOLUME (2026-12-06): headphone + backing level straight from the knob, no menu.
// PRESS AND TURN on the home/song screens = HP volume, and a full-screen overlay opens. While it is
// up (kQuickIdleMs after the last touch) a plain turn keeps adjusting and a CLICK swaps the target
// HP <-> BK level (click again swaps back). Plain turn with no overlay is still preset / song.
//   - Works in song PLAY too, where the plain knob is disabled: press+turn cannot happen by a brush,
//     and PLAY is exactly when the backing level matters.
//   - A press that turned is NOT a click and NOT a hold: g_sw_turned suppresses the menu click, the
//     2 s stats and the 5 s DFU, so dialling volume slowly can never drop the pedal into DFU.
//   - Turns in the first kQuickPressMs of a press are dropped: pushing a PEC11R can rock the shaft
//     a detent, which would otherwise turn a menu click into a volume nudge.
// Click order: HP -> BK -> CH1 -> CH2 -> HP (2026-12-06: CH1 = the preset's out.level, CH2 = ch2mon).
enum { QUICK_OFF = 0, QUICK_HP = 1, QUICK_BK = 2, QUICK_CH1 = 3, QUICK_CH2 = 4, QUICK_N = 5 };
static int                g_quick        = QUICK_OFF;
static uint32_t           g_quick_at     = 0;
static bool               g_sw_turned    = false;
static constexpr uint32_t kQuickIdleMs   = 2000;
static constexpr uint32_t kQuickPressMs  = 120;
static bool          g_oled_dirty = true;

// ⚠ TIMING INSTRUMENTATION. Several rounds of guessing at "the menu is stuck" produced fixes that
// each helped a little and none of which settled it. These record the WORST case seen for each
// stage of the foreground loop, so the next report says which one actually costs the time instead
// of us both reasoning about it. Reset with the `times` command.
static volatile uint32_t g_t_flush   = 0;   // us, worst oled_flush()
static volatile uint32_t g_t_render  = 0;   // us, worst menu_render()
static volatile uint32_t g_t_service = 0;   // us, worst backing_service()
static volatile uint32_t g_t_loop    = 0;   // us, worst whole iteration (work only)
// ⚠ PERIOD between iteration starts -- catches anything the work timer cannot, including
// System::Delay() and any stall between passes. If a hang shows here but not in g_t_loop, the time
// is going somewhere outside the instrumented work.
static volatile uint32_t g_t_period  = 0;   // ⚠ MILLISECONDS, not us -- see below
static volatile uint32_t g_t_wraps   = 0;   // discarded samples, evidence of the wrap

// ⚠ CPU LOAD, measured in the audio callback against the block period.
//
// "How much budget is left" is the question that decides whether the next feature fits, and it is
// the one thing no amount of listening can answer -- a chain at 95% sounds exactly like one at 40%
// right up until it does not, and then it is a dropout under a heavy strum rather than a gradual
// warning. Measured, it becomes a number on the home screen.
//
// ⚠ System::GetTick() deltas ARE wrap-safe -- it is the raw 32-bit counter and unsigned subtraction
// handles the wrap. That is NOT true of GetUs(), which divides the counter down and so wraps
// dirtily every ~21.5 s (see CLAUDE.md). Use ticks here, not microseconds.
static volatile float    g_cpu_avg = 0.f;   // % of the block period, smoothed
static volatile float    g_cpu_pk  = 0.f;   // worst single block since reset
static uint32_t          g_ticks_per_block = 0;

// Output peak, metered after everything -- the level actually leaving the pedal.
static volatile float g_out_peak = 0.f;

// ⚠ INPUT ENVELOPE, for the tuner's blank decision. g_peak cannot be used: the meter CONSUMES it
// (reads then zeroes), and in tuner mode the meter never runs. This is a separate follower with a
// fast attack and a slow release, read non-destructively.
static volatile float g_in_env = 0.f;

// ⚠ ENCODER INSTRUMENTATION. Timing is measurably fine (max period 26 ms) yet navigation is hard,
// so the next suspect is the INPUT rather than the loop: if one physical detent yields several
// counts, the menu jumps unpredictably no matter how fast the display is. `enc on` prints every
// increment as it is banked, so one click of the knob can be compared against what the code sees.
static volatile bool     g_enc_dbg   = false;
static volatile int32_t  g_enc_total = 0;
static volatile uint32_t g_enc_evts  = 0;
static volatile uint8_t  g_enc_raw  = 3;   // last raw (A<<1)|B, for the `enc` report
// ⚠ RAW PIN INSTRUMENTATION. Two decode fixes in a row each looked right and each left detents
// missing, so stop reasoning about the decode and measure the PINS. These separate three questions
// that have been running together:
//   tick=  did the sampler actually run, and at what rate  (10 kHz => ~50000 per 5 s)
//   trans= did the pins CHANGE STATE at all while the knob was turning
//   seen=  which of the four A/B states have EVER been observed
// trans=0 while turning is a joint or a pin, not firmware. trans large with cnt=0 is my logic.
// seen missing a state says one of A/B never moves -- which is a wiring answer, not a code one.
static volatile uint32_t g_enc_ticks = 0;
static volatile uint32_t g_enc_trans = 0;
static volatile uint8_t  g_enc_seen  = 0;   // bit N set = state N observed

// ⚠ Quarter steps per detent. A PEC11R with 24 detents / 24 pulses does a FULL cycle per click (4),
// but half-cycle variants exist that rest alternately at 11 and 00 -- on those, a 4 rule emits on
// every OTHER click, which looks exactly like "missing many". Runtime-settable with `encdet` so the
// question is answered on the bench in seconds instead of by another rebuild.
static volatile int8_t g_q_per_detent = 4;

// ⚠ LIVE PIN WATCH, for hunting a dry joint. `encwatch on` prints A/B whenever the pins change, so
// wiggling a suspect leg with the knob held still says immediately whether that pin is connected.
// Rate-limited in the foreground: at 10 kHz a bouncing contact would otherwise flood the console
// and the flood itself would hide the answer.
static volatile bool g_enc_watch = false;

// ⚠ OUR OWN QUADRATURE DECODE -- libDaisy's Encoder::Increment() cannot decode this encoder.
//
// libDaisy (src/hid/encoder.cpp) emits a step on ONE exact sample pattern:
//     A's last two samples == 0b10  AND  B's last two samples == 0b00
// -- a falling edge on A at the instant B has already read low for two consecutive samples. A
// PEC11R rests with both contacts OPEN (1,1) at every detent and runs
//     1,1 -> 0,1 -> 0,0 -> 1,0 -> 1,1
// through one click, so that pattern exists in exactly ONE of the four transitions, and only if the
// sampler happens to catch the intermediate states in that order. Turn slowly and contact bounce
// breaks the exact match; turn quickly and the states pass between samples. A narrow band of speeds
// in the middle works and nothing else does -- which is exactly the reported symptom, "have to turn
// at a very specific rate" (2026-09-06). Four rounds of display and timing fixes could not have
// helped, because the counts were never being produced.
//
// This is a full state-machine decode instead: every one of the four transitions is a quarter step
// and one detent is emitted per completed cycle. Contact bounce inside a cycle nets to zero (a
// reversal subtracts exactly what it added), so no debounce delay is needed and no speed is special.
static const int8_t kQuadStep[16] = {
    // index = (prev << 2) | cur, where state = (A << 1) | B
     0, -1, +1,  0,
    +1,  0,  0, -1,
    -1,  0,  0, +1,
     0, +1, -1,  0,
};

static GPIO    g_enc_a, g_enc_b;
static uint8_t g_q_prev = 0x03;
static uint8_t g_q_rest = 0x03;   // the state the knob sits in between detents, sampled at Init
static int8_t  g_q_sub  = 0;      // quarter steps accumulated within the current cycle
static int8_t  g_q_dir  = 1;      // last unambiguous direction, for skipped-state recovery

static int32_t EncoderPoll()
{
    const uint8_t cur = (uint8_t)((g_enc_a.Read() ? 2 : 0) | (g_enc_b.Read() ? 1 : 0));
    g_enc_raw         = cur;
    g_enc_ticks++;
    g_enc_seen |= (uint8_t)(1u << cur);
    if(cur == g_q_prev)
        return 0;
    g_enc_trans++;

    int8_t step = kQuadStep[(g_q_prev << 2) | cur];
    if(step == 0)
    {
        // ⚠ Both bits changed between samples, so a state was skipped -- unavoidable at any finite
        // sample rate on a fast turn. Direction is genuinely ambiguous here, so carry on in the
        // direction already established rather than discarding the movement. Discarding it is what
        // makes a fast spin do nothing at all.
        step = (int8_t)(2 * g_q_dir);
    }
    else
    {
        g_q_dir = (step > 0) ? 1 : -1;
    }
    g_q_sub  = (int8_t)(g_q_sub + step);
    g_q_prev = cur;

    // ⚠ A complete detent's worth of quarter steps, wherever it happens to land.
    if(g_q_sub >= g_q_per_detent)  { g_q_sub = 0; return +1; }
    if(g_q_sub <= -g_q_per_detent) { g_q_sub = 0; return -1; }

    // ⚠ Otherwise emit only back at the detent rest position: the click is complete when the
    // contacts are open again. Partial nudges that spring back produce nothing, and because the
    // accumulator is cleared here one detent can never produce two counts.
    if(cur != g_q_rest)
        return 0;

    int32_t out = 0;
    if(g_q_sub >= 2)
        out = +1;
    else if(g_q_sub <= -2)
        out = -1;
    g_q_sub = 0;
    return out;
}

// ⚠ Preset changes from the HOME screen are DEFERRED until the encoder settles.
//
// SelectPreset() reads a WAV off the SD card and re-initialises the convolver -- hundreds of
// milliseconds. Doing that on every detent made the pedal appear to hang for seconds when spinning
// through presets, and got noticeably worse the moment IR loading actually started working
// (2026-09-06): before that the load failed fast, so the cost was invisible.
//
// Turning now moves an index and repaints immediately; the load fires once the encoder has been
// still for kPresetSettleMs. Spin freely, and it commits where you stop.
static constexpr uint32_t kPresetSettleMs = 400;
static int      g_preset_pending = -1;      // -1 = nothing waiting
static int      g_preset_pending_ch = CH_A; // the channel the pending preset is for (focus at the turn)
static uint32_t g_preset_moved_at = 0;

// ⚠ The encoder is polled from the AUDIO CALLBACK, at a rock-steady 750 Hz.
//
// Polling it from the foreground loop meant an irregular ~300 Hz -- backing_service() alone may
// spend 2 ms, and an OLED flush far more -- and libDaisy's Encoder needs consistent sampling to
// decode quadrature. That irregularity is what made turns feel laggy and drop detents (2026-09-06).
// Debounce() is only a few GPIO reads and shifts, which is nothing against a 64-sample block.
//
// Increments accumulate here so none are lost between foreground passes; the loop drains it.
// The SWITCH is still read as a level in the foreground -- the press/hold distinction needs
// duration, not an edge, and Pressed() is now debounced at the callback's steady rate too.
static volatile int32_t g_enc_delta = 0;

// ⚠ THE ENCODER IS SAMPLED BY A 10 kHz TIMER, NOT BY THE AUDIO CALLBACK.
//
// The callback's 750 Hz is a 1.33 ms sample period, and a brisk flick of the wrist takes a PEC11R
// through a whole 11 -> 01 -> 00 -> 10 -> 11 cycle in less than that. When every intermediate state
// falls between two samples the detent is invisible: no counts, no evidence, nothing to decode.
// Measured 2026-09-06 -- with the decode finally correct (one count per detent, right direction,
// no over-counting) whole clicks still produced no line at all.
//
// TIM4 at 10 kHz gives 13 samples across a 1.33 ms window instead of one. It is unused by libDaisy
// (only PWMHandle touches TIM3/4/5) and costs a handful of GPIO reads per tick.
static TimerHandle g_enc_tim;

static void StallCheckTick(void);
static void EncTick(void*)
{
    StallCheckTick();
    int32_t d = EncoderPoll();
    if(d != 0)
    {
        g_enc_delta += d;
        g_enc_total += d;
        g_enc_evts++;
    }
}

// ---------------------------------------------------------------------------------------------
// Terminal command interface.
//
// ⚠ Restores the UART commands from the RP2350 build. dsp_chain_command() was already ported and
// handles every stage/param command -- it only ever needed a line of text delivered to it. Commands
// beat the encoder for anything diagnostic: the output goes to the terminal anyway, so having the
// request there too keeps question and answer in one place, and a keyboard beats a rotary encoder
// for typing a parameter value.
//
// The USB RX callback runs in interrupt context, so it does the minimum -- copy bytes into a line
// buffer and set a flag. Everything else happens in the foreground.
// ⚠ MONOTONIC MICROSECONDS for the foreground instrumentation. System::GetUs() is GetTick()
// DIVIDED DOWN, so its value rolls over at ~21.47e6 rather than at 2^32 and deltas across the
// rollover are wrong -- which is what the `w=` counter has been counting all along. The shim
// already accumulates raw tick deltas into a 64-bit counter for exactly this reason; borrow it
// rather than keeping two clocks with different bugs.
//
// ⚠ Declared here rather than including sd_daisy_shim.h, which #defines gpio_init/gpio_get and
// friends to Pico spellings -- harmless in sd_spi.c, a minefield in this file.
// ⚠ FOREGROUND ONLY (non-reentrant statics). Every call below is in the main loop.
extern "C" uint32_t tt_shim_now_us(void);
// sd_spi.h is clean C (no Pico spellings) but is normally reached through FatFs; USB drive mode
// talks to the card directly, before FatFs exists.
extern "C" bool     sd_init(void);
extern "C" uint32_t sd_sector_count(void);
extern "C" bool     sd_is_ready(void);
extern "C" void     sd_set_offline(void);   // card-reader drive mode: mark not-ready on card removal
extern "C" void     sd_pin_check(void);   // float/short test on the SD lines (for the `sdpins` command)
#ifdef TT_SD_SDMMC
extern "C" void     sd_set_verbose(bool v);
extern "C" uint32_t sd_last_error(void);   // native SDMMC driver only (audio/sd_sdmmc.c)
extern "C" bool     sd_park(void);         // native SDMMC driver only: park the card before a reset
#endif
// Raw GPIO shim (same path the SD bit-bang uses) -- for the `pindrive` static drive test.
extern "C" void     tt_shim_gpio_init(uint32_t pin);
extern "C" void     tt_shim_gpio_set_dir(uint32_t pin, int out);
extern "C" void     tt_shim_gpio_put(uint32_t pin, int value);
extern "C" void     tt_shim_gpio_pull_up(uint32_t pin);

// ⚠ 600, not 96 (2026-12-15): `fput data <hex>` carries 256 file bytes as 512 hex chars per line.
// ⚠ COMMAND LINE QUEUE (2026-12-15). Was ONE line buffer: while a line waited for the main loop (a pass
// can take ~28 ms during an OLED flush) every byte of the NEXT line was dropped silently — a studio slider
// drag on top of its level poll lost commands, and a Save's card write could lose a line. Now CMDQ_N lines
// queue (ISR fills slot g_cmdq_w, the foreground drains from g_cmdq_r); a full queue drops the line and
// counts it (`!! cmd queue full` on the console).
#define CMDQ_N 8
static char          g_cmdq[CMDQ_N][600];
static volatile int  g_cmdq_w    = 0; // slot being filled (ISR)
static volatile int  g_cmdq_r    = 0; // next slot to run (foreground)
static int           g_cmd_len   = 0; // ISR-only
static volatile bool g_cmd_skip  = false; // queue full: discard the rest of this line
static volatile uint32_t g_cmdq_drops = 0;

static void UsbRx(uint8_t* buf, uint32_t* len)
{
    for(uint32_t i = 0; i < *len; i++)
    {
        char  c    = (char)buf[i];
        char* line = g_cmdq[g_cmdq_w];
        if(c == '\r' || c == '\n')
        {
            if(g_cmd_len > 0 && !g_cmd_skip)
            {
                line[g_cmd_len] = 0;
                const int next = (g_cmdq_w + 1) % CMDQ_N;
                if(next == g_cmdq_r)
                    g_cmdq_drops++; // full: the line is lost (counted)
                else
                    g_cmdq_w = next;
            }
            g_cmd_len  = 0;
            g_cmd_skip = false;
        }
        else if(c == '\b' || c == 0x7f)
        {
            // ⚠ Terminals send a backspace character; they do not edit the line for us. Without
            // this a corrected typo arrives WITH the erased text still in it -- seen 2026-09-06 as
            // "? '\bk stat'", which reads as a parser fault rather than as a stray keystroke.
            if(g_cmd_len > 0)
                g_cmd_len--;
        }
        else if(g_cmd_len < (int)sizeof(g_cmdq[0]) - 1)
        {
            line[g_cmd_len++] = c;
        }
    }
}

// ⚠ TUNER RUNS IN THE FOREGROUND, NOT THE CALLBACK. Its autocorrelation is far too heavy for a
// 64-sample audio block -- running it inline caused heavy clipping and dropouts (2026-09-06). The
// callback only COPIES samples here, which is cheap; the foreground drains and analyses them.
// ⚠ A RING, not a fill-and-stop buffer. The first attempt stopped collecting once full and
// resumed only after the foreground drained it, so the tuner saw disjoint chunks with gaps --
// and autocorrelation needs CONTIGUOUS samples to find a period. That is why it engaged but never
// reported a note (2026-09-06), and why a backing track made it worse: more foreground work meant
// longer gaps.
static constexpr int    kTunRing = 4096;
static float            g_tun_buf[kTunRing];
static volatile int     g_tun_w  = 0;      // callback writes here
static int              g_tun_r  = 0;      // foreground reads here
static volatile bool    g_tun_ovf = false;
static TunerResult   g_tune     = {};      // raw, straight from the detector

// ⚠ TUNER STABILITY. The raw detector flickers in two ways, and they need different cures:
//
//   DROP-OUTS -- `valid` goes false between plucks, or on a decaying note, and the display blanks.
//   Cured by HOLDING the last good reading for kTunerHoldMs. A tuner that blanks every time the
//   string quietens is unusable precisely when you are listening hardest.
//
//   NOTE JUMPING -- an octave or semitone error on a single frame throws the whole display. Cured by
//   CONFIRMATION: a new note must be reported kNoteConfirm times running before it is accepted. One
//   bad frame can no longer move it.
//
// ⚠ And the needle itself is smoothed, but ONLY within a note: a genuine note change must snap, not
// glide, or the display lies about where you are while it catches up.
static TunerResult       g_tune_shown  = {};    // filtered -- this is what the screen draws
static uint32_t          g_tune_at     = 0;     // when g_tune_shown last took a real reading
static int               g_tune_cand   = -1;    // midi note awaiting confirmation
static int               g_tune_cand_n = 0;
// ⚠ THE BLANK CONDITION IS AUDIBILITY, NOT A STOPWATCH. A fixed timeout is always wrong in one
// direction: too short and it blanks while the note still rings, too long and it lingers after
// silence. So the hold EXTENDS while the input is still audible.
//
// ⚠ Two guards, because audibility alone is not safe either:
//   kTunerHoldMs  a floor -- hold at least this long even if the string is damped instantly, so a
//                 quick mute does not snatch the reading away before it can be read.
//   kTunerMaxMs   a ceiling -- hum, an open input or a noisy stage would otherwise clear the
//                 "audible" test forever and the display would never blank at all.
//
// ⚠ And this pairs with the band-limit rather than duplicating it: as a note decays the PITCH
// degrades before it becomes inaudible, which is the sweet spot the builder spotted. Bad readings
// are already refused upstream, so what stays on screen is the last GOOD one -- held for as long as
// you can still hear the string, and not updated with rubbish in the meantime.
static constexpr uint32_t kTunerHoldMs  = 2500;   // floor
static constexpr uint32_t kTunerMaxMs   = 8000;   // ceiling
// ⚠ Tracks the detector's own gate: blanking above it would hide readings the detector is still
// producing, and below it would hold a frozen display over silence.
#define kTunerAudible (tuner_min_rms() * 0.4f)
static constexpr uint32_t kTunerFadeMs  = 1200;   // grace AFTER the note goes inaudible
static uint32_t           g_tune_aud_at = 0;      // last moment the input was above kTunerAudible
static constexpr int      kNoteConfirm  = 2;
static constexpr float    kCentsSmooth  = 0.60f;  // ⚠ was 0.20 -- see below
// ⚠ 0.20 was set to calm the OLD single-needle display and is far too slow for this one. Estimates
// arrive every ~85 ms, so 0.20 settles in about 1.3 s: turn a peg and the lines lag visibly behind
// your hand. 0.60 settles in ~0.2 s. The segment quantisation (4 cents) does the anti-twitch work
// that the smoothing used to have to do, so the damping is no longer earning its cost.

// ⚠ BAND-LIMIT THE DETECTOR TO A GUITAR. This is what stops "E2 ... then A0 ... then blank".
//
// A0 is 27.5 Hz and E2 is 82.4 Hz -- almost exactly 3x. That is not a random misread, it is the
// classic autocorrelation failure: as the fundamental decays the detector locks onto a SUBHARMONIC,
// and E2/3 is A0 to within a few cents. No amount of confirmation fixes it, because the detector
// reports the subharmonic confidently and repeatedly.
//
// Refusing anything below a guitar's lowest string kills the whole family of errors outright: the
// subharmonics all land beneath the band. 60 Hz leaves room for drop tunings (drop D is 73.4 Hz)
// while sitting well above A0.
static constexpr float kTunerLoHz = 60.0f;
static constexpr float kTunerHiHz = 1400.0f;      // tuner.h decimates for <= ~1.5 kHz anyway

// ⚠ TUNER INSTRUMENTATION. Two wrong guesses at this freeze already (the gate, then the build), so
// stop reasoning about it and print what the detector actually produces and what happens to it.
// Every raw estimate, with the verdict: accepted, or rejected and why.
static volatile bool g_tune_dbg = false;

static void TunerAccept(const TunerResult& r, uint32_t now)
{
    if(!r.valid)
    {
        if(g_tune_dbg) TtPrintLine("  tun REJECT invalid (below gate %.4f?)", (double)tuner_min_rms());
        return;                                  // ⚠ hold the last reading; do not blank
    }
    if(r.freq_hz < kTunerLoHz || r.freq_hz > kTunerHiHz)
    {
        if(g_tune_dbg) TtPrintLine("  tun REJECT band %.1f Hz", (double)r.freq_hz);
        return;                                  // ⚠ subharmonic or junk -- see kTunerLoHz
    }

    if(r.midi != g_tune_shown.midi || !g_tune_shown.valid)
    {
        if(r.midi != g_tune_cand)
        {
            g_tune_cand = r.midi; g_tune_cand_n = 1;
            if(g_tune_dbg) TtPrintLine("  tun cand %s%d (%.1f Hz) n=1", r.name, r.octave, (double)r.freq_hz);
            return;
        }
        if(++g_tune_cand_n < kNoteConfirm)
        {
            if(g_tune_dbg) TtPrintLine("  tun cand n=%d", g_tune_cand_n);
            return;
        }
        g_tune_shown = r;                        // confirmed: snap, do not glide
        if(g_tune_dbg) TtPrintLine("  tun SNAP  %s%d %.1f Hz %+.1f c", r.name, r.octave,
                                    (double)r.freq_hz, (double)r.cents);
    }
    else
    {
        // ⚠ CLARITY-WEIGHTED SMOOTHING. Measured 2026-09-10: consecutive frames on a single
        // sustained E2 read -44, -29, -48, -20, -9, -37, -7 cents -- about +/-40 cents of jitter on
        // a note that is not moving. A fixed smoothing constant cannot fix that, because it treats a
        // clarity-0.56 estimate as equal to a clarity-0.99 one.
        //
        // ⚠ The detector already tells us which frames to believe. Weighting by clarity uses every
        // reading -- so the display still tracks a peg turn -- while letting the confident frames do
        // the moving and the doubtful ones barely nudge it. That is strictly better than discarding
        // low-clarity frames, which would just bring the drop-outs back.
        float w = (r.clarity - 0.5f) * 2.0f;      // 0.5 -> 0, 1.0 -> 1
        if(w < 0.f) w = 0.f;
        if(w > 1.f) w = 1.f;
        const float a = kCentsSmooth * (0.12f + 0.88f * w);
        g_tune_shown.cents   += a * (r.cents - g_tune_shown.cents);
        g_tune_shown.freq_hz += a * (r.freq_hz - g_tune_shown.freq_hz);
        g_tune_shown.clarity  = r.clarity;
        if(g_tune_dbg) TtPrintLine("  tun track %s%d raw %+.1f -> shown %+.1f c  clar %.2f a=%.2f",
                                    r.name, r.octave, (double)r.cents,
                                    (double)g_tune_shown.cents, (double)r.clarity, (double)a);
    }
    g_tune_cand = -1;
    g_tune_at   = now;
}

// Convolver partitioning, same as the Pico. Head block matches the audio block size so the
// low-latency path costs exactly one block.
static constexpr size_t kIrHeadBlock = 64;
static constexpr size_t kIrTailBlock = 512;

static constexpr size_t kBlock    = 64;   // FFT convolution wants a real block; 64 = 1.33 ms @ 48k
static constexpr size_t kWorkMax = 256;  // libDaisy's ceiling (kAudioMaxBufferSize/4). Sized to the
                                         // MAXIMUM, not to kBlock: if the hardware ever hands us a
                                         // bigger block than we asked for, a kBlock-sized buffer
                                         // would overflow silently and corrupt whatever follows.
static float            g_work[kWorkMax];

// ⚠ SEPARATE convolver output. TwoStageFFTConvolver::process(input, output, len) reads its input
// while writing its output -- passing the same buffer for both aliases them and the signal comes
// out silent. The Pico always used two buffers (s_dsp_in -> s_dsp_out); calling it in-place here
// was my error, and it only showed once an IR actually loaded and the convolver first ran.
static float            g_conv[kWorkMax];

// ⚠ USB AUDIO INTERFACE MODE (audio/usb_audio.h). Set once at boot from a footswitch gesture; the
// whole pedal runs as normal and the audio callback also streams the capture to the Mac. g_usb_wet
// snapshots the WET signal (processed guitar, no looper/backing) at the one instant it exists in the
// callback -- right after dsp_chain_process, before looper_process overwrites g_work.
// ⚠ In SDRAM, NOT DTCM. DTCMRAM is ~96% full and the stack grows down from its top (_estack), so
// every DTCM byte of .bss is a byte off the stack. Loading an IR (FFT re-init + FatFs + float
// snprintf) is the deepest stack path there is; a 1 KB buffer here was enough to tip it into a
// stack-overflow freeze on preset select (2026-11-09). Touched per-sample in the callback, which
// SDRAM handles fine (so do the backing ring and IR buffer). Only written when the host is recording.
static float            g_usb_wet[kWorkMax] __attribute__((section(".sdram_bss")));
static double           g_lvl_dry = 0.0, g_lvl_wet = 0.0;   // sum-of-squares accumulators for `levels`
static uint32_t         g_lvl_n   = 0;                       // samples accumulated since last `levels` read

// ⚠ USB REAMP inject (2026-11-12). The host streams a mono signal INTO the pedal over the iso-OUT
// endpoint; it is summed into the CHAIN INPUT (not the output) so the chain processes it exactly as it
// would the live piezo: chain_in = in[0]*live_level + reamp*reamp_level. Normal play = live1/reamp0;
// bit-exact A/B = live0/reamp1 (the recorded DRY replayed through the chain). Set with `reampmix`.
static volatile float   g_live_level  = 1.f;   // live piezo gain into the chain input
static volatile float   g_reamp_level = 0.f;   // USB reamp inject gain (0 = off, normal play)
static float            g_reamp_buf[kWorkMax]; // per-block reamp samples pulled from the OUT ring (DTCM)
// ⚠ STEREO REAMP (2026-12-09): the OUT stream's R channel = the recorded CH B (mic), injected into CH B's chain
// input exactly like L into CH A's: chain_in_b = in[1]*live_level + reamp_b*reamp_level. So a take's voice is
// re-processed live by CH B's CURRENT preset (tune voice presets from one take, hear it on the pedal outputs).
static float            g_reamp_buf_b[kWorkMax] __attribute__((section(".sdram_bss")));
static float            g_usb_dry[kWorkMax] __attribute__((section(".sdram_bss"))); // USB ch3 DRY = chain input
static float            g_chb[kWorkMax] __attribute__((section(".sdram_bss"))); // CH B DRY, raw in[1]: USB ch4 + the b meter. SDRAM like the other USB-capture buffers (keeps DTCM headroom for the stack)
static float            g_wb[kWorkMax];         // CH B WORK buffer: in -> [IR] -> chain -> out = CH B WET (USB ch5, summed into MAIN at unity)

// ⚠ DRY-BLEND on the IR (2026-09-25). The body IR is 100% wet and kills the pick-on-string CLACK
// along with the piezo quack. ChanIr::dry (0..1, from the preset's ir.dry or the menu) mixes a
// HIGH-PASSED slice of the dry signal back onto the wet: the HP corner (~2.5 kHz) lets the pick attack
// through while keeping the nasal quack (1..3 kHz) out. Only used when an IR is active.

// What the callback ACTUALLY receives, surfaced in the repeating summary line. ⚠ The boot report is
// routinely lost to USB CDC enumeration, so a number that only prints at boot is a number nobody
// reads -- which is how the block size stayed unverified while we guessed at it.
static volatile uint32_t g_cb_size = 0;
static volatile uint32_t g_cb_count = 0;

static volatile float    g_peak  = 0.f;   // peak |sample| since the display last read it
static volatile uint32_t g_clips     = 0;
static volatile bool     g_clip_recent = false;   // sticky until the splash shows it
// CH B's own copies (2026-12-07): the home meters follow the FOCUSED channel, so B needs a peak-hold
// and a sticky clip of its own. Raw in[1] -- clipping happens in the ADC, before any level control.
static volatile float    g_b_pk_hold      = 0.f;  // read-and-reset by the home screen
static volatile uint32_t g_b_clips        = 0;
static volatile bool     g_b_clip_recent  = false;
// ⚠ PHANTOM SETTLE MUTE (2026-12-19, builder): switching 48 V on (or off) charges the phantom feed + INA163
// coupling caps and the preamp swings rail to rail for a moment -- a loud pop on MAIN / headphones and ~1.2k
// clipped CH B samples (bench 2026-12-17). PhantomSet() arms this; the callback holds the OUTPUT silent, then
// fades back in, and does not count CH B clips meanwhile. USB capture (DRY/WET) stays raw -- honest data.
static constexpr int32_t kPhantomMuteSamples = 72000;  // 1.5 s at 48 kHz: ~5 tau of the phantom RC + boost soft-start
static constexpr int32_t kPhantomFadeSamples = 2400;   // last 50 ms of it = linear fade back in
static volatile int32_t  g_settle_mute    = 0;       // samples of mute left; written by PhantomSet, counted down in the callback

// ⚠ CH B LEVELS (2026-12-07, builder): no board strip any more. b.trim / b.mix (ex ch2gain / ch2mon) were
// DROPPED -- CH B is in.level -> chain -> out.level -> MAIN at unity, exactly like CH A, so every level
// lives in the preset and travels with the mic. An unused CH B is the `off` kind (power-on default).
static volatile float    g_b_peak = 0.f;   // CH B raw input peak envelope (= what USB ch4 records)

// One channel's IR stage, in place on `buf`: convolve (+ the HP'd dry blend) when the channel has an IR
// loaded AND its chain allows it (inst kind, not bypassed). Callback only.
static inline void ChanIrProcess(int ch, float* buf, size_t size)
{
    ChanIr& c = g_irc[ch];
    if(!c.active || !dsp_chain_ir_enabled(ch))
        return;
    c.conv.process(buf, g_conv, size);              // ⚠ NOT in-place -- see g_conv
    const float dry = c.dry;                        // one volatile read; the dry signal is still in buf
    if(dry > 0.f)
        for(size_t i = 0; i < size; i++)
            buf[i] = g_conv[i] + dry * biquad_process(&c.dry_hp, buf[i]);
    else
        for(size_t i = 0; i < size; i++)
            buf[i] = g_conv[i];
}

static void AudioCb(AudioHandle::InputBuffer in, AudioHandle::OutputBuffer out, size_t size)
{
    const uint32_t t_cb0 = System::GetTick();
    float          pk    = 0.f;

    g_cb_size = (uint32_t)size;
    g_cb_count++;
    if(size > kWorkMax)
        return;                             // refuse rather than overflow

    // USB capture is live only while the host has the audio stream open (SET_INTERFACE alt 1), so the
    // wet snapshot and the push below cost nothing on a pedal that is just being played.
    const bool usb_rec = usb_audio_streaming();

    // ⚠ USB REAMP: pull this block's reamp samples from the OUT ring and sum them into the chain input
    // below (additive mix per the routing convention). Only touches the ring while the host is streaming
    // AND a reamp level is set, so normal play pays nothing. Metering stays on the LIVE input (in[0]).
    const bool  reamp_on = tt_reamp_streaming() && g_reamp_level > 0.f;
    const float live_g   = g_live_level;
    const float reamp_g  = g_reamp_level;
    // ⚠ Always DRAIN the reamp ring whenever the host is streaming — even when NOT injecting (reamp_level
    // 0). The studio sends silence continuously, so a ring that's only drained while injecting idle-fills
    // to full (seen: fill=4096). Draining every block keeps it bounded/primed; the samples are only mixed
    // into the chain input when reamp_on.
    if(tt_reamp_streaming())
        tt_reamp_read(g_reamp_buf, g_reamp_buf_b, (uint32_t)size);

    // Meter the INPUT before any processing -- this is the front end's level, not the chain's.
    float ch2pk = 0.f;                          // CH B (AIN2 = in[1]) peak this block, for bring-up
    for(size_t i = 0; i < size; i++)
    {
        float a = fabsf(in[0][i]);
        if(a > pk)
            pk = a;
        if(a >= 0.99f)
        {
            g_clips++;
            g_clip_recent = true;
        }
        float a2 = fabsf(in[1][i]);             // CH B peak -- cheap, always on (the LIVE input, like CH A's)
        // CH B DRY = CH B's chain input, post reamp-mix (like CH A's g_work / USB DRY): live mic * live_level +
        // USB reamp R * reamp_level while reamping, else the raw in[1]. USB ch3 + the CH B chain read this.
        g_chb[i] = reamp_on ? (in[1][i] * live_g + g_reamp_buf_b[i] * reamp_g) : in[1][i];
        if(a2 > ch2pk)
            ch2pk = a2;
        if(a2 >= 0.99f && g_settle_mute <= 0)  // phantom switch-on burst is not a playing clip
        {
            g_b_clips++;
            g_b_clip_recent = true;
        }
        // chain input = live piezo * live_level + USB reamp * reamp_level (unchanged = in[0] when off)
        g_work[i] = reamp_on ? (in[0][i] * live_g + g_reamp_buf[i] * reamp_g) : in[0][i];
    }
    // CH2 input level envelope (fast attack / slow release, same shape as g_in_env) for the `ch2` readout.
    if(ch2pk > g_b_pk_hold) g_b_pk_hold = ch2pk;
    if(ch2pk > g_b_peak) g_b_peak = ch2pk;
    else                 g_b_peak += (ch2pk - g_b_peak) * 0.002f;
    // ⚠ USB ch3 DRY = the CHAIN INPUT (post reamp-mix), not the raw ADC. In normal play the chain input
    // IS in[0] (unchanged), but during a USB reamp this makes DRY show the REAMP SOURCE the chain is
    // processing — so the studio's DRY trace and the DRY↔WET transfer stay meaningful while reamping
    // (they were flat/subdued before, because DRY tracked the muted live input).
    if(usb_rec)
        for(size_t i = 0; i < size; i++)
            g_usb_dry[i] = g_work[i];
    if(pk > g_peak)
        g_peak = pk;
    // Fast attack, slow release (~0.7 s at 750 blocks/s) -- tracks a decaying string, not a transient.
    if(pk > g_in_env) g_in_env = pk;
    else              g_in_env += (pk - g_in_env) * 0.002f;

    // Encoder, at the callback's steady rate -- see g_enc_delta.
    // ⚠ The SWITCH only. A/B are sampled by TIM4 at 10 kHz -- see EncTick().
    g_enc.Debounce();

    // Copy for the tuner -- no analysis here. See g_tun_buf.
    if(g_tuner_on)
    {
        int w = g_tun_w;
        for(size_t i = 0; i < size; i++)
        {
            g_tun_buf[w] = g_work[i];
            w            = (w + 1) & (kTunRing - 1);
        }
        g_tun_w = w;
    }

    // Input trim — applied HERE, BEFORE the IR, so the signal order is input -> in -> IR -> EQ -> ... and
    // the studio panel shows `in` first. The IR is LINEAR, so trim-before-IR is tonally identical to the old
    // trim-after (in_process is a no-op now; the gain comes back via dsp_chain_in_gain, which returns 1.0
    // under bypass/off so bypass stays true unity). g_usb_dry (ch3) is captured upstream = raw, unaffected.
    const float in_g = dsp_chain_in_gain(CH_A);
    if(in_g != 1.0f)
        for(size_t i = 0; i < size; i++) g_work[i] *= in_g;

    // Then the IR, then the chain -- same order as the Pico build.
    ChanIrProcess(CH_A, g_work, size);
    dsp_chain_process(CH_A, g_work, (int)size);   // eq -> xfmr -> comp -> out (all off when bypassed)

    // ⚠ WET tap for USB ch 4 (CH A wet): the processed guitar ALONE, captured here because the next
    // two lines (looper, backing) fold their own audio into g_work. Cheap and only when recording.
    if(usb_rec)
        for(size_t i = 0; i < size; i++)
            g_usb_wet[i] = g_work[i];

    // Level accumulation for the `levels` command: RMS of DRY (raw in[0]) vs WET (processed g_work, pre
    // looper/backing) over the window since the last `levels` call — the honest loudness measure for gain
    // staging (peak meters mislead once the comp tames peaks). Cheap; always on.
    for(size_t i = 0; i < size; i++)
    {
        g_lvl_dry += (double)in[0][i] * in[0][i];
        g_lvl_wet += (double)g_work[i] * g_work[i];
    }
    g_lvl_n += size;

    // ⚠ CH B CHAIN (2026-12-07): in -> [IR, inst only] -> its kind's stages -> out, summed into MAIN at
    // unity -- BEFORE the looper, so a loop layer captures the stomp box / vocal too (it is part of what
    // the player heard). `ref` (IR-training mic) is processed for USB but NEVER summed: a room mic into
    // the amp is a feedback loop. `off` (power-on) is skipped entirely -- an empty XLR is ~+30 dB of
    // preamp hiss, and an unused second convolver costs nothing. A ref only runs while USB records.
    {
        const int bkind = dsp_chain_kind(CH_B);
        const bool bmain = (bkind == KIND_INST || bkind == KIND_VOICE);
        if(bmain || (bkind == KIND_REF && usb_rec))
        {
            const float bin_g = dsp_chain_in_gain(CH_B);
            for(size_t i = 0; i < size; i++) g_wb[i] = g_chb[i] * bin_g;
            ChanIrProcess(CH_B, g_wb, size);
            dsp_chain_process(CH_B, g_wb, (int)size);
            if(bmain)
                for(size_t i = 0; i < size; i++) g_work[i] += g_wb[i];
        }
        else if(usb_rec)
            for(size_t i = 0; i < size; i++) g_wb[i] = 0.f;    // off: USB ch5 = silence, not a stale block
    }

    // ⚠ Looper AFTER the chain, BEFORE the backing: a layer captures the sound the player heard,
    // and the loop is then a bed exactly like a backing track. Cheap when idle (one state read).
    looper_process(g_work, (int)size);

    // ⚠ Backing track mixes in AFTER the chain, exactly as on the Pico: it is already-produced
    // audio and must not be run through the IR, EQ or compressor. Putting the bed through the
    // guitar's processing would be both wrong and a waste of the budget.
    backing_mix(g_work, (int)size);

    // ⚠ TUNER MUTES THE OUTPUT, backing track included. That is what a tuner pedal does, and it is
    // what makes it usable on stage. Detection is unaffected: the tuner reads the INPUT, upstream of
    // everything here.
    if(g_tuner_on)
        for(size_t i = 0; i < size; i++)
            g_work[i] = 0.f;

    // PHANTOM SETTLE MUTE: silent while the 48 V feed settles, then a short linear fade back in.
    {
        int32_t m = g_settle_mute;
        if(m > 0)
        {
            for(size_t i = 0; i < size; i++)
            {
                const float g = (m > kPhantomFadeSamples) ? 0.f
                                : (m > 0 ? 1.f - (float)m / (float)kPhantomFadeSamples : 1.f);
                g_work[i] *= g;
                if(m > 0)
                    m--;
            }
            g_settle_mute = m;
        }
    }

    float opk = 0.f;
    for(size_t i = 0; i < size; i++)
    {
        const float v = g_work[i];
        out[0][i]     = v;                  // mono out to both channels
        out[1][i]     = v;
        const float a = fabsf(v);
        if(a > opk)
            opk = a;
    }
    if(opk > g_out_peak)
        g_out_peak = opk;

    // ⚠ SD RECORDER tap: MAIN = exactly what the out jack and the headphone amp were just handed (after
    // the tuner mute). Copies into an SDRAM ring only; the card is written from the foreground.
    // No-op unless a take is running.
    recorder_push(g_work, size);

    // ⚠ USB capture, SPLIT-STREAM (2026-12-10): stream 1 24-bit = CH A DRY (g_usb_dry) · CH B DRY (g_chb = CH B
    // chain input, post reamp-mix); stream 2 16-bit dithered = MAIN (g_work, final mix incl. backing + looper)
    // · CH A WET (g_usb_wet, snapshot above) · CH B WET (g_wb, its chain output incl. out.level; a `ref` = dry x
    // in.level; `off` = silence). No-op unless the host is recording. Never blocks.
    if(usb_rec)
        usb_audio_push(g_work, g_usb_dry, g_usb_wet, g_chb, g_wb, (uint32_t)size);

    // ⚠ Charged against the block PERIOD, not against wall time: what matters is the fraction of
    // each 1.33 ms slot this callback consumes, because that is what runs out.
    if(g_ticks_per_block == 0)
        g_ticks_per_block = (uint32_t)((uint64_t)System::GetTickFreq() * size / 48000u);
    if(g_ticks_per_block)
    {
        const uint32_t used = System::GetTick() - t_cb0;      // wrap-safe, see g_cpu_avg
        const float    pct  = 100.f * (float)used / (float)g_ticks_per_block;
        if(pct >= 0.f && pct < 400.f)       // discard nonsense rather than report a fiction
        {
            g_cpu_avg += 0.02f * (pct - g_cpu_avg);           // ~50-block time constant
            if(pct > g_cpu_pk)
                g_cpu_pk = pct;
        }
    }
}

// Inputs that read LOW when active. Encoder C and SW2 go to the DGND rail, and the footswitches
// ground their signal line, so every one of these needs an internal pull-up.
struct Input
{
    const char* name;
    uint8_t     pin;
    GPIO        gpio;
    bool        last;
    uint32_t    down_at;     // ms when pressed; 0 = not pressed
    uint8_t     hold_level;  // 0 none · 1 hold fired · 2 long hold fired, for this press
};

// ⚠ FOOTSWITCH TAP / HOLD / LONG HOLD. Both holds are recognised WHILE the switch is down, at their
// thresholds, so neither waits for the release; a tap is a release before the first threshold.
// No dead zone: release < 0.8 s = tap · 0.8-1.5 s = hold · >= 1.5 s = long hold (fires while
// held, like DFU). Chosen over double-tap so the timing-critical tap -- rec/play on the beat --
// never has to wait to be disambiguated (same reasoning as the encoder's long-press note above).
// The bypass switch in NORMAL mode keeps acting on the PRESS edge: that is the A/B the project
// turns on and it must be instant.
static constexpr uint32_t kFswHoldMs     = 800;
static constexpr uint32_t kFswLongHoldMs = 1500;

// ⚠ FOOTSWITCHES ONLY. A/B/SW moved to libDaisy's Encoder, which does the quadrature decoding --
// the raw-GPIO monitoring proved those three joints during bring-up and has done its job.
static Input inputs[] = {
    {"footsw bypass", tt::kFswBypass, {}, true, 0, 0},
    {"footsw tuner", tt::kFswTuner, {}, true, 0, 0},
};
constexpr size_t kNumInputs = sizeof(inputs) / sizeof(inputs[0]);

static const char* BoardName(DaisySeed::BoardVersion v)
{
    switch(v)
    {
        case DaisySeed::BoardVersion::DAISY_SEED: return "Daisy Seed (rev4)";
        case DaisySeed::BoardVersion::DAISY_SEED_1_1: return "Daisy Seed 1.1";
        case DaisySeed::BoardVersion::DAISY_SEED_2_DFM: return "Daisy Seed 2 DFM";
        case DaisySeed::BoardVersion::DAISY_SEED_1_2: return "Daisy Seed 1.2";
        case DaisySeed::BoardVersion::DAISY_SEED_3: return "Daisy Seed3";
        default: return "unknown";
    }
}

// ---------------------------------------------------------------------------------------------
// Test 1 — board identity.
// Seed3 is detected at RUNTIME (PH6 tied to GND), not by a compile-time define. If this reports
// anything else, libDaisy will configure the wrong codec and every audio result would be junk.
static bool CheckBoard()
{
    auto v = hw.CheckBoardVersion();
    TtPrintLine("  detected: %s", BoardName(v));
    return v == DaisySeed::BoardVersion::DAISY_SEED_3;
}

// ---------------------------------------------------------------------------------------------
// ⚠ I2C BUS RECOVERY — run BEFORE i2c.Init (and again if the OLED does not answer).
//
// The PCB's 4-pin I2C OLED has NO RES pin: the D13 reset pulse below reaches nothing, so the SH1106
// is only reset by a POWER cycle. A warm reset (`dfu` → flash → app start, NVIC reset, watchdog)
// restarts the MCU while the panel stays powered — and if that lands mid-byte the SH1106 can be left
// holding SDA LOW, waiting for clocks that never come. The new firmware's scan then finds nothing
// and the panel keeps showing the old firmware's last frame. Seen 2026-12-14: OLED frozen after a
// DFU flash while audio, USB and the console all ran — only a power cycle recovered it.
//
// The standard cure (I2C spec §3.1.16): drive SCL by hand, up to 9 clocks until the slave releases
// SDA, then a STOP. Harmless on an idle bus (the slaves see a STOP and nothing else).
static void I2cBusRecover()
{
    GPIO scl, sda;
    scl.Init(tt::P(tt::kOledScl), GPIO::Mode::OPEN_DRAIN, GPIO::Pull::PULLUP);
    sda.Init(tt::P(tt::kOledSda), GPIO::Mode::OPEN_DRAIN, GPIO::Pull::PULLUP);
    sda.Write(true);
    scl.Write(true);
    System::DelayUs(10);
    for(int i = 0; i < 9 && !sda.Read(); i++)
    {
        scl.Write(false);
        System::DelayUs(5);
        scl.Write(true);
        System::DelayUs(5);
    }
    // STOP: SDA low → high while SCL is high.
    scl.Write(false);
    System::DelayUs(5);
    sda.Write(false);
    System::DelayUs(5);
    scl.Write(true);
    System::DelayUs(5);
    sda.Write(true);
    System::DelayUs(10);
    // ⚠ Hand the pins BACK to I2C1 here (AF4, open-drain) -- do NOT just DeInit them. HAL_I2C_Init only
    // runs MspInit (which sets the alternate function) while the handle's state is RESET, i.e. on the
    // FIRST init. Every later I2CHandle::Init leaves the pins as they are, so a recovery that released
    // them left the whole bus dead (OLED and the HP amp both vanished from the scan, 2026-12-14).
    GPIO_InitTypeDef gi = {};
    gi.Mode      = GPIO_MODE_AF_OD;
    gi.Pull      = GPIO_NOPULL;
    gi.Speed     = GPIO_SPEED_FREQ_LOW;
    gi.Alternate = GPIO_AF4_I2C1;
    gi.Pin       = daisy::GetHALPin(tt::P(tt::kOledScl));
    HAL_GPIO_Init(daisy::GetHALPort(tt::P(tt::kOledScl)), &gi);
    gi.Pin       = daisy::GetHALPin(tt::P(tt::kOledSda));
    HAL_GPIO_Init(daisy::GetHALPort(tt::P(tt::kOledSda)), &gi);
}

// ---------------------------------------------------------------------------------------------
// Test 2 — I2C bus scan.
// Proves the OLED's converted links, its address strap, and the two cut-and-jumper power runs, in
// one shot and WITHOUT any display driver. A blank screen cannot tell a bad link from a driver
// bug; an address answering can.
static bool ScanI2c(I2CHandle& i2c)
{
    int  found      = 0;
    bool saw_target = false;

    for(uint8_t addr = 0x08; addr < 0x78; addr++)
    {
        // Zero-length write is the standard probe: it addresses the device and looks for the ACK
        // without writing a register. libDaisy takes 7-BIT addresses and shifts internally.
        if(i2c.TransmitBlocking(addr, nullptr, 0, 10) == I2CHandle::Result::OK)
        {
            TtPrintLine("  responder at 0x%02X%s",
                         addr,
                         addr == tt::kOledI2cAddr ? "   <- OLED, as expected" : "");
            found++;
            if(addr == tt::kOledI2cAddr)
                saw_target = true;
        }
    }

    if(found == 0)
        TtPrintLine("  NOTHING on the bus.");
    if(!saw_target)
    {
        // 0x3D is the same display with DC strapped high instead of low — a wrong-rail jumper,
        // not a dead module. Worth calling out by name so it is not mistaken for a bus fault.
        TtPrintLine("  0x%02X did not answer.", tt::kOledI2cAddr);
        TtPrintLine("  If 0x3D answered, the DC strap went to +3V3D instead of ground.");
        TtPrintLine("  If nothing answered, check the row 19 (GND) and row 20 (VCC) jumpers first");
        TtPrintLine("  -- they are the only OLED pins needing a cut AND a jumper.");
    }
    return saw_target;
}

// ---------------------------------------------------------------------------------------------
// Headphone monitor — TPA6130A2 (I2C 0x60, on the OLED bus). It powers up with the amps OFF, mutes
// ON and volume at −59.5 dB, so it is silent until configured. Input is AOUT1 (the main out), fed
// dual-mono, so we run the chip in DUAL-MONO mode (left input → both ears). Register map (datasheet
// Table 3/4): reg 0x01 Control = HP_EN_L(7) HP_EN_R(6) Mode[5:4] (01=dual-mono) SWS(0); reg 0x02 =
// Mute_L(7) Mute_R(6) Volume[5:0] (6-bit audio taper, 0x00=−59.5 dB … 0x3F=+4 dB).
static const uint8_t kHpAmpAddr = 0x60;       // 7-bit I2C
static uint8_t        g_hp_vol  = 45;          // 45 (0x2D) ≈ −4 dB — default since 2026-11-27 (was 0x1C = 28, too quiet); `hpvol`/menu to adjust
static bool           g_hp_on   = true;

static void HpWrite(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    g_i2c_h.TransmitBlocking(kHpAmpAddr, b, 2, 100);
}

static void HpAmpApply(void)
{
    HpWrite(0x01, g_hp_on ? 0xD0 : 0x00);      // 0xD0 = HP_EN_L|HP_EN_R, dual-mono (Mode=01), SWS=0
    HpWrite(0x02, g_hp_vol & 0x3F);            // mute bits 7:6 = 0 (unmuted) + 6-bit volume
}

// ⚠ VERIFIED APPLY (2026-12-07): on one boot the amp silently missed its config -- chain fine, meters
// moving, headphones dead until `hp on` was re-sent. A write is fire-and-forget, and the amp powers
// up OFF + muted, so a lost write = silence. Read both registers back and re-apply until they match.
// true = amp holds what we asked for.
static bool HpAmpVerify(void)
{
    uint8_t r1 = 0xFF, r2 = 0xFF;
    if(g_i2c_h.ReadDataAtAddress(kHpAmpAddr, 0x01, 1, &r1, 1, 20) != I2CHandle::Result::OK
       || g_i2c_h.ReadDataAtAddress(kHpAmpAddr, 0x02, 1, &r2, 1, 20) != I2CHandle::Result::OK)
        return false;
    return (r1 & 0xF0) == (g_hp_on ? 0xD0 : 0x00) && r2 == (g_hp_vol & 0x3F);
}
static bool HpAmpApplyVerified(int tries)
{
    for(int i = 0; i < tries; i++)
    {
        HpAmpApply();
        if(HpAmpVerify())
            return true;
        System::Delay(10);
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// CH B / XLR bring-up hooks (2026-11-21). The firmware has NO CH2 signal path yet — these are the
// two things needed to validate the combo input + 48 V phantom on the bench (g_ch2_mon / g_ch2_peak
// are declared up by the callback, which touches them):
//   1. phantom enable on D26 (PH_EN) — drive HIGH = phantom ON. Default OFF (a dynamic/ribbon mic
//      can be damaged by phantom). The LM2577 boost only powers up when this GPIO is high.
//   2. a raw CH2 monitor — the codec's 2nd input (AIN2 = in[1]) summed into the main out, so the
//      hi-Z 1/4" jack OR the INA163 mic-preamp output can be HEARD/recorded without a scope.
// Both are deliberately dumb/raw: no DSP, no mode machine — just enough to prove the analog block.
static GPIO           g_phantom_en;            // D26 PH_EN (output; HIGH = phantom on)
static bool           g_phantom_on  = false;   // default OFF (safety)
static bool           g_phantom_ready = false; // GPIO initialised (boot); writes before then are latched only
static bool           g_phantom_want  = false; // CH B's preset asks for 48 V (phantom: on) -- NOT the same as on

// ⚠ PHANTOM NEVER TURNS ON BY ITSELF (builder, 2026-12-07). Cycling presets with a dynamic or ribbon mic
// plugged in must not be able to put 48 V on it -- and a settle delay is no safeguard. So:
//   - loading a CH B preset can only turn phantom OFF. A preset with `phantom: on` sets g_phantom_want;
//   - turning it ON is a deliberate, confirmed action: the menu's 48V row (confirm screen, NO by
//     default) or the console `phantom on`;
//   - it STAYS on only across a direct switch to another preset that also wants it (the mic it was
//     armed for is still the one plugged in). Any non-phantom preset in between drops it.
//   - boot, return-from-Sync and song picks therefore never energise it.
//   - ⚠ ON IS REFUSED unless CH B's loaded preset WANTS it (voice/ref + `phantom: on`), 2026-12-10. The gate
//     lives HERE so every path -- menu 48V row, quick 48V, console `phantom on`, the studio -- gets it.
//     A dynamic/ribbon mic on a preset without `phantom: on` can't get 48 V from anywhere.
// One setter so the GPIO and the state can never disagree. Returns false if ON was refused.
static bool PhantomSet(bool on)
{
    if(on && !g_phantom_want)
    {
        TtPrintLine("  phantom refused: CH B preset has no `phantom: on` (voice/ref only)");
        return false;
    }
    if(on != g_phantom_on)
    {
        TtPrintLine("  phantom 48V -> %s", on ? "ON  (condenser only -- NO dynamic/ribbon mic!)" : "off");
        if(g_phantom_ready)
            g_settle_mute = kPhantomMuteSamples;   // mute the output BEFORE the GPIO moves (no pop on MAIN/HP)
    }
    g_phantom_on = on;
    if(g_phantom_ready)
        g_phantom_en.Write(on);
    return true;
}

// ---------------------------------------------------------------------------------------------
// Test 4 — microSD bus, by bit-banged SPI CMD0.
//
// ⚠ BIT-BANGED DELIBERATELY. The breakout presents a FIXED pin order that matches no hardware SPI
// instance on the Seed3 (§3b), so there is no peripheral to use. These are plain GPIOs.
//
// This sends CMD0 (GO_IDLE_STATE) and reads the R1 response. That exercises CS, SCK, MOSI and MISO
// in one shot, and the FAILURE MODES ARE DISTINGUISHABLE, which is the whole point:
//
//   0x01  card is in idle state  -> the bus works end to end
//   0xFF  all ones, no response  -> nothing driving MISO: no card, or CS/SCK/MOSI not reaching it
//   0x00  all zeros              -> ⚠ MISO STUCK LOW. On the Pico build this exact reading was a
//                                  solder bridge from MISO to ground, misread for hours as "card
//                                  not responding" ([[project_sd_card_pinout]]). Meter D6 to GND
//                                  before blaming the card or the module.
//
// ⚠ Breakout silkscreen is CARD-referenced: its "DO" is the card's data OUT = MISO at the host, and
// "DI" is data IN = MOSI. Wiring them by name is how they end up swapped.
static GPIO    sd_cs, sd_sck, sd_mosi, sd_miso, sd_cd;
static uint8_t g_sd_r1 = 0xFF;   // last CMD0 response, shown in the periodic summary
static bool    g_sd_cd = false;  // card-detect level, ditto

// Slow clock on purpose: cards must be initialised at 100-400 kHz, not at full speed.
static void SdClk(bool v)
{
    sd_sck.Write(v);
    System::DelayUs(2);
}

static uint8_t SdByte(uint8_t out)
{
    uint8_t in = 0;
    for(int i = 7; i >= 0; i--)
    {
        sd_mosi.Write((out >> i) & 1);
        SdClk(true);                            // mode 0: sample on the rising edge
        in = (uint8_t)((in << 1) | (sd_miso.Read() ? 1 : 0));
        SdClk(false);
    }
    return in;
}

static bool TestSd()
{
#ifdef TT_SD_SDMMC
    // ⚠ SDMMC build: NO bit-bang CMD0. A CMD0 with CS (= DAT3) low drops the card into SPI mode until
    // the next VDD power cycle, which would make the native driver fail. Run a real SD-mode identify.
    {
        static GPIO cd;
        cd.Init(tt::P(tt::kSdCd), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
        System::Delay(10);
        g_sd_cd = cd.Read();
        TtPrintLine("  card detect (D%d): %s", tt::kSdCd, g_sd_cd ? "HIGH" : "LOW");
        sd_set_verbose(true);                    // prints type / size / bus width / divider
        const bool ok = sd_init();
        sd_set_verbose(false);
        g_sd_r1 = ok ? 0x01 : 0xFF;              // keep `status` semantics: 0x01 = card alive
        if(!ok)
            TtPrintLine("  SDMMC identify FAILED (err=0x%08lX) -- no card, or try SD_SDMMC_DIV=8 / SD_SDMMC_1BIT=1",
                         (unsigned long)sd_last_error());
        return ok;
    }
#endif
    sd_cs.Init(tt::P(tt::kSdCs), GPIO::Mode::OUTPUT);
    sd_sck.Init(tt::P(tt::kSdSck), GPIO::Mode::OUTPUT);
    sd_mosi.Init(tt::P(tt::kSdMosi), GPIO::Mode::OUTPUT);
    sd_miso.Init(tt::P(tt::kSdMiso), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
    sd_cd.Init(tt::P(tt::kSdCd), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
    System::Delay(10);                          // settle the pull-ups before the first read

    g_sd_cd = sd_cd.Read();
    TtPrintLine("  card detect (D%d): %s", tt::kSdCd, g_sd_cd ? "HIGH" : "LOW");

    // Power-up: >=74 clocks with CS HIGH and MOSI high, before the card will talk at all.
    sd_cs.Write(true);
    sd_sck.Write(false);
    for(int i = 0; i < 10; i++)
        SdByte(0xFF);

    // CMD0 (GO_IDLE_STATE), with its fixed CRC. CRC matters here: it is still checked in SPI mode
    // until CMD59 turns checking off.
    sd_cs.Write(false);
    const uint8_t cmd0[] = {0x40, 0x00, 0x00, 0x00, 0x00, 0x95};
    for(size_t i = 0; i < sizeof(cmd0); i++)
        SdByte(cmd0[i]);

    uint8_t r = 0xFF;
    for(int i = 0; i < 16 && r == 0xFF; i++)
        r = SdByte(0xFF);

    sd_cs.Write(true);
    SdByte(0xFF);                               // release: the card needs a clock to let go of MISO

    g_sd_r1 = r;
    TtPrintLine("  CMD0 response: 0x%02X", r);
    if(r == 0x01)
        return true;
    if(r == 0x00)
        TtPrintLine("  ⚠ ALL ZEROS = MISO stuck low. Meter D%d to GND before suspecting the card.",
                     tt::kSdMiso);
    else if(r == 0xFF)
        TtPrintLine("  no response -- card absent, or CS/SCK/MOSI not reaching the module.");
    else
        TtPrintLine("  unexpected -- card answered but not with idle state.");
    return false;
}

// 128x64 with Font_6x8 gives 8 rows of 21 characters. Everything a person needs while the board is
// running on 9 V with no console must fit here.
static void OledLine(int row, const char* text)
{
    oled_text(0, row * 8, text);
}

// Home screen. ⚠ SETTINGS, not diagnostics -- the bring-up checks have served their purpose and
// live in the terminal now. What a player needs at a glance is which preset and IR are live, whether
// the chain is engaged, the input level, and gain reduction.
// ⚠ BOOT SPLASH / PROGRESS. The bootloader copies the app into SRAM and Init() brings up the SDRAM
// before a single pixel is possible, so the panel genuinely cannot light instantly. But everything
// AFTER the display comes up -- microSD, presets, the IR read, the backing scan -- is the slow part,
// and until now all of it was dead screen time: ~5 s of "is this thing even on?".
//
// Showing the stage turns that into visible progress. ⚠ And it is a diagnostic, not decoration: if
// boot ever hangs, the last stage on the panel says exactly where, with no console attached. That is
// the same reasoning as the LED boot signal, at a finer grain.
static int           g_boot_step  = 0;
static constexpr int kBootSteps   = 6;

static void OledBoot(const char* stage)
{
    if(!oled_ok)
        return;
    oled_clear();
    oled_text(31, 0, "Tone Trixie");
    oled_text(46, 16, "Seed3");
    oled_text(0, 40, stage);
    if(g_boot_step < kBootSteps)
        g_boot_step++;
    oled_bar(0, 56, 128, 8, (float)g_boot_step / (float)kBootSteps);
    oled_flush();
}

// =====================================================================================================
// SONG MODE -- a set list on the card (/tonetrix/songs.txt), driven entirely from the footswitches.
//
// Three states, tuner hold steps FORWARD, bypass (long) hold steps BACK:
//
//   NORMAL ──tuner hold──▶ SONG SELECT ──tuner hold──▶ SONG PLAY
//      ▲                       │  ▲                       │
//      └────bypass hold────────┘  └──────bypass hold──────┘
//
//   SONG SELECT   left tap = previous · right tap = next  (each step loads the preset, so the
//                 sound is audible before committing) · right hold = select → PLAY ·
//                 left hold = back to NORMAL
//   SONG PLAY     RIGHT PRESS = start / stop the backing (the beat-critical action, on the press
//                 edge, on the dominant foot) · left LONG hold = back to SELECT ·
//                 encoder turn = step songs
//
// ⚠ LEFT = the bypass switch, RIGHT = the tuner switch, as the player faces the pedal. In song mode
// the switches are named by SIDE, not by their normal-mode job: the beat-critical action goes on
// the right (dominant) foot, everything that can afford a less-practised foot goes on the left.
// The press edge, not the release: a foot LANDING is timed like a stomp; a lift is not.
//
// ⚠ NO DSP BYPASS ANYWHERE IN SONG MODE. That is a bench A/B gesture and lives in normal mode
// only. A song is a sound; picking it engages the chain.
//
// A song is a name, a preset (by name) and a backing track (a file in /tonetrix/backing). The
// looper (`type: looping`) will fill PLAY's gaps -- right press = rec/play/overdub, right hold =
// undo a layer, left tap = stop, left hold = clear -- without touching SELECT or the outer moves.
enum class SongState : uint8_t { Off, Select, Play };
static SongState g_song      = SongState::Off;
static int       g_song_idx  = 0;
static char      g_song_msg[22] = "";   // one-line status ("no backing", "preset?") on the song screen

static int FindPresetByName(const char* nm)
{
    if(!nm || !*nm)
        return -1;
    for(int i = 0; i < g_preset_count; i++)
        if(strcasecmp(dsp_chain_preset_name(i), nm) == 0)
            return i;
    return -1;
}

// Backing files are listed by name (backing_name), which may or may not carry ".wav"; match either.
static int FindBackingByName(const char* nm)
{
    if(!nm || !*nm)
        return -1;
    for(int i = 0; i < backing_count(); i++)
    {
        const char* b = backing_name(i);
        if(strcasecmp(b, nm) == 0)
            return i;
        const size_t lb = strlen(b), ln = strlen(nm);
        if(lb + 4 == ln && strncasecmp(b, nm, lb) == 0 && strcasecmp(nm + lb, ".wav") == 0)
            return i;
        if(ln + 4 == lb && strncasecmp(b, nm, ln) == 0 && strcasecmp(b + ln, ".wav") == 0)
            return i;
    }
    return -1;
}

static void SelectPreset(int ch, int idx);
// Crash-instrumentation breadcrumb phases + helpers (defined with the fault/watchdog block below, but
// used earlier from the preset/IR/card-load path, so declared here).
enum {
    PH_IDLE        = 0,
    PH_SD_READ     = 2,   // reading an IR WAV off the card (bit-bang SPI, blocking)
    PH_IR_INIT     = 3,   // re-initialising the convolver under the running callback
    PH_PRESET      = 4,   // inside SelectPreset (overall)
    PH_CARD_RELOAD = 5,   // full card (re)load on insert
};
extern "C" const char* const tt_build_id;   // build_id.c -- unique per link; ELF archived as elf_archive/<id>.elf
static inline void CrashPhase(uint32_t p);
#define CRUMB() (RTC->BKP25R = (uint32_t)__LINE__)   // fine breadcrumb -- see StallCheckTick
static inline void WatchdogKick(void);

// Make song i current: stop whatever is playing, load its preset, engage the chain. Does NOT start
// the backing -- that is PLAY's bypass tap, so a song is armed here and started on the beat.
static void SongPick(int i)
{
    const int n = tt_store_song_count();
    if(n <= 0)
        return;
    while(i < 0)  i += n;
    while(i >= n) i -= n;
    if(backing_playing())
        backing_stop();
    g_song_idx    = i;
    g_song_msg[0] = 0;

    // a.preset / b.preset overrides (both normally absent for A: the preset belongs to the guitar). A
    // song you sing names its b.preset, so CH B switches to voice by itself when the song is picked.
    for(int ch = 0; ch < TT_N_CH; ch++)
    {
        const char* pr = tt_store_song_preset(ch, i);
        if(!*pr)
            continue;
        const int p = FindPresetByName(pr);
        if(p >= 0)
        {
            if(p != g_preset_idx[ch])
                SelectPreset(ch, p);
        }
        else if(!g_song_msg[0])
            snprintf(g_song_msg, sizeof(g_song_msg), "%c.preset? %s", dsp_chain_ch_letter(ch), pr);
    }
    g_dsp_bypass = false;
    if(g_phantom_want && !g_phantom_on && !g_song_msg[0])
        snprintf(g_song_msg, sizeof(g_song_msg), "48V? arm in menu");   // never auto-on, even in a song
    if(*tt_store_song_backing(i) && FindBackingByName(tt_store_song_backing(i)) < 0 && !g_song_msg[0])
        snprintf(g_song_msg, sizeof(g_song_msg), "backing not found");
    // The looper is per song: stepping to another song discards the loop (session-lifetime, and a
    // loop belongs to the song it was played in). A looping song arrives EMPTY with its tempo set.
    looper_reset();
    if(tt_store_song_type(i) == TT_SONG_LOOPING)
        looper_set_tempo(tt_store_song_bpm(i), tt_store_song_bars(i));
    g_oled_dirty = true;
    TtPrintLine("  >> SONG %d/%d %s%s", i + 1, n, tt_store_song_name(i),
                 tt_store_song_type(i) == TT_SONG_LOOPING ? " [looping]" : "");
}

static bool SongIsLooping(void) { return tt_store_song_type(g_song_idx) == TT_SONG_LOOPING; }

static void SongStartStop(void)
{
    if(backing_playing())
    {
        backing_stop();
        TtPrintLine("  >> song STOP");
    }
    else
    {
        const int b = FindBackingByName(tt_store_song_backing(g_song_idx));
        if(b < 0)
            snprintf(g_song_msg, sizeof(g_song_msg), "no backing track");
        else if(backing_play(b) != 0)
            snprintf(g_song_msg, sizeof(g_song_msg), "backing failed");
        else
        {
            g_song_msg[0] = 0;
            TtPrintLine("  >> song START %s", backing_name(b));
        }
    }
    g_oled_dirty = true;
}

static void SongGo(SongState to)
{
    if(to == g_song)
        return;
    if(backing_playing())
        backing_stop();                     // leaving PLAY, or leaving song mode: nothing keeps running
    if(to != SongState::Play)
        looper_reset();                     // loops are discarded on the way out (session-lifetime)
    g_song       = to;
    g_oled_dirty = true;
    switch(to)
    {
        case SongState::Select:
            g_tuner_on = false;
            if(tt_store_song_count() > 0)
                SongPick(g_song_idx);       // arrive on the last song, preset loaded
            else
                snprintf(g_song_msg, sizeof(g_song_msg), "no songs.txt on card");
            TtPrintLine("  >> SONG SELECT (%d song(s))", tt_store_song_count());
            break;
        case SongState::Play:
            g_song_msg[0] = 0;
            TtPrintLine("  >> SONG PLAY %s", tt_store_song_name(g_song_idx));
            break;
        case SongState::Off:
            TtPrintLine("  >> song mode off");
            break;
    }
}

// The song screen. Page-aligned like the home screen; the only row that changes on its own is the
// play state, so a running song costs one page per refresh.
// The song screen. Page-aligned like the home screen (y = 0, 16, 40, 48, 56).
//
//   SELECT 3/6            PLAY 5/6
//   Blues Slide 92        Jam 100
//   (9x16 name)           (9x16 name)
//   P tanglewood-slide    P tanglewood-slide
//   bk blues92            PLAY L2 100bpm 2.3      <- state · layers · bpm · bar.beat
//   [status]              [====|====|====|====]    <- bars x 4 beats, head filled to the current beat
//
// No switch legend: the switches are labelled on the box. That buys the bottom row.
static void OledSong(void)
{
    if(!oled_ok)
        return;
    char buf[26];
    oled_clear();
    const int  n       = tt_store_song_count();
    const bool play    = (g_song == SongState::Play);
    const bool looping = (n > 0) && tt_store_song_type(g_song_idx) == TT_SONG_LOOPING;
    // Top line: state, position, then the same BYP/ON + cpu% the home screen shows, right-justified
    // in the 21-column row (6x8 font, 128 px) so it reads the same wherever the eye is used to it.
    snprintf(buf, sizeof(buf), "%s %d/%d%s", play ? "PLAY" : "SELECT", n ? g_song_idx + 1 : 0, n,
             recorder_active() ? " REC" : "");
    oled_text(0, 0, buf);
    snprintf(buf, sizeof(buf), "%s %2d%%", g_dsp_bypass ? "BYP" : " ON", (int)(g_cpu_avg + 0.5f));
    oled_text(128 - 6 * (int)strlen(buf), 0, buf);
    if(n > 0)
    {
        oled_text15x(0, 16, tt_store_song_name(g_song_idx));     // 9x16, 14 chars: readable standing
        snprintf(buf, sizeof(buf), "P %s", g_preset_count > 0 ? dsp_chain_preset_name(g_preset_idx[CH_A]) : "-");
        oled_text(0, 40, buf);

        if(!play || !looping)
        {
            // SELECT (any type) and PLAY of a backing song: what the song is made of.
            const char* bk   = tt_store_song_backing(g_song_idx);
            const char* base = strrchr(bk, '/');
            base = base ? base + 1 : bk;
            if(looping)
            {
                const float bpm  = tt_store_song_bpm(g_song_idx);
                const int   bars = tt_store_song_bars(g_song_idx);
                if(bpm > 0.f && bars > 0)  snprintf(buf, sizeof(buf), "loop %3.0fbpm %d bars", (double)bpm, bars);
                else if(bpm > 0.f)         snprintf(buf, sizeof(buf), "loop %3.0fbpm", (double)bpm);
                else                       snprintf(buf, sizeof(buf), "loop free tempo");
            }
            else if(play)
                snprintf(buf, sizeof(buf), "%s %s", backing_playing() ? ">>" : "||", *base ? base : "(no backing)");
            else
                snprintf(buf, sizeof(buf), "bk %s", *base ? base : "none");
            oled_text(0, 48, buf);
        }
        else
        {
            // PLAY of a looping song: the state line, then the bar/beat graphic on its own row.
            static const char* const kSt[] = {"EMPTY", "ARMED", "REC  ", "PLAY ", "OD-AR", "OVER ", "STOP "};
            const looper_state_t st  = looper_state();
            const float          bpm = looper_bpm();
            int bar = 0, beat = 0; float bf = 0.f;
            looper_where(&bar, &beat, &bf);
            if(st == LOOPER_OD_ARMED)
            {
                const float fl = looper_input_floor();          // what the pickup hears, for the eye
                snprintf(buf, sizeof(buf), "%s L%d in%4.0fdB", kSt[st], looper_layers(),
                         (double)(fl > 1e-5f ? 20.f * log10f(fl) : -99.f));
            }
            else if(bpm > 0.f && bar > 0)
                snprintf(buf, sizeof(buf), "%s L%d %3.0f %d.%d", kSt[st], looper_layers(), (double)bpm, bar, beat);
            else if(bpm > 0.f)
                snprintf(buf, sizeof(buf), "%s L%d %3.0fbpm", kSt[st], looper_layers(), (double)bpm);
            else
                snprintf(buf, sizeof(buf), "%s L%d", kSt[st], looper_layers());
            oled_text(0, 48, buf);

            // Bars x beats, up to 8 bars (32 cells x 4 px). Cells up to the current beat are filled,
            // the current beat fills with the fraction, later cells are outlined. Bar boundaries get
            // a 1-px gap so the eye counts bars, not cells. Recording / armed: an empty rail.
            const int bars  = looper_bars();
            const int shown = bars > 8 ? 8 : bars;
            const bool running = (st == LOOPER_PLAYING || st == LOOPER_OD_ARMED || st == LOOPER_OVERDUB);
            if(shown > 0)
            {
                const int cells = shown * 4;
                const int cw    = 128 / cells;                  // 32 cells -> 4 px, 4 cells -> 32 px
                const int x0    = (128 - cw * cells) / 2;
                const int cur   = (bar - 1) * 4 + (beat - 1); // 0-based current cell
                for(int c = 0; c < cells; c++)
                {
                    const int x = x0 + c * cw;
                    const int w = cw - ((c % 4 == 3) ? 1 : 0);  // gap after each bar
                    if(w <= 0) continue;
                    if(running && bar >= 1 && bar <= shown && c < cur)
                        oled_rect(x, 56, w, 7, true);
                    else if(running && bar >= 1 && bar <= shown && c == cur)
                        oled_bar(x, 56, w, 7, bf);               // the current beat fills as it plays
                    else
                        oled_bar(x, 56, w, 7, 0.f);              // outline only
                }
            }
            else if(running || st == LOOPER_RECORDING || st == LOOPER_ARMED)
            {
                // No tempo (free loop still being set, or a locked bpm not yet known): plain rail.
                const uint32_t len = looper_length();
                oled_bar(0, 56, 128, 7, (len == 0) ? 0.f : (float)looper_position() / (float)len);
            }
        }
    }
    if(g_song_msg[0])
        oled_text(0, 56, g_song_msg);                           // a status overrides the bottom row
    oled_flush();
}

// CH1 = the CURRENT PRESET's out.level (the "out" stage's "level" param), so a value dialled by knob
// is exactly what `dump` prints and can be copied into presets.txt. Live only -- not saved, and the
// next preset load replaces it. NULL if the chain has no out stage (it always does).
// Since 2026-12-07 the B slot is CH B's out.level the same way (b.mix was dropped). NULL when that
// channel's kind has no out stage (CH B ref / off).
static Param* QuickOutLevel(int ch)
{
    return dsp_chain_find_param(dsp_chain_find_stage(ch, "out"), "level");
}


// QUICK VOLUME: apply `inc` detents to the current target. Same step sizes as the menu rows.
static void QuickAdjust(int inc)
{
    if(g_quick == QUICK_HP)
        app_hp_vol_set(app_hp_vol() + 2 * inc);          // TPA6130A2 word, 2/detent (~2 dB)
    else if(g_quick == QUICK_BK)
        backing_set_level(backing_level() + 0.05f * inc); // clamped 0..2 in the setter
    else if(g_quick == QUICK_CH1 || g_quick == QUICK_CH2)
    {
        const int ch = (g_quick == QUICK_CH1) ? CH_A : CH_B;
        if(Param* p = QuickOutLevel(ch))
        {
            float v = p->value + p->vstep * inc;          // the param's own step + range (0..2, 0.05)
            if(v < p->vmin) v = p->vmin;
            if(v > p->vmax) v = p->vmax;
            p->value = v;
            if(Stage* st = dsp_chain_find_stage(ch, "out"))     // recompute next block
                st->dirty = true;
        }
    }
}

// QUICK VOLUME overlay: target name, big value, bar, a note when the control is not audible right
// now, and the click order with the live target in [brackets]. ⚠ Text says which control is live --
// never the bar alone (colour-blind builder; and there is no colour anyway).
static void OledQuick(void)
{
    char        b[24];
    const char* title = "";
    const char* note  = nullptr;
    float       frac  = 0.f;
    oled_clear();
    if(g_quick == QUICK_HP)
    {
        const int v = app_hp_vol();
        title = "HEADPHONES";
        snprintf(b, sizeof(b), "%2d/63", v);
        frac = v / 63.f;
    }
    else if(g_quick == QUICK_BK)
    {
        const float v = backing_level();
        title = "BACKING LEVEL";
        snprintf(b, sizeof(b), "%.2f", (double)v);
        frac = v / 2.f;
        // ⚠ A TAKE plays at unity (takes.h) -- say so rather than let the knob look broken.
        if(backing_file_mode())     note = "take: fixed unity";
        else if(!backing_playing()) note = "(nothing playing)";
    }
    else
    {
        const int    ch = (g_quick == QUICK_CH1) ? CH_A : CH_B;
        const Param* p  = QuickOutLevel(ch);
        const float  v  = p ? p->value : 0.f;
        title = (ch == CH_A) ? "A out.level" : "B out.level";
        snprintf(b, sizeof(b), p ? "%.2f" : "--", (double)v);
        frac = (p && p->vmax > 0.f) ? v / p->vmax : 0.f;
        const int k = dsp_chain_kind(ch);
        if(k == KIND_OFF)      note = "(CH B is off)";
        else if(k == KIND_REF) note = "(ref: never in MAIN)";
        // ⚠ Bypass is TRUE UNITY -- the out stage is off, so out.level does nothing until engaged.
        else if(g_dsp_bypass)  note = "(bypassed: no effect)";
    }
    oled_text(0, 0, title);
    oled_text2x(0, 14, b);
    oled_bar(0, 34, 128, 10, frac);
    if(note)
        oled_text(0, 47, note);
    static const char* const kRow[QUICK_N] = {"",
                                              "[HP] BK  A  B",
                                              " HP [BK] A  B",
                                              " HP  BK [A] B",
                                              " HP  BK  A [B]"};
    oled_text(0, 56, kRow[g_quick]);
    oled_flush();
}

static void OledHome(void)
{
    if(!oled_ok)
        return;

    // Meter geometry, shared so the three bars cannot drift apart. x clears the widest label
    // ("out" = 3 chars = 18 px) with a space; the written values start at 84.
    static constexpr int kMeterX = 24;
    static constexpr int kMeterW = 56;

    char buf[26];
    oled_clear();

    // ⚠ EVERY ELEMENT SITS ON AN 8-PIXEL PAGE BOUNDARY (y = 0, 16, 24, 40, 48, 56).
    //
    // The panel writes in 8-row pages, and oled_flush() sends only pages whose content changed. Text
    // at y=12 straddles pages 1 AND 2, so a single changing row dirties two pages and doubles the
    // flush cost. Aligning the layout means a moving meter dirties exactly the page it lives in --
    // measured 21-24 ms before, and it is the meters that change on every refresh.

    // --- what is SET ---------------------------------------------------------------------------
    // ⚠ CPU on the title row, where it is glanceable without costing a line. It shares the row's
    // page, so it does not add a page to the flush.
    // ⚠ While recording the title becomes "REC 0007": static for the whole take, so it costs one repaint
    // at start/stop and no running clock -- a ticking timer would be I2C traffic coupling into the very
    // input being recorded (see the GR-meter crosstalk notes). `rec` on the console gives the time.
    if(recorder_active())
        snprintf(buf, sizeof(buf), "REC %04d    %s%3d%%", recorder_take(),
                 g_dsp_bypass ? "BYP" : " ON", (int)(g_cpu_avg + 0.5f));
    else
        snprintf(buf, sizeof(buf), "Tone Trixie %s%3d%%",
                 g_dsp_bypass ? "BYP" : " ON", (int)(g_cpu_avg + 0.5f));
    oled_text(0, 0, buf);

    // Show the PENDING preset while the encoder is still moving -- the name must track the knob
    // even though the load has not happened yet, or turning feels dead.
    // ⚠ The FOCUSED channel's preset ("A>" / "B>"): a turn changes exactly what this line names.
    const int shown = (g_preset_pending >= 0) ? g_preset_pending : g_preset_idx[g_focus];
    snprintf(buf, sizeof(buf), "%c> %s%s", g_focus == CH_B ? 'B' : 'A',
             (g_preset_count > 0 && shown >= 0) ? dsp_chain_preset_name(shown) : (g_focus == CH_B ? "off" : "-"),
             g_preset_pending >= 0 ? " ..." : "");
    oled_text(0, 16, buf);

    // ⚠ Show the preset's IR NAME even when it is not loaded, with a marker for which. Reporting a
    // bare "none" for a preset that names an IR made a failed LOAD look like a preset with no IR
    // (2026-09-06) -- two very different faults that need telling apart.
    {
        // CH B on a voice/ref preset has no IR: show its kind instead, which is what a player needs.
        const int   fk = (shown >= 0) ? dsp_chain_preset_kind(shown) : dsp_chain_kind(g_focus);
        const char* ir = (g_preset_count > 0 && shown >= 0) ? dsp_chain_preset_ir(shown) : "";
        if(fk != KIND_INST)
            snprintf(buf, sizeof(buf), "%s%s", dsp_chain_kind_name(fk),
                     g_phantom_on ? "  48V ON" : (g_phantom_want && g_focus == CH_B) ? "  48V? click" : "");
        else if(ir && *ir)
        {
            const char* base = strrchr(ir, '/');
            base = base ? base + 1 : ir;
            snprintf(buf, sizeof(buf), "IR %c%s", g_irc[g_focus].active ? '*' : '!', base);
        }
        else
        {
            snprintf(buf, sizeof(buf), "IR  none");
        }
        oled_text(0, 24, buf);
    }

    // ⚠ `meters off` draws NO meters at all, rather than merely repainting less often. With the rows
    // blank the pages are permanently unchanged, so oled_flush() sends NOTHING after the first paint
    // -- an I2C bus that is genuinely silent, which is the only honest state to test crosstalk or
    // measure a noise floor in. "Repaint slower" still repaints.
    if(!g_meters_on)
    {
        oled_flush();
        return;
    }

    // --- meters: bar + written value ---------------------------------------------------------
    // ⚠ in + gr follow the FOCUSED channel (2026-12-07) -- the label says which ("inA"/"inB", "grA"/"grB"),
    // never position alone. `out` is MAIN, the sum of both. Both channels' holds are drained every
    // repaint so a focus switch never shows a stale peak.
    const bool fb = (g_focus == CH_B);
    float pka = g_peak;      g_peak      = 0.f;
    float pkb = g_b_pk_hold; g_b_pk_hold = 0.f;
    float pk  = fb ? pkb : pka;
    int   dbfs = (pk > 0.0002f) ? (int)(20.f * log10f(pk)) : -99;

    // ⚠ All three labels occupy a 3-char field and every bar starts at the SAME x, so the bars form
    // one column the eye can compare down. Bars starting at different x read as different scales.
    oled_text(0, 40, fb ? "inB" : "inA");
    oled_bar(kMeterX, 40, kMeterW, 8, pk);             // linear: matches how a peak FEELS
    snprintf(buf, sizeof(buf), "%4d", dbfs);
    oled_text(84, 40, dbfs > -99 ? buf : "  --");

    // ⚠ Clip is STICKY until shown, not sampled. A single clipped sample between two 500 ms
    // refreshes would otherwise never be seen -- and a transient is exactly what clips here.
    volatile bool& clip = fb ? g_b_clip_recent : g_clip_recent;
    if(clip)
    {
        oled_text(110, 40, "C");
        clip = false;
    }

    // Drain BOTH channels' OLED GR holds every repaint (like the input holds), so switching focus never
    // shows a peak that piled up while the other channel was on screen.
    const float gra = dsp_chain_comp_gr_db(CH_A), grb = dsp_chain_comp_gr_db(CH_B);
    float gr = (!g_dsp_bypass && g_gr_on) ? (fb ? grb : gra) : 0.f;
    oled_text(0, 48, fb ? "grB" : "grA");
    oled_bar(kMeterX, 48, kMeterW, 8, (-gr) / 20.f);   // 0..-20 dB of reduction across the bar
    snprintf(buf, sizeof(buf), "%4.1f", (double)(gr < -0.05f ? gr : 0.f));
    // ⚠ In BYPASS no comp runs, so an empty bar would look like a dead meter (2026-12-07, it did) -- say why.
    oled_text(84, 48, g_dsp_bypass ? " byp" : buf);

    // ⚠ OUT is metered AFTER everything -- chain, IR and backing bed included. It is a different
    // question from "in": in says whether the front end is driven right, out says whether what
    // leaves the pedal is. With a compressor and a make-up level in between, the two can disagree
    // by a lot, and only one of them is what the amp hears.
    float opk = g_out_peak;
    g_out_peak = 0.f;
    int   odb = (opk > 0.0002f) ? (int)(20.f * log10f(opk)) : -99;
    oled_text(0, 56, "out");
    oled_bar(kMeterX, 56, kMeterW, 8, opk);
    snprintf(buf, sizeof(buf), "%4d", odb);
    oled_text(84, 56, odb > -99 ? buf : "  --");

    oled_flush();
}

// Stats, on the panel. The numbers that decide whether a fault is EMI or the SD ring -- readable
// with the enclosure closed and no console attached.
//
// A scrolling key/value table: 6x8 font on 128x64 = 21 columns x 8 rows. Row 0 is the title with
// the scroll position at the right; rows 1-7 show a window of kStatsVisible entries; the encoder
// moves the window (a click leaves). Labels are left-justified, values RIGHT-justified to the last
// column, so the eye reads one column of names and one column of numbers and a wider value never
// pushes its neighbours about. Adding a row is one line in StatsRows(); nothing else changes.
//
//   STATS            3/16
//   cpu avg          16 %
//   cpu peak         45 %
//   clips               3
//   ...
//
// ⚠ `clips` counts input SAMPLES at >= 0.99 FS since boot, not strums -- one hard strum is typically
// 1..50. Read it as "did the front end hit the ADC since boot". Same figure as the console's
// `clips=`, and deliberately not reset by viewing, so the screen and the console never disagree.
static constexpr int kStatsVisible = 7;
static int           g_stats_top   = 0;      // first visible row; reset when the screen opens

struct StatsRow { const char *label; char value[12]; };

static int StatsRows(StatsRow *r, int max)
{
    uint32_t un = 0, mx = 0;
    int      ring = 0;
    backing_stats(&un, &ring, &mx);
    int n = 0;
    #define STAT(L, ...) do { if(n < max) { r[n].label = (L); \
        snprintf(r[n].value, sizeof(r[n].value), __VA_ARGS__); n++; } } while(0)
    STAT("cpu avg",   "%d %%",   (int)(g_cpu_avg + 0.5f));
    STAT("cpu peak",  "%d %%",   (int)(g_cpu_pk + 0.5f));
    STAT("clips A",   "%lu",     (unsigned long)g_clips);
    STAT("clips B",   "%lu",     (unsigned long)g_b_clips);
    STAT("block",     "%lu",     (unsigned long)g_cb_size);
    STAT("rate",      "%d",      (int)hw.AudioSampleRate());
    STAT("callbacks", "%lu",     (unsigned long)g_cb_count);
    STAT("bk ring",   "%d %%",   ring);
    STAT("bk under",  "%lu",     (unsigned long)un);
    STAT("sd svc",    "%lu us",  (unsigned long)mx);
    STAT("sd budget", "%lu us",  (unsigned long)backing_service_budget_us());
    STAT("flush",     "%lu us",  (unsigned long)g_t_flush);
    STAT("pages",     "%d",      oled_last_pages());
    STAT("loop",      "%lu us",  (unsigned long)g_t_loop);
    STAT("period",    "%lu ms",  (unsigned long)g_t_period);
    STAT("uptime",    "%lu s",   (unsigned long)(System::GetNow() / 1000));
    #undef STAT
    return n;
}

static void OledStats(void)
{
    if(!oled_ok)
        return;
    StatsRow rows[24];
    const int n   = StatsRows(rows, 24);
    const int max = n > kStatsVisible ? n - kStatsVisible : 0;
    if(g_stats_top > max) g_stats_top = max;
    if(g_stats_top < 0)   g_stats_top = 0;

    char buf[22];
    oled_clear();
    oled_text(0, 0, "STATS");
    snprintf(buf, sizeof(buf), "%d/%d", g_stats_top + 1, n);
    oled_text(128 - 6 * (int)strlen(buf), 0, buf);          // right-justified, col 21
    for(int i = 0; i < kStatsVisible && g_stats_top + i < n; i++)
    {
        const StatsRow &r = rows[g_stats_top + i];
        const int       y = 8 * (i + 1);
        oled_text(0, y, r.label);
        oled_text(128 - 6 * (int)strlen(r.value), y, r.value);
    }
    oled_flush();
}

// Tuner, FULL SCREEN, D'Addario-style. ⚠ Laid out LEFT/RIGHT rather than up/down: this panel is
// 128 x 64, so the wide axis is where the resolution is.
//
// Segments grow OUTWARD from the note as you go further off pitch, and extinguish one at a time as
// you close in. ⚠ That reads far better than a single moving needle -- a needle encodes error as
// POSITION, which the eye must measure against a scale, while a bar count encodes it as QUANTITY,
// which the eye reads at a glance. It is also far less twitchy: a needle visibly jitters on every
// frame, whereas a segment only changes when the error crosses a boundary.
//
// In tune: no segments at all -- just the two rails above and below the note and a triangle pointing
// in from each side. Nothing moving means nothing left to correct.
//
// ⚠ 8 segments at 6 cents each, so full scale stays ~51 cents -- about the whole gap to the next
// semitone -- while the STEP halves from 8 cents to 6. Finer without losing range, which is the
// trade the other direction (fewer cents per segment) would have cost.
//
// ⚠ There is a floor to this: if the detector's own cents estimate wobbles by a couple of cents,
// segments finer than that display noise rather than pitch. 6 is about as fine as is honest.
static constexpr float kInTuneCents = 3.0f;
static constexpr int   kTunerSegs   = 12;     // ⚠ 12 at a 3 px pitch = 36 px a side, against ~44 free
static constexpr float kCentsPerSeg = 4.0f;   // 3 + 12*4 = 51 cents full scale -- UNCHANGED span
static constexpr int   kSegPitch    = 3;      // 2 px bar + 1 px gap
static constexpr int   kSegWidth    = 2;

static void TriRight(int x, int ymid, int h)     // solid triangle, apex to the right
{
    for(int i = 0; i <= h; i++)
        for(int y = ymid - (h - i); y <= ymid + (h - i); y++)
            oled_pixel(x + i, y, true);
}
static void TriLeft(int x, int ymid, int h)      // solid triangle, apex to the left
{
    for(int i = 0; i <= h; i++)
        for(int y = ymid - (h - i); y <= ymid + (h - i); y++)
            oled_pixel(x - i, y, true);
}

static int TunerSegs(float cents)
{
    const float a = (cents < 0.f) ? -cents : cents;
    if(a <= kInTuneCents)
        return 0;
    const int n = 1 + (int)((a - kInTuneCents) / kCentsPerSeg);
    return (n > kTunerSegs) ? kTunerSegs : n;
}

static void OledTuner(void)
{
    if(!oled_ok)
        return;

    char buf[26];
    oled_clear();

    // ⚠ HOLD the last reading rather than blanking -- see TunerAccept(). Only a genuinely long
    // silence returns to the idle state, and idle draws the bare rails: armed, nothing claimed.
    // ⚠ Three clocks, and they measure different things:
    //   age            since the last GOOD reading     -> kTunerHoldMs is the floor
    //   since audible  since the string was last heard -> kTunerFadeMs is the grace after silence
    //   age            hard ceiling                    -> kTunerMaxMs, so hum cannot hold it forever
    // The note therefore stays up while it rings, lingers briefly once it dies, and then goes.
    const uint32_t now  = System::GetNow();
    const uint32_t age  = (uint32_t)(now - g_tune_at);
    const uint32_t quiet = (uint32_t)(now - g_tune_aud_at);
    const bool     live = g_tune_shown.valid
                          && age < kTunerMaxMs
                          && (age < kTunerHoldMs || quiet < kTunerFadeMs);

    // The rails. Always present, so the display never looks dead.
    for(int x = 44; x <= 84; x++)
    {
        oled_pixel(x, 14, true);
        oled_pixel(x, 41, true);
    }

    if(!live)
    {
        oled_flush();
        return;
    }

    const int segs = TunerSegs(g_tune_shown.cents);

    // Big note, centred between the rails.
    snprintf(buf, sizeof(buf), "%s%d", g_tune_shown.name, g_tune_shown.octave);
    const int len = (int)strlen(buf);
    oled_text2x(64 - len * 6, 20, buf);

    if(segs == 0)
    {
        TriRight(38, 27, 5);          // pointing IN from the left
        TriLeft(90, 27, 5);           // pointing IN from the right
    }
    else
    {
        // ⚠ FLAT -> left, SHARP -> right, and segment 0 is the one NEAREST the note, so the block
        // grows outward with the error and shrinks back in as you correct it.
        const bool flat = g_tune_shown.cents < 0.f;
        for(int k = 0; k < segs; k++)
        {
            const int x = flat ? (38 - k * kSegPitch) : (84 + k * kSegPitch);
            for(int dx = 0; dx < kSegWidth; dx++)
                for(int y = 18; y <= 37; y++)
                    oled_pixel(x + dx, y, true);
        }
    }

    // ⚠ "cents" spelled out, and centred. A cent is 1/100 of a semitone, so +/-50 spans the gap to
    // the next note -- the same quantity the segments show, for when you want the number.
    snprintf(buf, sizeof(buf), "%.1f Hz   %+d cents", (double)g_tune_shown.freq_hz,
             (int)(g_tune_shown.cents + (g_tune_shown.cents < 0 ? -0.5f : 0.5f)));
    oled_text(64 - (int)strlen(buf) * 3, 48, buf);
    oled_flush();
}

// ⚠ IR normalisation (experimental, toggle `irnorm`, default OFF). The captured IRs are deliberately hot
// and hand-loudness-matched by ear, so the preset level trims (in/out/byp) carry the IR's make-up. Goal:
// normalise each IR to 0 dB gain over the guitar band (80 Hz–6 kHz RMS of |H(f)|) on load, so IRs
// auto-match and the trims stop carrying IR level. Band-RMS (not full-band L2) because the energy — and the
// ear — live in-band; on the Walden it lands out.level ≈ 0.45·2.30 ≈ 1.0, i.e. ~unity. Default OFF until
// bench recordings confirm the level through the (nonlinear) comp. Direct DFT, no FFT dep; LoadIr blocks.
static float IrBandRms(const float* h, int n, float fs)
{
    const int   BINS = 40;
    const float f0 = 80.0f, f1 = 6000.0f;
    double acc = 0.0;
    for(int b = 0; b < BINS; b++)
    {
        const float  f = f0 * powf(f1 / f0, (float)b / (float)(BINS - 1));
        const double w = 2.0 * 3.14159265358979 * (double)f / (double)fs;
        double re = 0.0, im = 0.0;
        for(int k = 0; k < n; k++) { re += h[k] * cos(w * k); im -= h[k] * sin(w * k); }
        acc += re * re + im * im;
    }
    return (float)sqrt(acc / (double)BINS);
}

// Load an IR into channel ch's convolver. ⚠ NOT audio-safe -- the caller clears g_irc[ch].active first.
static bool LoadIr(int ch, const char* name)
{
    ChanIr& c    = g_irc[ch];
    float*  taps = g_ir_taps[ch];
    // ⚠ RESOLVE THE NAME TO A PATH. presets.txt names an IR as a bare filename
    // ("tanglewood.wav"), and the card keeps them in /tonetrix/ir/. Passing the bare name to the
    // file opener looked in the ROOT and failed every time (2026-09-06) -- the preset was fine, the
    // file was fine, only the path was missing. An absolute name is used as-is so a preset can
    // still point anywhere on the card.
    char path[64];
    if(name && name[0] == '/')
        snprintf(path, sizeof(path), "%s", name);
    else
        snprintf(path, sizeof(path), "/tonetrix/ir/%s", name ? name : "");

    uint32_t rate = 0, avail = 0;
    CrashPhase(PH_SD_READ); WatchdogKick();   // the blocking bit-bang SD read (prime suspect for the freeze)
    int      n    = wav_load_mono_f32(path, taps, kIrMaxTaps, &rate, &avail);
    CRUMB();
    if(n <= 0)
    {
        TtPrintLine("  IR load FAILED: %s (%s)", path, wav_err_str(n));
        snprintf(g_sd_status, sizeof(g_sd_status), "IR FAILED %s: %s", path, wav_err_str(n));
        return false;
    }

    // ⚠ SAMPLE RATE MUST MATCH END TO END. On the Pico build a mismatched codec rate silently ran
    // the convolver at 2x budget and played a 48 kHz IR an octave high -- and it sounded plausible
    // enough not to be noticed for a while. Refuse rather than play something subtly wrong.
    if(rate != 48000)
    {
        TtPrintLine("  IR REJECTED: %s is %lu Hz, need 48000", path, (unsigned long)rate);
        snprintf(g_sd_status, sizeof(g_sd_status), "IR REJECTED: %lu Hz not 48k", (unsigned long)rate);
        return false;
    }
    if(avail > (uint32_t)kIrMaxTaps)
        TtPrintLine("  ⚠ IR truncated: %lu taps available, using %d", (unsigned long)avail, n);

    // Normalise to 0 dB in-band, if enabled — scales the taps by a constant (changes level, NOT tone shape,
    // so a preset's EQ fit is unaffected; only the level trims re-balance).
    if(c.norm)
    {
        const float g = IrBandRms(taps, n, 48000.0f);
        c.norm_applied = (g > 1e-6f) ? (1.0f / g) : 1.0f;
        for(int k = 0; k < n; k++) taps[k] *= c.norm_applied;
        TtPrintLine("  IR normalised: band-RMS %.3f -> x%.4f (0 dB in-band)", (double)g, (double)c.norm_applied);
    }
    else
        c.norm_applied = 1.0f;

    CrashPhase(PH_IR_INIT); WatchdogKick();   // re-init under the running callback
    CRUMB();
    if(!c.conv.init(kIrHeadBlock, kIrTailBlock, taps, (size_t)n))
    {
        TtPrintLine("  convolver init FAILED (out of memory?)");
        return false;
    }

    c.len = n;
    snprintf(c.name, sizeof(c.name), "%s", path);
    TtPrintLine("  CH %c IR loaded: %s (%d taps, %lu Hz)", ch == CH_B ? 'B' : 'A', path, n, (unsigned long)rate);
    snprintf(g_sd_status, sizeof(g_sd_status), "IR ok: %d taps", n);
    return true;
}

// Scan /tonetrix/ir/ into g_ir_files for the menu IR picker. Mirrors backing_scan(): skips dirs and
// macOS "._" AppleDouble sidecars, takes *.wav only, warns if the table fills. Safe with no card
// (count stays 0). Call once after the card is mounted.
static void IrScan(void)
{
    g_ir_file_count = 0;
    DIR dir;
    if(f_opendir(&dir, "/tonetrix/ir") != FR_OK)
        return;
    FILINFO fno;
    while(f_readdir(&dir, &fno) == FR_OK && fno.fname[0] && g_ir_file_count < IR_MAX_FILES)
    {
        if(fno.fattrib & AM_DIR)   continue;
        if(fno.fname[0] == '.')    continue;   // AppleDouble sidecar ("._tanglewood.wav")
        size_t l = strlen(fno.fname);
        if(l < 5 || strcasecmp(fno.fname + l - 4, ".wav") != 0)
            continue;
        strncpy(g_ir_files[g_ir_file_count], fno.fname, sizeof g_ir_files[0] - 1);
        g_ir_files[g_ir_file_count][sizeof g_ir_files[0] - 1] = 0;
        g_ir_file_count++;
    }
    if(g_ir_file_count >= IR_MAX_FILES && f_readdir(&dir, &fno) == FR_OK && fno.fname[0])
        printf("!! /tonetrix/ir has more than %d files -- the rest are NOT listed\n", IR_MAX_FILES);
    f_closedir(&dir);
}

// ---- Async file send over CDC (foreground-paced, NON-BLOCKING, RAW BINARY) ------------------------
// ⚠ A big one-shot dump (irdump) spun the foreground in TransmitSync and stalled USB audio. This hands a
// chunk to the USB only when the CDC TX is idle (CDC_Transmit_FS returns BUSY otherwise), a bounded number
// per main-loop pass, so the foreground never blocks and the audio IRQ keeps its slots. Protocol:
//     fbegin <path> <size>\n      (one text line)
//     <size> RAW BINARY bytes     (the file -- host reads exactly <size> bytes, no hex/framing)
//     fend <crc32>\n              (one text line) -- host checks CRC, saves.
// The host switches to binary capture on fbegin and back to line mode after <size> bytes.
extern "C" uint8_t CDC_Transmit_FS(uint8_t* buf, uint16_t len);

static constexpr int kFsendChunk   = 128;   // raw data bytes per CDC chunk (tune vs SD/CDC rates)
static constexpr int kFsendPerPass = 6;     // max chunks handed to the USB per main-loop pass (bounds block)

static bool     g_fsend_active = false;
static bool     g_fsend_done   = false;     // EOF/err reached; deactivate once the final chunk is sent
static int      g_fsend_w      = 0;         // chunk buffer to fill / holding the unsent chunk
static int      g_fsend_len    = 0;         // bytes in buf[w] awaiting CDC_Transmit_FS (0 = need to read)
static FIL      g_fsend_fil;
static uint32_t g_fsend_crc    = 0xFFFFFFFFu;
// ⚠ DOUBLE-BUFFERED: CDC_Transmit_FS is async (DMA keeps reading the buffer after it returns OK), so the
// in-flight chunk must never be reused. We read the next chunk into the OTHER buffer and only flip once
// the previous transmit is accepted (which proves the prior buffer's DMA finished).
static uint8_t  g_fsend_buf[2][kFsendChunk] __attribute__((section(".sdram_bss")));
// Source can be a file (fsend) OR a RAM buffer (irtaps streams g_ir_buf's raw f32 taps for the host FFT).
static bool           g_fsend_is_mem  = false;
static const uint8_t* g_fsend_mem     = nullptr;
static uint32_t       g_fsend_mem_pos = 0, g_fsend_mem_len = 0;

static uint32_t Crc32Update(uint32_t crc, const uint8_t* d, uint32_t n)
{
    for(uint32_t i = 0; i < n; i++)
    {
        crc ^= d[i];
        for(int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return crc;
}

static void FsendStart(const char* path)
{
    if(g_fsend_active) { f_close(&g_fsend_fil); }
    if(f_open(&g_fsend_fil, path, FA_READ) != FR_OK) { TtPrintLine("fsend: open FAILED: %s", path); return; }
    g_fsend_crc     = 0xFFFFFFFFu;
    g_fsend_w       = 0;
    g_fsend_len     = 0;
    g_fsend_done    = false;
    g_fsend_is_mem  = false;
    g_fsend_active  = true;
    TtPrintLine("fbegin %s %lu", path, (unsigned long)f_size(&g_fsend_fil));   // one line, fine to block
}

// Close the file only if that's the source; deactivate. (RAM sources have nothing to close.)
static void FsendFinish(void) { if(!g_fsend_is_mem) f_close(&g_fsend_fil); g_fsend_active = false; }

// Stream a RAM buffer (e.g. g_ir_buf's raw f32 taps for the host FFT) over the same non-blocking pump.
static void FsendStartMem(const uint8_t* mem, uint32_t len, const char* label)
{
    if(g_fsend_active && !g_fsend_is_mem) f_close(&g_fsend_fil);
    g_fsend_mem     = mem;
    g_fsend_mem_len = len;
    g_fsend_mem_pos = 0;
    g_fsend_crc     = 0xFFFFFFFFu;
    g_fsend_w       = 0;
    g_fsend_len     = 0;
    g_fsend_done    = false;
    g_fsend_is_mem  = true;
    g_fsend_active  = true;
    TtPrintLine("fbegin %s %lu", label, (unsigned long)len);
}

// Called every main-loop pass. Sends at most kFsendPerPass lines, and only while CDC TX is idle.
static void FsendPump(void)
{
    if(!g_fsend_active) return;
    const int kBufSz = (int)sizeof g_fsend_buf[0];
    for(int pass = 0; pass < kFsendPerPass; pass++)
    {
        if(g_fsend_len > 0)   // a chunk is ready in buf[w]; hand it to the USB (only if the prior finished)
        {
            if(CDC_Transmit_FS(g_fsend_buf[g_fsend_w], (uint16_t)g_fsend_len) != 0)
                return;                       // BUSY: prior transfer still in flight -- keep buf[w], retry
            g_fsend_len = 0;                  // accepted: buf[w] is now the in-flight buffer
            g_con_stalled = false;            // the host is reading again -> console lines may wait again
            if(g_fsend_done) { FsendFinish(); return; }
            g_fsend_w ^= 1;                   // read next into the OTHER buffer (prior one has finished)
        }
        uint8_t* buf = g_fsend_buf[g_fsend_w];
        UINT     br  = 0;
        bool     err = false;
        if(g_fsend_is_mem)                    // RAM source (irtaps): copy the next chunk
        {
            uint32_t remain = g_fsend_mem_len - g_fsend_mem_pos;
            br = remain < (uint32_t)kFsendChunk ? remain : (uint32_t)kFsendChunk;
            if(br) { memcpy(buf, g_fsend_mem + g_fsend_mem_pos, br); g_fsend_mem_pos += br; }
        }
        else if(f_read(&g_fsend_fil, buf, kFsendChunk, &br) != FR_OK) err = true;
        if(err)           // read error -> text marker (host usually times out mid-binary; rare)
        {
            g_fsend_len  = snprintf((char*)buf, kBufSz, "fend ERR\n");
            g_fsend_done = true;
        }
        else if(br == 0)  // EOF -> the fend text line follows the last binary byte
        {
            g_fsend_len  = snprintf((char*)buf, kBufSz, "fend %08lx\n",
                                    (unsigned long)(g_fsend_crc ^ 0xFFFFFFFFu));
            g_fsend_done = true;
        }
        else              // a raw binary chunk
        {
            g_fsend_crc = Crc32Update(g_fsend_crc, buf, br);
            g_fsend_len = (int)br;
        }
    }
}

// Switch preset and load whatever IR it names.
//
// ⚠ NOT audio-safe, and deliberately so: reading a WAV off the SD card blocks for a few hundred
// milliseconds and the convolver is re-initialised underneath a running callback. The Pico build
// records the same "multi-100 ms dropout" on an IR switch. That is acceptable at a deliberate
// preset change and unacceptable anywhere else -- never call this from the audio callback.
//
// ⚠ g_ir_active is cleared FIRST so the callback stops touching the convolver before it is
// re-initialised, with a short delay to let any in-flight block finish.
static bool PhantomSet(bool on);   // defined with the phantom GPIO below

// CH B with no preset at all: the `off` kind (power-on default, or a b.preset the card lacks). Silent,
// skipped by the callback, phantom off.
static void ChanBOff(void)
{
    g_irc[CH_B].active = false;
    System::Delay(5);
    dsp_chain_set_off(CH_B);
    g_preset_idx[CH_B] = -1;
    g_irc[CH_B].len    = 0;
    snprintf(g_irc[CH_B].name, sizeof(g_irc[CH_B].name), "none");
    g_phantom_want = false;
    PhantomSet(false);
    TtPrintLine("  >> CH B off");
}

// Load preset idx into channel ch. CH A runs inst presets only; CH B runs any kind (its preset sets the
// structure -- see dsp_chain.h). A refused preset (voice/ref on A) prints and changes nothing.
static void SelectPreset(int ch, int idx)
{
    if(g_preset_count <= 0)
        return;
    if(idx < 0)
        idx = g_preset_count - 1;
    if(idx >= g_preset_count)
        idx = 0;
    if(!dsp_chain_preset_fits(ch, idx))
    {
        TtPrintLine("  ? preset \"%s\" is kind %s -- CH A runs inst presets only",
                     dsp_chain_preset_name(idx), dsp_chain_kind_name(dsp_chain_preset_kind(idx)));
        return;
    }

    CrashPhase(PH_PRESET);   // breadcrumb: a crash/hang from here is in the preset load path
    CRUMB();
    ChanIr& c = g_irc[ch];
    c.active = false;
    System::Delay(5);

    dsp_chain_load_preset(ch, idx);
    CRUMB();
    g_preset_idx[ch] = idx;
    c.len            = 0;
    snprintf(c.name, sizeof(c.name), "none");

    const Preset* p = dsp_chain_preset(idx);

    // ⚠ Dry blend: <0 means "unchanged" (keep the menu's value); the built-in table zero-inits it, so 0
    // there just means "pure IR".
    if(p->dry_mix >= 0.f)
        c.dry = p->dry_mix < 0.f ? 0.f : (p->dry_mix > 1.f ? 1.f : p->dry_mix);

    // ⚠ bk_level of 0 means "not specified", not "silence". The backing bed is CH A's (the guitar's
    // preset owns the set's levels), so a CH B preset never touches it.
    if(ch == CH_A && p->bk_level > 0.f)
        backing_set_level(p->bk_level);
    CRUMB();

    // ⚠ PHANTOM: a preset load can only turn it OFF -- see PhantomSet. A phantom preset records the WANT;
    // the player arms it (menu 48V row / `phantom on`). inst (the 1/4" jack) never wants it.
    if(ch == CH_B)
    {
        g_phantom_want = ((p->kind == KIND_VOICE || p->kind == KIND_REF) && p->phantom == 1);
        if(!g_phantom_want)
            PhantomSet(false);
        else if(!g_phantom_on)
            TtPrintLine("  48V wanted by \"%s\" -- stays OFF until armed (menu 48V row / `phantom on`)",
                         dsp_chain_preset_name(idx));
    }

    // Unity gain staging opt-in, set BEFORE LoadIr so the IR normalises on this load.
    c.norm = (p->ir_norm != 0);
    CRUMB();

    const char* ir = dsp_chain_preset_ir(idx);
    if(p->kind == KIND_INST && ir && *ir)
        c.active = LoadIr(ch, ir);
    dsp_chain_set_ir_enabled(ch, c.active);
    CRUMB();

    TtPrintLine("  >> CH %c preset %d/%d \"%s\" [%s]  ir %s", ch == CH_B ? 'B' : 'A',
                 idx + 1, g_preset_count, dsp_chain_preset_name(idx), dsp_chain_kind_name(p->kind),
                 c.active ? c.name : "none");
    if(ch == CH_A)
        snprintf(g_sd_status, sizeof(g_sd_status), "%d preset(s), using \"%s\"",
                 g_preset_count, dsp_chain_preset_name(idx));
}

// ---------------------------------------------------------------------------------------------
// app_hooks.h — the bridge menu.cpp calls into. State lives here; the menu only drives it.


// Shared by the `i2c` command and the menu row. ⚠ Re-inits the PANEL too: the controller is being
// reconfigured underneath it, and an SH1106 left half-configured looks like a dead display.
static bool SetI2cKhz(int khz)
{
    I2CHandle::Config::Speed sp;
    if(khz == 100)       sp = I2CHandle::Config::Speed::I2C_100KHZ;
    else if(khz == 400)  sp = I2CHandle::Config::Speed::I2C_400KHZ;
    else if(khz == 1000) sp = I2CHandle::Config::Speed::I2C_1MHZ;
    else                 return false;

    g_i2c_cfg.speed = sp;
    if(g_i2c_h.Init(g_i2c_cfg) != I2CHandle::Result::OK)
        return false;
    tt_oled_init(g_i2c_h, tt::kOledI2cAddr);
    g_i2c_khz    = khz;
    g_oled_dirty = true;
    return true;
}

// ⚠ RUNTIME OLED RETRY (2026-12-14). The 4-pin OLED has no RES, so a warm reset can leave it unreachable and the
// boot recovery (I2cBusRecover + 3 rescans) does not always win: 4 warm resets came back, the 5th stayed absent.
// While the display is down the main loop calls this every few seconds. Probes ONLY 0x3C and needs 3 of 3 ACKs:
// a recover+FULL scan at runtime once reported phantom responders, and a phantom must not mark a dead panel up.
// Foreground only; blocks ~1 ms when the panel is absent.
static uint32_t g_oled_retries = 0;
static bool OledRetry()
{
    g_oled_retries++;
    I2cBusRecover();
    if(g_i2c_h.Init(g_i2c_cfg) != I2CHandle::Result::OK)
        return false;
    for(int i = 0; i < 3; i++)
        if(g_i2c_h.TransmitBlocking(tt::kOledI2cAddr, nullptr, 0, 10) != I2CHandle::Result::OK)
            return false;
    tt_oled_init(g_i2c_h, tt::kOledI2cAddr);
    if(!oled_ok)
        menu_init();
    oled_ok      = true;
    g_i2c_ok     = true;
    g_oled_dirty = true;
    return true;
}

extern "C" {

int         app_focus(void)             { return g_focus; }
bool        app_phantom_on(void)        { return g_phantom_on; }
bool        app_phantom_wanted(void)    { return g_phantom_want; }
void        app_phantom_set(bool on)    { PhantomSet(on); g_oled_dirty = true; }

// The FOCUSED channel's preset list = the presets it can run (CH A: inst only; CH B: all), in card order.
// i is a position in that filtered list; FocusPresetIdx maps it to the shared preset index.
static int FocusPresetIdx(int i)
{
    for(int k = 0, n = 0; k < g_preset_count; k++)
        if(dsp_chain_preset_fits(g_focus, k) && n++ == i)
            return k;
    return -1;
}
int         app_preset_count(void)
{
    int n = 0;
    for(int k = 0; k < g_preset_count; k++)
        if(dsp_chain_preset_fits(g_focus, k)) n++;
    return n;
}
const char* app_preset_name(int i)      { return dsp_chain_preset_name(FocusPresetIdx(i)); }
int         app_preset_current(void)
{
    for(int i = 0, n = app_preset_count(); i < n; i++)
        if(FocusPresetIdx(i) == g_preset_idx[g_focus]) return i;
    return 0;
}
void        app_preset_load(int i)      { const int k = FocusPresetIdx(i); if(k >= 0) SelectPreset(g_focus, k); }

// Re-mount the SD card and (re-)enumerate presets / backing / IRs after a runtime (re-)insert --
// the normal-mode companion to the drive-mode card reader. ⚠ FOREGROUND ONLY: it blocks on SD reads
// and re-inits the convolver (via SelectPreset), a brief dropout exactly like a preset switch. Fine
// at setup time, which is when a card gets inserted. The card must have had a clean power-up (an
// insert after boot) for sd_init to succeed -- a cold-boot-hung card needs a physical re-insert.
// ---- microSD VDD power switch (Rev A cold-boot bodge — board.h kSdPwrEn / D28) ----------------------
// A GPIO-switched high-side P-FET powers the card. ⚠ ACTIVE LOW: LOW = card ON, HIGH/float = OFF. The
// card is held OFF through the cold-boot inrush by the FET's 100k gate->source at reset, so its
// power-on reset cannot latch; firmware then powers it up cleanly once the rails are stable. A full
// VDD power-cycle also recovers a hung card at runtime -- the Rev B win. See
// private/docs/sd_coldboot_bodge_revA.md.
static GPIO g_sd_pwr;
static bool g_sd_pwr_ready = false;

static void SdPowerOn(void)
{
    if(!g_sd_pwr_ready) { g_sd_pwr.Init(tt::P(tt::kSdPwrEn), GPIO::Mode::OUTPUT); g_sd_pwr_ready = true; }
    g_sd_pwr.Write(false);   // LOW  = FET on  = card powered
}

static void SdPowerOff(void)
{
    if(!g_sd_pwr_ready) { g_sd_pwr.Init(tt::P(tt::kSdPwrEn), GPIO::Mode::OUTPUT); g_sd_pwr_ready = true; }
    g_sd_pwr.Write(true);    // HIGH = FET off = card unpowered
}

// ⚠ Drive the host-driven SD lines (CS/SCK/MOSI) LOW so they stop PHANTOM-POWERING the card through its
// input clamp diodes while VDD is switched off. Left high (idle) they hold pad 4 at ~2.8 V even with the
// FET off, so the card never fully resets; pulling them low lets VDD actually collapse. MISO is set to a
// plain input (no pull) so it adds no leak and never contends with the card's output. ⚠ After this the
// SPI pins are NOT usable -- the caller must sd_init() to re-arm them before touching the card again.
static void SdLinesLow(void)
{
    static GPIO cs, sck, mosi, miso;
    cs.Init(tt::P(tt::kSdCs),     GPIO::Mode::OUTPUT); cs.Write(false);
    sck.Init(tt::P(tt::kSdSck),   GPIO::Mode::OUTPUT); sck.Write(false);
    mosi.Init(tt::P(tt::kSdMosi), GPIO::Mode::OUTPUT); mosi.Write(false);
    miso.Init(tt::P(tt::kSdMiso), GPIO::Mode::INPUT, GPIO::Pull::NOPULL);
#ifdef TT_SD_SDMMC
    // SDMMC build: DAT1 (D3) and DAT2 (D2) are pulled up too, so they would phantom-power the card as well.
    static GPIO dat1, dat2;
    dat1.Init(DaisySeed::GetPin(3), GPIO::Mode::OUTPUT); dat1.Write(false);
    dat2.Init(DaisySeed::GetPin(2), GPIO::Mode::OUTPUT); dat2.Write(false);
#endif
}

// Full VDD power-cycle: idle the data lines low (kill phantom power), drop VDD long enough for a real
// power-on reset, then power back up. ⚠ Caller MUST sd_init() afterwards to re-arm the SPI pins.
// ⚠ With no bleed across C_out the 10 uF discharges only through the card's own (shrinking) draw once
// phantom power is gone, so the OFF delay is generous; a ~4k7 pad4->GND bleed would make it crisp and
// guaranteed. See private/docs/sd_coldboot_bodge_revA.md.
static void SdPowerCycle(void)
{
    SdLinesLow();            // stop the data lines back-feeding the card
    SdPowerOff();            // FET off -- now VDD can actually fall
    System::Delay(150);      // let C_out + the card bleed down through the POR threshold
    SdPowerOn();             // FET on
    System::Delay(10);       // VDD rise + the card's own power-on reset
}

// Power-on presets for both channels from config.txt (a.preset / b.preset). A missing CH A name falls
// back to the FIRST inst preset -- a config naming a preset that does not exist should not mean no
// preset at all. CH B with no (or an unknown) b.preset is switched OFF -- never left summing preamp
// hiss, or on a stale preset after a card swap.
static void LoadBootPresets(void)
{
    if(g_preset_count <= 0)
        return;
    const char* na = tt_store_boot_preset(CH_A);
    int         ia = (na && *na) ? dsp_chain_find_preset(na) : -1;
    if(ia < 0 || !dsp_chain_preset_fits(CH_A, ia))
    {
        if(na && *na) TtPrintLine("  a.preset \"%s\" not found / not inst -- using the first", na);
        ia = 0;
        while(ia < g_preset_count && !dsp_chain_preset_fits(CH_A, ia)) ia++;
    }
    if(ia < g_preset_count)
        SelectPreset(CH_A, ia);

    const char* nb = tt_store_boot_preset(CH_B);
    int         ib = (nb && *nb) ? dsp_chain_find_preset(nb) : -1;
    if(ib < 0 && nb && *nb)
        TtPrintLine("  b.preset \"%s\" not found -- CH B off", nb);
    if(ib >= 0)
        SelectPreset(CH_B, ib);
    else
        ChanBOff();
}

// ---- Host -> card file write (`fput`), for the studio's Save (2026-12-15) ----------------------------------
// The studio writes a preset straight to the card instead of a whole drive-mode Sync. Text lines only, each
// answered before the host sends the next (the CDC RX holds ONE line -- see UsbRx -- so the host must wait):
//     fput begin <path> <size>   -> "fput ok 0"            opens <path>.tmp (path must be under /tonetrix/)
//     fput data <hex>            -> "fput ok <bytes>"      up to 256 bytes per line, appended + CRC'd
//     fput end <crc32 hex>       -> "fput done <path>"     size + CRC checked, then tmp REPLACES <path>
//     fput abort                 -> "fput aborted"
// Any failure answers "fput err <reason>" and drops the tmp, so the old file is never half-written: the
// rename is the only step that touches it. Foreground only (SD is bit-banged SPI, shared with the backing
// ring + recorder, all foreground).
static FIL      g_fput_fil;
static bool     g_fput_open = false;
static uint32_t g_fput_size = 0, g_fput_got = 0, g_fput_crc = 0xFFFFFFFFu;
static char     g_fput_path[96], g_fput_tmp[104];

static void FputDrop(void)
{
    if(g_fput_open) { f_close(&g_fput_fil); f_unlink(g_fput_tmp); }
    g_fput_open = false;
}

static int HexNib(char c)
{
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void FputCommand(const char* a)
{
    if(strncmp(a, "begin ", 6) == 0)
    {
        FputDrop();
        char     path[96];
        unsigned long size = 0;
        if(sscanf(a + 6, "%95s %lu", path, &size) != 2) { TtPrintLine("fput err usage"); return; }
        if(!g_sd_mounted) { TtPrintLine("fput err no card"); return; }
        if(strncmp(path, "/tonetrix/", 10) != 0 || strstr(path, "..")) { TtPrintLine("fput err path"); return; }
        snprintf(g_fput_path, sizeof g_fput_path, "%s", path);
        snprintf(g_fput_tmp, sizeof g_fput_tmp, "%s.tmp", path);
        if(f_open(&g_fput_fil, g_fput_tmp, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) { TtPrintLine("fput err open"); return; }
        g_fput_open = true;
        g_fput_size = (uint32_t)size;
        g_fput_got  = 0;
        g_fput_crc  = 0xFFFFFFFFu;
        TtPrintLine("fput ok 0");
        return;
    }
    if(strncmp(a, "data ", 5) == 0)
    {
        if(!g_fput_open) { TtPrintLine("fput err not open"); return; }
        static uint8_t bin[256];
        const char*    h = a + 5;
        uint32_t       n = 0;
        while(h[0] && h[1] && n < sizeof bin)
        {
            const int hi = HexNib(h[0]), lo = HexNib(h[1]);
            if(hi < 0 || lo < 0) { FputDrop(); TtPrintLine("fput err hex"); return; }
            bin[n++] = (uint8_t)(hi << 4 | lo);
            h += 2;
        }
        if(g_fput_got + n > g_fput_size) { FputDrop(); TtPrintLine("fput err too long"); return; }
        UINT bw = 0;
        if(f_write(&g_fput_fil, bin, n, &bw) != FR_OK || bw != n) { FputDrop(); TtPrintLine("fput err write"); return; }
        g_fput_crc = Crc32Update(g_fput_crc, bin, n);
        g_fput_got += n;
        TtPrintLine("fput ok %lu", (unsigned long)g_fput_got);
        return;
    }
    if(strncmp(a, "end ", 4) == 0)
    {
        if(!g_fput_open) { TtPrintLine("fput err not open"); return; }
        const uint32_t want = (uint32_t)strtoul(a + 4, nullptr, 16);
        const uint32_t crc  = g_fput_crc ^ 0xFFFFFFFFu;
        if(f_close(&g_fput_fil) != FR_OK) { g_fput_open = false; f_unlink(g_fput_tmp); TtPrintLine("fput err close"); return; }
        g_fput_open = false;
        if(g_fput_got != g_fput_size || crc != want)
        {
            f_unlink(g_fput_tmp);
            TtPrintLine("fput err check %lu/%lu crc %08lx", (unsigned long)g_fput_got, (unsigned long)g_fput_size, (unsigned long)crc);
            return;
        }
        f_unlink(g_fput_path);   // FR_NO_FILE for a new file is fine
        if(f_rename(g_fput_tmp, g_fput_path) != FR_OK) { TtPrintLine("fput err rename"); return; }
        TtPrintLine("fput done %s", g_fput_path);
        return;
    }
    if(strcmp(a, "abort") == 0) { FputDrop(); TtPrintLine("fput aborted"); return; }
    TtPrintLine("fput err usage");
}

// `preload [a|b]` (2026-12-15): re-read the card's presets/songs/IR list WITHOUT re-initialising the card or
// jumping to the boot presets (ReloadCard does both). The named channel re-selects its preset by name, so the
// just-saved values apply (and its IR reloads -- not audio-safe, the same as any preset switch); the other
// channel keeps its live state and only re-finds its preset's (possibly moved) index.
static void PresetsReload(int sel_ch)
{
    char keep[TT_N_CH][32];
    for(int ch = 0; ch < TT_N_CH; ch++)
        snprintf(keep[ch], sizeof keep[ch], "%s",
                 (g_preset_count > 0 && g_preset_idx[ch] >= 0) ? dsp_chain_preset_name(g_preset_idx[ch]) : "");
    CrashPhase(PH_CARD_RELOAD); WatchdogKick();
    g_preset_count = 0;
    if(tt_store_load())
    {
        const Preset* pr = tt_store_presets(&g_preset_count);
        if(pr && g_preset_count > 0)
            dsp_chain_install_presets(pr, g_preset_count);
    }
    IrScan();
    for(int ch = 0; ch < TT_N_CH; ch++)
    {
        const int idx = keep[ch][0] ? dsp_chain_find_preset(keep[ch]) : -1;
        if(keep[ch][0] && idx < 0 && g_preset_count > 0)
        {
            // the selected preset was deleted (studio Library, 2026-12-16): CH A falls back to `default`
            // (else the first inst preset), CH B turns off -- never left on a stale index
            if(ch == CH_A)
            {
                int d = dsp_chain_find_preset("default");
                if(d < 0 || !dsp_chain_preset_fits(CH_A, d))
                    for(d = 0; d < g_preset_count && !dsp_chain_preset_fits(CH_A, d); d++) {}
                if(d < g_preset_count) SelectPreset(CH_A, d);
                TtPrintLine("  a.preset \"%s\" is gone -- now %s", keep[ch], d < g_preset_count ? dsp_chain_preset_name(d) : "-");
            }
            else
            {
                ChanBOff();
                TtPrintLine("  b.preset \"%s\" is gone -- CH B off", keep[ch]);
            }
            continue;
        }
        if(ch == sel_ch && idx >= 0) SelectPreset(ch, idx);
        else if(idx >= 0 || ch == CH_B) g_preset_idx[ch] = idx;
    }
    snprintf(g_sd_status, sizeof(g_sd_status), "%d preset(s), %d backing, %d IR",
             g_preset_count, backing_count(), g_ir_file_count);
    TtPrintLine("preload ok %d", g_preset_count);
    g_oled_dirty = true;
}

static void ReloadCard(void)
{
    CrashPhase(PH_CARD_RELOAD); WatchdogKick();      // full card reload blocks the foreground for a while
    if(!sd_init())                                   // re-init the freshly-inserted card
    {
        // Rev A bodge: instead of needing a physical re-insert, give the card a real VDD power-cycle
        // in firmware (the Rev B win) and retry once.
        SdPowerCycle();
        if(!sd_init())
        {
            g_sd_mounted = false;
            snprintf(g_sd_status, sizeof(g_sd_status), "card insert: sd_init failed (after power-cycle)");
            TtPrintLine("  card insert: sd_init failed even after a VDD power-cycle");
            return;
        }
    }
    if(f_mount(&g_fs, g_sd_path, 1) != FR_OK)        // opt=1 forces a fresh BPB read (handles a swap)
    {
        g_sd_mounted = false;
        snprintf(g_sd_status, sizeof(g_sd_status), "card insert: mount FAILED (not FAT?)");
        TtPrintLine("  card insert: mounted the card but no FAT filesystem");
        return;
    }
    g_sd_mounted   = true;
    g_preset_count = 0;
    if(tt_store_load())
    {
        const Preset* pr = tt_store_presets(&g_preset_count);
        if(pr && g_preset_count > 0)
            dsp_chain_install_presets(pr, g_preset_count);
    }
    backing_scan();
    IrScan();
    LoadBootPresets();                               // audio-safe: clears IR, loads WAV, re-inits convolver
    snprintf(g_sd_status, sizeof(g_sd_status), "%d preset(s), %d backing, %d IR",
             g_preset_count, backing_count(), g_ir_file_count);
    TtPrintLine("  card loaded: %d preset(s), %d backing track(s), %d IR(s)",
                 g_preset_count, backing_count(), g_ir_file_count);
    g_oled_dirty = true;
}

// IR picker over the card's /tonetrix/ir/ folder (IrScan fills g_ir_files). Menu index 0 is a
// synthetic "none" (dry); 1..g_ir_file_count are the scanned files. ⚠ A pick is LIVE ONLY and NOT
// saved to the card -- selecting a preset reloads that preset's own IR over it (like IR-dry / BYP).
int         app_ir_count(void)          { return g_ir_file_count + 1; }   // +1 for "none" at index 0
const char* app_ir_name(int i)
{
    if(i <= 0)                  return "none";
    if(i - 1 < g_ir_file_count) return g_ir_files[i - 1];
    return "none";
}
int         app_ir_current(void)
{
    // Index of the loaded IR within the scanned list (0 = none / not found). g_ir_name holds the full
    // path, so compare its basename to the table -- that way it tracks whatever the preset loaded too.
    // ⚠ A built-in IR NAME (no .wav, no-card fallback) won't match a file here and reads as "none".
    const ChanIr& c = g_irc[g_focus];
    if(!c.active) return 0;
    const char* base = strrchr(c.name, '/');
    base = base ? base + 1 : c.name;
    for(int i = 0; i < g_ir_file_count; i++)
        if(strcasecmp(base, g_ir_files[i]) == 0) return i + 1;
    return 0;
}
void        app_ir_select(int i)
{
    // ⚠ Not audio-safe: LoadIr blocks and re-inits the convolver, so clear g_ir_active FIRST (as
    // SelectPreset does) and let the in-flight block finish. Foreground only (menu), never the callback.
    ChanIr& c = g_irc[g_focus];
    c.active = false;
    System::Delay(5);
    if(i <= 0 || i - 1 >= g_ir_file_count || dsp_chain_kind(g_focus) != KIND_INST)
    {
        c.len = 0;
        snprintf(c.name, sizeof c.name, "none");   // "none": convolution off (dry). Voice/ref have no IR.
        dsp_chain_set_ir_enabled(g_focus, false);
        return;
    }
    c.active = LoadIr(g_focus, g_ir_files[i - 1]);
    dsp_chain_set_ir_enabled(g_focus, c.active);
}

// ⚠ The menu row drives ALL meters, not just the GR band. A row labelled "GR meter" that leaves the
// in/out bars repainting is the wrong control to reach for when the reason you want them off is I2C
// crosstalk -- which is the only reason anyone turns them off. `gr on|off` still exists on the
// console for the GR band alone.

int         app_i2c_khz(void)           { return g_i2c_khz; }
void        app_i2c_cycle(void)         { SetI2cKhz(g_i2c_khz == 100 ? 400 : g_i2c_khz == 400 ? 1000 : 100); }

bool        app_gr_enabled(void)        { return g_meters_on; }
void        app_gr_set(bool on)         { g_meters_on = on; g_gr_on = on; g_oled_dirty = true; }
float       app_ir_dry(void)            { return g_irc[g_focus].dry; }
void        app_ir_dry_set(float d)     { g_irc[g_focus].dry = d < 0.f ? 0.f : (d > 1.f ? 1.f : d); }
int         app_hp_vol(void)            { return g_hp_vol; }
void        app_hp_vol_set(int v)       { if(v<0) v=0; if(v>63) v=63; g_hp_vol=(uint8_t)v; HpWrite(0x02, g_hp_vol & 0x3F); }

// ⚠ NO PGA ON THIS BOARD. These exist only because menu.cpp calls them. The Pico drove the
// ES8388's input PGA (0..+24 dB in 3 dB steps); the Seed3's TAC5242 is hardware-strapped with no
// software gain control at all, and the front-end level is set by the analogue daughter instead.
// Reporting 0 dB keeps the menu honest rather than showing a control that does nothing.
int         app_pga_nib(void)           { return 0; }
int         app_pga_db(void)            { return 0; }
void        app_pga_set_nib(int n)      { (void)n; }

} // extern "C"

// ---- USB drive mode from software (the `drive` command) -----------------------------------------
// MSC is boot-only and must NEVER coexist with a mounted FatFs in one power cycle -- that corrupts the
// card. So `drive` cannot call UsbDriveMode() live (FatFs is already mounted). It sets a reset-surviving
// flag and resets; the next boot sees the flag, clears it, and enters drive mode cleanly -- a fresh power
// cycle, FatFs never touched. The flag is a TAMP backup register: it survives a software reset, and the
// BOOT_SRAM bootloader (which re-copies the app into SRAM on every reset) leaves the backup domain alone,
// where a no-init RAM variable would be overwritten.
static constexpr uint32_t kDriveMagic = 0x5750D11Eu; // arbitrary sentinel

// Direct CMSIS register access (the build is LL + CMSIS, not HAL-RCC). On the H750 the reset-surviving
// backup registers live in the RTC (RTC_BKP0R..31R) -- TAMP holds them only on the newer H7A3/B3.
static void BackupRegAccess(void)
{
    PWR->CR1 |= PWR_CR1_DBP;                 // unlock the backup domain for writes
    RCC->APB4ENR |= RCC_APB4ENR_RTCAPBEN;    // APB bus clock to the RTC backup registers
    (void)RCC->APB4ENR;                      // read-back so the clock is live before the first access
}

// Read the drive flag AND clear it (so a crash inside drive mode can't loop straight back into it).
static bool DriveFlagTakeIfSet(void)
{
    BackupRegAccess();
    if(RTC->BKP0R == kDriveMagic)
    {
        RTC->BKP0R = 0;
        return true;
    }
    return false;
}

// ---- Return-from-Sync state: come back from drive mode EXACTLY where we were --------------------
// A studio Sync is `drive` → drive-mode boot → host eject → reset → normal boot, and a normal boot is
// passthrough on boot_preset by design. So every Sync used to dump the player back on `default` + BYPASS,
// and takes recorded right after one were silently WET = DRY (bit three takes on 2026-11-27). `drive` now
// saves the current preset NAME (not index: the Sync may have added/removed presets) + bypass into RTC
// backup regs; the first normal boot after it restores them and clears the record. A real power-up loses
// the backup domain (no VBAT), so a cold boot is still transparent on boot_preset, exactly as before.
// Regs: BKP8R = magic | bypass bit; BKP9R..BKP16R = the CH A name, BKP17R..BKP24R = the CH B name
// (2026-12-07), 32 bytes NUL-padded each. (BKP0R drive flag, BKP1R..7R crash record.)
static constexpr uint32_t kResumeMagic = 0x5E5A0000u; // low bit = bypass
static constexpr int      kResumeNameRegs = 8;          // 8 × 4 = 32 bytes incl. NUL
static volatile uint32_t* ResumeReg(int i) { return &RTC->BKP8R + i; } // BKP8R..BKP16R are contiguous

static void ResumeSave(const char* const preset[TT_N_CH], bool bypass)
{
    BackupRegAccess();
    for(int ch = 0; ch < TT_N_CH; ch++)
    {
        char name[kResumeNameRegs * 4] = {};
        if(preset[ch])
            strncpy(name, preset[ch], sizeof(name) - 1);
        for(int i = 0; i < kResumeNameRegs; i++)
        {
            uint32_t w;
            memcpy(&w, name + 4 * i, 4);
            *ResumeReg(1 + ch * kResumeNameRegs + i) = w;
        }
    }
    *ResumeReg(0) = kResumeMagic | (bypass ? 1u : 0u);
}

// Take (and clear) the saved state. False if there is none (cold boot / normal reset).
static bool ResumeTake(char name[TT_N_CH][40], bool* bypass)
{
    BackupRegAccess();
    const uint32_t m = *ResumeReg(0);
    if((m & 0xFFFF0000u) != kResumeMagic)
        return false;
    for(int ch = 0; ch < TT_N_CH; ch++)
    {
        char buf[kResumeNameRegs * 4 + 1] = {};
        for(int i = 0; i < kResumeNameRegs; i++)
        {
            const uint32_t w = *ResumeReg(1 + ch * kResumeNameRegs + i);
            memcpy(buf + 4 * i, &w, 4);
        }
        snprintf(name[ch], 40, "%s", buf);
    }
    *ResumeReg(0) = 0; // one-shot: a later watchdog/manual reset is a normal boot again
    *bypass = (m & 1u) != 0;
    return true;
}

// Set the flag, then reset -- the next boot comes up in USB drive mode. Never returns.
static void RebootToDriveMode(void)
{
    recorder_stop();                 // close the take cleanly -- the reset would leave it at its last sync
    BackupRegAccess();
    const char* names[TT_N_CH];
    for(int ch = 0; ch < TT_N_CH; ch++)
        names[ch] = (g_preset_count > 0 && g_preset_idx[ch] >= 0) ? dsp_chain_preset_name(g_preset_idx[ch]) : nullptr;
    ResumeSave(names, g_dsp_bypass);
    RTC->BKP0R = kDriveMagic;
    __DSB();
    NVIC_SystemReset();
}

// ---- Crash instrumentation: fault capture + watchdog + load-phase breadcrumb -------------------
// An intermittent freeze (OLED frozen, USB dropped, needs power cycle) was traced to the preset/IR
// load path. libDaisy's default fault handler is `bkpt` -- with no debugger it hangs forever and
// leaves no clue. This turns a freeze into a self-report + auto-recover:
//   (1) a CPU FAULT is caught, the fault registers + stacked PC/LR saved to RTC backup regs, board
//       reset -> next boot prints the fault + faulting address (feed PC to addr2line).
//   (2) a HANG (a blocking SD/I2C read that never returns -- no CPU fault, so no handler runs) is
//       caught by the IWDG watchdog, which resets the board; the last load-phase breadcrumb (also an
//       RTC backup reg, survives the reset) then names WHERE it hung.
// Reuses the RTC-backup access from the `drive` flag above. BKP0R is the drive flag; the crash record
// uses BKP1R..BKP7R. ⚠ The backup domain is already unlocked at boot (DriveFlagTakeIfSet ran first).
static constexpr uint32_t kFaultMagic = 0xFA017000u;   // low byte carries the fault cause (1..4)

// Load-phase breadcrumb (RTC->BKP7R): set before each blocking step so a watchdog reset can name it.
// (The PH_* codes are declared up near the SelectPreset forward declaration.)
static const char* CrashPhaseName(uint32_t p)
{
    switch(p)
    {
        case PH_SD_READ:     return "SD read (IR WAV)";
        case PH_IR_INIT:     return "convolver init";
        case PH_PRESET:      return "preset load";
        case PH_CARD_RELOAD: return "card reload";
        default:             return "idle";
    }
}
static inline void CrashPhase(uint32_t p) { RTC->BKP7R = p; }
// ⚠ FINE BREADCRUMB (2026-12-07): the phase alone said "preset load" / "SD read" for three watchdog
// resets in 30 min -- not enough to find the hang. CRUMB() records the SOURCE LINE the foreground last
// passed (BKP25R); the boot report prints it, so `grep -n` finds the exact spot.
// Stall classifier, run from the 10 kHz TIM4 tick (lowest IRQ priority, so it still runs while the
// FOREGROUND is stuck -- but NOT if the audio ISR hogs the CPU). After 5 s with no main-loop pass it
// records, once: BKP26R = 0x5A000000 | audio callbacks during the stall (alive ≈ 3750 / 5 s), BKP27R =
// SDMMC1->STA. No record at all after a watchdog reset = even TIM4 was starved = an ISR ran away.
static volatile uint32_t g_loop_iter = 0;

static void StallCheckTick(void)
{
    static uint32_t last_iter = 0, ticks = 0, cb0 = 0;
    const uint32_t it = g_loop_iter;
    if(it != last_iter) { last_iter = it; ticks = 0; cb0 = g_cb_count; return; }
    if(++ticks == 50000u)   // 5 s at 10 kHz
    {
        const uint32_t d = g_cb_count - cb0;
        RTC->BKP26R = 0x5A000000u | (d > 0xFFFFFFu ? 0xFFFFFFu : d);
        RTC->BKP27R = SDMMC1->STA;
    }
}

// ⚠ PC SAMPLER (2026-12-07): two hangs in an hour had audio ALIVE and the foreground stuck somewhere
// past its last CRUMB. TIM7 (100 Hz, lowest priority -> it only ever preempts thread mode or tail-chains
// onto it) reads the PC/LR the interrupted code was stacked with. Once the main loop has made no pass
// for 3 s it records them every tick: BKP28R = latest PC, BKP29R = latest LR, BKP30R = the PC 1 s
// earlier. Boot report prints them; `arm-none-eabi-addr2line -fe build/tone_trixter_daisy.elf <pc>`
// names the stuck function -- with the ELF of the SAME build that crashed (build/crash_ref.elf).
extern "C" void PcSampleC(const uint32_t* frame)
{
    TIM7->SR = 0;
    static uint32_t last_iter = 0, ticks = 0;
    const uint32_t it = g_loop_iter;
    if(it != last_iter) { last_iter = it; ticks = 0; return; }
    ++ticks;
    if(ticks >= 300u)                        // 3 s with no main-loop pass
    {
        if(ticks % 100u == 0u) RTC->BKP30R = RTC->BKP28R;
        RTC->BKP28R = frame[6];              // stacked PC
        RTC->BKP29R = frame[5];              // stacked LR
    }
}
extern "C" __attribute__((naked)) void TIM7_IRQHandler(void)
{
    __asm volatile("tst lr, #4      \n"
                   "ite eq          \n"
                   "mrseq r0, msp   \n"
                   "mrsne r0, psp   \n"
                   "b PcSampleC     \n");
}
static void PcSamplerStart(void)
{
    __HAL_RCC_TIM7_CLK_ENABLE();
    const uint32_t f = HAL_RCC_GetPCLK1Freq() * 2u;   // APB1 timer clock (x2 when the APB is divided)
    TIM7->PSC  = (f / 10000u) - 1u;                   // 10 kHz count
    TIM7->ARR  = 99u;                                 // -> 100 Hz
    TIM7->EGR  = TIM_EGR_UG;
    TIM7->SR   = 0;
    TIM7->DIER = TIM_DIER_UIE;
    HAL_NVIC_SetPriority(TIM7_IRQn, 0x0f, 0);
    HAL_NVIC_EnableIRQ(TIM7_IRQn);
    TIM7->CR1  = TIM_CR1_CEN;
}

// IWDG independent watchdog (~4 s). Once started it cannot be stopped; the monitor loop kicks it, and
// the long blocking load steps kick it too, so a NORMAL slow load never trips -- only a true hang does.
static void WatchdogStart(void)
{
    // ⚠ NO `while(IWDG1->SR){}` busy-wait here. SR (PVU/RVU) only clears once the IWDG's LSI clock is
    // running, and libDaisy does not guarantee LSI is up at this point -- so that wait spun FOREVER and
    // hung the boot on the screen before this call. Instead: write PR/RLR, then START (0xCCCC), which
    // turns the LSI on and latches the values. No wait, no hang.
    IWDG1->KR  = 0x5555;   // enable write access to PR/RLR
    IWDG1->PR  = 6;        // LSI (~32 kHz) / 256 = 125 Hz
    IWDG1->RLR = 1000;     // 1000 / 125 Hz = 8.0 s -- clears a legit card reload; the real hang is forever
    IWDG1->KR  = 0xAAAA;   // reload with the new period
    IWDG1->KR  = 0xCCCC;   // start (enables the LSI + the watchdog)
}
static inline void WatchdogKick(void) { IWDG1->KR = 0xAAAA; }

// Fault capture. A naked trampoline grabs the active stack pointer (MSP/PSP per EXC_RETURN bit 2) and a
// cause code, then tail-calls this. Stacked frame: r0..r3, r12, LR(5), PC(6), xPSR(7).
extern "C" void tt_fault_capture(uint32_t* frame, uint32_t cause)
{
    BackupRegAccess();
    RTC->BKP1R = kFaultMagic | (cause & 0xFFu);
    RTC->BKP2R = SCB->CFSR;
    RTC->BKP3R = SCB->HFSR;
    RTC->BKP4R = frame[6];  // stacked return PC = the faulting instruction
    RTC->BKP5R = frame[5];  // stacked LR
    RTC->BKP6R = (SCB->CFSR & SCB_CFSR_BFARVALID_Msk) ? SCB->BFAR
               : (SCB->CFSR & SCB_CFSR_MMARVALID_Msk) ? SCB->MMFAR : 0u;
    __DSB();
    NVIC_SystemReset();
    for(;;) { }
}
// ⚠ libDaisy defines a STRONG `HardFault_Handler` (a `bkpt` hang) in system.cpp, so we can't override
// the symbol at link. Instead we give our handlers private names and patch the VECTOR TABLE in RAM at
// boot (VTOR), which sidesteps every link collision and catches HardFault too.
#define TT_FAULT_TRAMP(name, cause)                   \
    extern "C" __attribute__((naked)) void name(void) \
    {                                                 \
        __asm volatile(                               \
            "tst lr, #4\n"                            \
            "ite eq\n"                                \
            "mrseq r0, msp\n"                         \
            "mrsne r0, psp\n"                         \
            "movs r1, #" #cause "\n"                  \
            "b tt_fault_capture\n");                  \
    }
TT_FAULT_TRAMP(tt_hardfault,  1)
TT_FAULT_TRAMP(tt_memmanage,  2)
TT_FAULT_TRAMP(tt_busfault,   3)
TT_FAULT_TRAMP(tt_usagefault, 4)

// ⚠ APP_TYPE = BOOT_SRAM, so the app's vector table lives in SRAM (region RWX) and is WRITABLE. We
// patch the four fault entries in place — no RAM copy, no VTOR move, no DTCM cost. Exception vector
// indices: 3=HardFault 4=MemManage 5=BusFault 6=UsageFault.
static void InstallFaultVectors(void)
{
    volatile uint32_t* vt = (volatile uint32_t*)SCB->VTOR;
    vt[3] = (uint32_t)&tt_hardfault;
    vt[4] = (uint32_t)&tt_memmanage;
    vt[5] = (uint32_t)&tt_busfault;
    vt[6] = (uint32_t)&tt_usagefault;
    __DSB();
    __ISB();
    // Route bus/mem/usage faults to THEIR own vectors (ours) instead of escalating to HardFault.
    SCB->SHCSR |= SCB_SHCSR_USGFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_MEMFAULTENA_Msk;
}

// ⚠ The boot print alone is usually LOST: nothing is listening on USB serial that early (2026-12-07: a
// crash+reboot left no trace). So the report is also KEPT in RAM for the whole session and printed by
// `crash` and in `status` -- ask after the fact.
static char g_crash_txt[3][128] = { "none since power-on", "", "" };
#define CRASH_LINE(i, ...) do { snprintf(g_crash_txt[i], sizeof g_crash_txt[i], __VA_ARGS__); \
                                TtPrintLine("%s", g_crash_txt[i]); } while(0)
static void CrashPrintKept(void)
{
    for(int i = 0; i < 3; i++)
        if(g_crash_txt[i][0]) { TtPrintLine("  last reset: %s", g_crash_txt[i]); System::Delay(20); }
}

// At boot: print any crash record that survived a reset (fault, or an IWDG hang), then clear it.
static void CrashReportAtBoot(void)
{
    BackupRegAccess();
    const uint32_t rec = RTC->BKP1R;
    if((rec & 0xFFFFFF00u) == kFaultMagic)
    {
        static const char* kNames[] = { "?", "HardFault", "MemManage", "BusFault", "UsageFault" };
        const uint32_t c = rec & 0xFFu;
        CRASH_LINE(0, "⚠ RECOVERED FROM FAULT: %s  PC=0x%08lX LR=0x%08lX",
                   c <= 4 ? kNames[c] : "?", (unsigned long)RTC->BKP4R, (unsigned long)RTC->BKP5R);
        CRASH_LINE(1, "   CFSR=0x%08lX HFSR=0x%08lX FAR=0x%08lX  phase=%s",
                   (unsigned long)RTC->BKP2R, (unsigned long)RTC->BKP3R,
                   (unsigned long)RTC->BKP6R, CrashPhaseName(RTC->BKP7R));
        CRASH_LINE(2, "   -> arm-none-eabi-addr2line -e build/tone_trixter_daisy.elf 0x%08lX",
                   (unsigned long)RTC->BKP4R);
        RTC->BKP1R = 0;
    }
    else if(RCC->RSR & RCC_RSR_IWDG1RSTF)
    {
        CRASH_LINE(0, "⚠ RECOVERED FROM HANG (watchdog): phase=%s  line=%lu  build=%s", CrashPhaseName(RTC->BKP7R),
                   (unsigned long)RTC->BKP25R, tt_build_id);
        const uint32_t st = RTC->BKP26R;
        if((st & 0xFF000000u) == 0x5A000000u)
            CRASH_LINE(1, "   foreground stuck; audio cb during stall=%lu (~3750 = audio alive) SDMMC STA=0x%08lX",
                       (unsigned long)(st & 0xFFFFFFu), (unsigned long)RTC->BKP27R);
        else
            CRASH_LINE(1, "   no stall record: even the lowest-priority timer was starved -> an ISR ran away");
        if(RTC->BKP28R)
            CRASH_LINE(2, "   stuck PC=0x%08lX LR=0x%08lX PC-1s=0x%08lX (addr2line -fe elf_archive/<build>.elf)",
                       (unsigned long)RTC->BKP28R, (unsigned long)RTC->BKP29R, (unsigned long)RTC->BKP30R);
    }
    else if(RCC->RSR & (RCC_RSR_BORRSTF | RCC_RSR_PORRSTF))
        snprintf(g_crash_txt[0], sizeof g_crash_txt[0], "power-on / brown-out (no crash record)");
    else if(RCC->RSR & RCC_RSR_PINRSTF)
        snprintf(g_crash_txt[0], sizeof g_crash_txt[0], "reset pin / software reset (no crash record)");
    RCC->RSR |= RCC_RSR_RMVF;   // clear the reset-cause flags so the next boot reads clean
    CrashPhase(PH_IDLE);
    RTC->BKP25R = 0; RTC->BKP26R = 0; RTC->BKP27R = 0; RTC->BKP28R = 0; RTC->BKP29R = 0; RTC->BKP30R = 0;
}

// ---- SD recorder: start/stop shared by the footswitch chord, the menu row and the `rec` command ----
static void RecStart(void)
{
    if(recorder_active())
        return;
    if(!g_sd_mounted)
    {
        TtPrintLine("!! rec: no SD card mounted");
        return;
    }
    const int rc = recorder_start();
    if(rc != 0)
        TtPrintLine("!! rec: %s", recorder_err_str(rc));
    else
        TtPrintLine("  >> REC take %d -> %s", recorder_take(), recorder_path());
    g_oled_dirty = true;
}
static void RecStop(void)
{
    if(!recorder_active())
        return;
    const int take = recorder_take();
    recorder_stop();
    uint32_t dropped = 0, max_us = 0, errs = 0;
    recorder_stats(&dropped, nullptr, &max_us, &errs);
    TtPrintLine("  >> REC stop take %d: %lus -> %s  (dropped %lu, worst write %lu us%s)", take,
                 (unsigned long)recorder_seconds(), recorder_path(), (unsigned long)dropped,
                 (unsigned long)max_us, errs ? ", ERRORS" : "");
    g_oled_dirty = true;
}
bool        app_rec_active(void)        { return recorder_active(); }
int         app_rec_take(void)          { return recorder_take(); }
void        app_rec_toggle(void)        { if(recorder_active()) RecStop(); else RecStart(); }

static void PrintFullReport();

// Board-level commands for ONE channel: `cmd` is the text after "a." / "b.". Returns false if it is not
// one of these, so the caller passes the whole line to dsp_chain_command (stage/param language).
static bool HandleChanCommand(int ch, const char* cmd)
{
    const char  L = dsp_chain_ch_letter(ch);
    ChanIr&     c = g_irc[ch];
    // "<word>" or "<word> <arg>": a = the argument ("" if none). Never matches a stage.param token.
    auto is = [&](const char* w, const char** a) -> bool {
        const size_t n = strlen(w);
        if(strncmp(cmd, w, n) != 0 || (cmd[n] != 0 && cmd[n] != ' '))
            return false;
        const char* p = cmd + n;
        while(*p == ' ') p++;
        *a = p;
        return true;
    };
    auto onoff = [](const char* a) { return !(a[0] == '0' || strncmp(a, "off", 3) == 0); };
    const char* a = "";

    if(is("preset", &a))
    {
        if(*a)
        {
            const int i = (a[0] >= '0' && a[0] <= '9') ? atoi(a) : dsp_chain_find_preset(a);
            if(i < 0 || i >= g_preset_count) TtPrintLine("? no preset '%s'", a);
            else                             SelectPreset(ch, i);
        }
        const int i = g_preset_idx[ch];
        TtPrintLine("%c.preset=%s kind=%s", L, i >= 0 ? dsp_chain_preset_name(i) : "-",
                     dsp_chain_kind_name(dsp_chain_kind(ch)));
        return true;
    }
    if(is("byplevel", &a))
    {
        if(*a) dsp_chain_set_byp_level(ch, (float)atof(a));
        TtPrintLine("%c.byplevel=%.2f  (1.00 = true unity; set 1.00 for any measurement)", L,
                     (double)dsp_chain_byp_level(ch));
        return true;
    }
    if(is("irdry", &a))
    {
        if(*a) { float d = (float)atof(a); c.dry = d < 0.f ? 0.f : (d > 1.f ? 1.f : d); }
        TtPrintLine("%c.irdry=%.2f  (0 = pure IR; HP 2.5 kHz dry for the attack)", L, (double)c.dry);
        return true;
    }
    if(is("irs", &a))   // machine line for the studio
    {
        const char* cur = strrchr(c.name, '/');
        cur = cur ? cur + 1 : c.name;
        char buf[128];   // PrintLine caps at 128 B; en= goes before files= so the toggle never truncates
        int off = snprintf(buf, sizeof buf, "%c.irs cur=%s en=%d files=", L, cur, dsp_chain_ir_on(ch) ? 1 : 0);
        for(int i = 0; i < g_ir_file_count && off < (int)sizeof(buf) - 36; i++)
            off += snprintf(buf + off, sizeof(buf) - off, "%s%s", i ? "," : "", g_ir_files[i]);
        TtPrintLine("%s", buf);
        return true;
    }
    if(is("iron", &a))   // gates the convolution, keeps the loaded IR
    {
        if(*a) dsp_chain_set_ir_enabled(ch, onoff(a) && c.active);
        TtPrintLine("%c.iron=%d", L, dsp_chain_ir_on(ch) ? 1 : 0);
        return true;
    }
    if(is("ir", &a))     // load an IR live (basename in /tonetrix/ir); NOT saved to the preset
    {
        if(dsp_chain_kind(ch) != KIND_INST) { TtPrintLine("? CH %c is %s -- IRs are for inst presets",
                                                          L - 32, dsp_chain_kind_name(dsp_chain_kind(ch))); return true; }
        c.active = false;                // ⚠ stop the callback touching the convolver during re-init
        const bool ok = *a && LoadIr(ch, a);
        c.active = ok;
        dsp_chain_set_ir_enabled(ch, ok);
        TtPrintLine("%c.ir=%s %s", L, a, ok ? "ok" : "FAILED");
        return true;
    }
    if(is("irnorm", &a))
    {
        if(*a)
        {
            c.norm = onoff(a);
            if(c.len > 0)                // reload (NOT audio-safe: drop the convolver first)
            {
                char nm[64];
                snprintf(nm, sizeof nm, "%s", c.name);
                c.active = false;
                c.active = LoadIr(ch, nm);
            }
        }
        TtPrintLine("%c.irnorm=%d  applied=x%.4f", L, c.norm ? 1 : 0, (double)c.norm_applied);
        return true;
    }
    if(is("irtaps", &a))   // raw f32 taps for the studio's EXACT host-FFT overlay
    {
        if(!c.active || c.len <= 0) { TtPrintLine("fbegin %c.irtaps 0", L); TtPrintLine("fend 00000000"); return true; }
        FsendStartMem((const uint8_t*)g_ir_taps[ch], (uint32_t)c.len * 4u, ch == CH_B ? "b.irtaps" : "a.irtaps");
        return true;
    }
    if(is("compauto", &a))
    {
        if(*a) dsp_chain_set_comp_auto(ch, onoff(a));
        TtPrintLine("%c.compauto=%d  (1 = auto-makeup, fixed comp.makeup ignored)", L, dsp_chain_comp_auto(ch) ? 1 : 0);
        return true;
    }
    if(is("cgr", &a))      // host-path peak-hold (own copy -- never steals the OLED meter)
    {
        const float gr = dsp_chain_comp_gr_db_host(ch), in = dsp_chain_comp_in_db_host(ch);
        TtPrintLine("%c.cgr gr=%.2f in=%.2f", L, (double)gr, (double)in);
        return true;
    }
    if(ch == CH_B && is("meter", &a))
    {
        const float db = g_b_peak > 1e-6f ? 20.f * log10f(g_b_peak) : -120.f;
        TtPrintLine("b.meter peak=%.4f (%.1f dBFS, raw input)  clips=%lu  kind=%s  phantom=%s%s",
                     (double)g_b_peak, (double)db, (unsigned long)g_b_clips, dsp_chain_kind_name(dsp_chain_kind(CH_B)),
                     g_phantom_on ? "ON" : "off", (g_phantom_want && !g_phantom_on) ? " (wanted, not armed)" : "");
        return true;
    }
    return false;
}

static void HandleCommand(const char* line)
{
    if(!line || !*line)
        return;

    if(strcmp(line, "help") == 0)
    {
        TtPrintLine("commands:");
        // ⚠ EVERY board-level command belongs here. A diagnostic nobody can find is a diagnostic
        // that does not exist -- and this list is the only place they are discoverable, since the
        // boot report is routinely lost to CDC enumeration.
        TtPrintLine("  help              this list");
        TtPrintLine("  status            board + audio + SD report");
        TtPrintLine("  times             worst-case loop timings + cpu, then RESET");
        TtPrintLine("  usbaud            USB-audio counters (frames/underruns/overruns/fill)");
        TtPrintLine("  dfu               reboot to the bootloader");
        TtPrintLine("  drive             reboot into USB drive mode (card as a disk; power-cycle to exit)");
        TtPrintLine(" -- presets / audio --");
        TtPrintLine("  presets           list presets (kind, *A / *B = loaded on that channel)");
        TtPrintLine("  bypass on|off     BOTH channels dry");
        TtPrintLine("  focus [a|b]       channel the encoder/menu edits (pedal: double-click)");
        TtPrintLine(" -- per channel: prefix a. or b. --");
        TtPrintLine("  a.preset <n|name> load a preset into that channel (A: inst only; B: any kind)");
        TtPrintLine("  a.byplevel <0..8> bypass make-up, to level-match the A/B");
        TtPrintLine("  a.irdry <0..1>    HP 2.5 kHz dry blend back onto the IR -- pick attack");
        TtPrintLine("  a.irs             list IRs in /tonetrix/ir + that channel's current one");
        TtPrintLine("  a.iron on|off     IR on/off toggle (gates the IR, keeps it loaded)");
        TtPrintLine("  a.ir <name>       load an IR live (inst only; not saved to the preset)");
        TtPrintLine("  a.irnorm on|off   normalise the IR to 0 dB in-band (reloads it)");
        TtPrintLine("  a.irtaps          stream the channel's raw f32 IR taps (studio overlay)");
        TtPrintLine("  a.compauto on|off comp auto-makeup");
        TtPrintLine("  a.cgr             comp meter: peak GR + peak in since the last poll (studio)");
        TtPrintLine("  b.meter           CH B raw input peak + kind + phantom");
        TtPrintLine("  crash             why the last reset happened (fault / watchdog record kept from boot)");
        TtPrintLine("  levels: a.in.level / a.out.level, b.in.level / b.out.level (no b.trim/b.mix since 2026-12-07)");
        TtPrintLine("  sdbench [path]    measure SD read KB/s (default: current IR; pass a backing track)");
        TtPrintLine("  sdpins            SD line float/short test -- REMOVE the card first (checks CS/SCK/MOSI/MISO)");
        TtPrintLine("  sdcheck           re-run the microSD CMD0 test live (re-seat a card, then run -- no reboot)");
        TtPrintLine("  sdscope           loop CMD0 ~8 s so SCK/MOSI/CS/MISO repeat for a scope (card in)");
        TtPrintLine("  pindrive <n> <0|1> static push-pull drive of D<n>, held -- meter it (e.g. pindrive 6 1)");
        TtPrintLine("  fsend <path>      stream a file to the host (async, non-blocking; studio reassembles)");
        TtPrintLine("  fsend abort       stop a file transfer to the host");
        TtPrintLine("  irfiles           list /tonetrix/ir, one per line");
        TtPrintLine("  frm <path>        delete a card file under /tonetrix/ or /recordings/ (studio Library)");
        TtPrintLine("  fput begin|data|end|abort   write a file to the card (studio Save; tmp + rename)");
        TtPrintLine("  preload [a|b]     re-read presets/songs/IRs; a|b re-selects that channel's preset");
        TtPrintLine("  lplevel <0..2>    looper playback level");
        TtPrintLine("  tuner on|off      tuner");
        TtPrintLine("  phantom on|off    48 V, manual. Presets never turn it ON (they ask; arm here or menu 48V row). ON refused unless CH B preset has phantom: on");
        TtPrintLine("  gr on|off         GR band on the home screen");
        TtPrintLine("  meters on|off     home meter repaints (off = quiet I2C)");
        TtPrintLine("  i2c 100|400|1000  bus clock kHz -- see the note, edges not clock");
        TtPrintLine("  tunergate <rms>   tuner noise gate, default 0.0012 (~-58 dBFS)");
        TtPrintLine("  tunerdbg on|off   print every tuner estimate + verdict");
        TtPrintLine(" -- backing tracks --");
        TtPrintLine("  bk                list backing tracks");
        TtPrintLine("  bk <n>|off        play / stop a backing track");
        TtPrintLine("  takes             list /recordings, newest first");
        TtPrintLine("  take <n>|off      play a take once (n from `takes`, 0 = newest) / stop");
        TtPrintLine("  bklevel <0..2>    backing level");
        TtPrintLine("  reamp             USB reamp OUT status (streaming, packets, mix)");
        TtPrintLine("  reampmix <l> <r>  chain-in mix: 1 0 play / 0 1 bit-exact A/B / 1 1 over");
        TtPrintLine("  usbstat           USB-health line (packet mix, fill, counters)");
        TtPrintLine("  heartbeat on|off  the 5 s status line (default off)");
        TtPrintLine("  bk stat           ring %%, underruns, service vs budget");
        TtPrintLine("  bk bench          card read speed (audio WILL glitch)");
        TtPrintLine(" -- encoder diagnostics --");
        TtPrintLine("  enc               counts, raw A/B, rest state, then reset");
        TtPrintLine("  enc on|off        print each detent as it is banked");
        TtPrintLine("  encwatch on|off   print A/B on every change (finds a dry joint)");
        TtPrintLine("  encdet 2|4        quarter steps per detent (4 = full cycle)");
        TtPrintLine("  ---- and every dsp_chain command ----");
        dsp_chain_command("help");
        return;
    }
    if(strcmp(line, "status") == 0)  { PrintFullReport(); return; }
    if(strncmp(line, "enc ", 4) == 0)
    {
        g_enc_dbg = (strcmp(line + 4, "on") == 0);
        TtPrintLine("enc debug=%s  (turn ONE detent and count the lines)",
                     g_enc_dbg ? "on" : "off");
        g_enc_total = 0;
        g_enc_evts  = 0;
        return;
    }
    if(strncmp(line, "encwatch ", 9) == 0)
    {
        g_enc_watch = (strcmp(line + 9, "on") == 0);
        TtPrintLine("enc watch=%s -- hold the knob STILL and wiggle each leg in turn",
                     g_enc_watch ? "on" : "off");
        if(g_enc_watch)
            TtPrintLine("  a leg that is connected toggles its pin; a dry one never moves");
        return;
    }
    if(strncmp(line, "encdet ", 7) == 0)
    {
        int n = atoi(line + 7);
        if(n == 2 || n == 4)
        {
            g_q_per_detent = (int8_t)n;
            g_q_sub        = 0;
            TtPrintLine("quarter steps per detent = %d", n);
        }
        else
            TtPrintLine("encdet takes 4 (full cycle per click) or 2 (half cycle)");
        return;
    }
    if(strcmp(line, "enc") == 0)
    {
        TtPrintLine("encoder: %ld counts in %lu events since last reset",
                     (long)g_enc_total, (unsigned long)g_enc_evts);
        TtPrintLine("  raw A/B=%d%d  rest=%d%d  sub=%d",
                     (g_enc_raw >> 1) & 1, g_enc_raw & 1,
                     (g_q_rest >> 1) & 1, g_q_rest & 1, (int)g_q_sub);
        TtPrintLine("  ⚠ one detent should be ONE count.");
        g_enc_total = 0;
        g_enc_evts  = 0;
        return;
    }
    // SD recorder. `rec` = start (or report while running) · `rec stop` · `rec stat`.
    if(strcmp(line, "rec") == 0 || strcmp(line, "rec start") == 0)
    {
        if(recorder_active())
            TtPrintLine("  recording take %d, %lus -> %s  (`rec stop` to finish)", recorder_take(),
                         (unsigned long)recorder_seconds(), recorder_path());
        else
            RecStart();
        return;
    }
    if(strcmp(line, "rec stop") == 0)
    {
        if(recorder_active()) RecStop();
        else                  TtPrintLine("  not recording (last: %s)", *recorder_path() ? recorder_path() : "none");
        return;
    }
    if(strcmp(line, "rec stat") == 0)
    {
        uint32_t dropped = 0, max_us = 0, errs = 0;
        int      pct     = 0;
        recorder_stats(&dropped, &pct, &max_us, &errs);
        TtPrintLine("  rec %s take=%d %lus ring=%d%% dropped=%lu worst-write=%lu us errors=%lu  %s",
                     recorder_active() ? "ON" : "off", recorder_take(), (unsigned long)recorder_seconds(),
                     pct, (unsigned long)dropped, (unsigned long)max_us, (unsigned long)errs, recorder_path());
        return;
    }
    if(strcmp(line, "bk stat") == 0)
    {
        uint32_t un = 0, mx = 0;
        int      pct = 0;
        backing_stats(&un, &pct, &mx);
        TtPrintLine("backing: ring=%d%%  underruns=%lu  max service=%lu us"
                     "  (budget %lu us, chunk %lu B)",
                     pct, (unsigned long)un, (unsigned long)mx,
                     (unsigned long)backing_service_budget_us(),
                     (unsigned long)backing_chunk_bytes());
        // ⚠ Keep this SHORT. The first version ran past libDaisy's line buffer and was truncated
        // mid-word ("`bk $$"), which ate the following status line too.
        TtPrintLine("  ring near 2%% = budget under one chunk read (the Pico's failure)");
        backing_stats_reset();
        return;
    }
    if(strncmp(line, "bk bench", 8) == 0)
    {
        TtPrintLine("benching card (audio WILL glitch)...");
        int kbps = backing_bench(256);
        TtPrintLine("card: %d kB/s sequential  (48k stereo 16-bit demand = 187 kB/s)", kbps);
        return;
    }
    if(strcmp(line, "times") == 0)
    {
        TtPrintLine("worst-case us: flush=%lu render=%lu service=%lu loop=%lu PERIOD=%lums wraps=%lu",
                     (unsigned long)g_t_flush, (unsigned long)g_t_render,
                     (unsigned long)g_t_service, (unsigned long)g_t_loop,
                     (unsigned long)g_t_period, (unsigned long)g_t_wraps);
        TtPrintLine("cpu: %d%% avg  %d%% peak",
                     (int)(g_cpu_avg + 0.5f), (int)(g_cpu_pk + 0.5f));
        g_t_flush = g_t_render = g_t_service = g_t_loop = g_t_period = g_t_wraps = 0;
        // ⚠ Reset the CPU PEAK too, so it can be armed before a hard strum. A peak held since boot
        // answers "what was the worst ever", which is not the question when you are testing a
        // change -- and it never comes back down to tell you the change helped.
        g_cpu_pk = 0.f;
        TtPrintLine("(reset)");
        return;
    }
    if(strcmp(line, "usbaud") == 0)
    {
        // USB-audio health: dev state, streaming, frames sent, underruns, overruns, ring fill.
        // Type it a couple of seconds apart while the studio streams to see un/ov climb (the ~2 s
        // crackle) and whether fill is drifting to a limit.
        char buf[96];
        usb_audio_diag(buf, sizeof(buf));
        TtPrintLine("usbaud: %s", buf);
        return;
    }
    if(strcmp(line, "usbev") == 0 || strcmp(line, "usbev clear") == 0)
    {
        // USB episode log (2026-12-13): one line per iso-IN miss burst / underrun, with timing that splits
        // host-skipped-polls vs pedal-IRQ-masked vs producer stall. `usbev clear` resets it.
        if(line[5] == ' ') { usb_audio_ev_clear(); TtPrintLine("usbev cleared"); return; }
        char buf[320];
        for(int i = 0; usb_audio_ev_line(i, buf, sizeof(buf)); i++) TtPrintLine("%s", buf);
        return;
    }
    if(strcmp(line, "usbstat") == 0)
    {
        // Machine-parseable USB-health line for the studio panel (polled ~1/s). Packet-size histogram
        // + fill range are per-interval (reset on read); counters are cumulative.
        char buf[160];
        usb_audio_stat(buf, sizeof(buf));
        TtPrintLine("%s", buf);
        return;
    }
    if(strncmp(line, "heartbeat", 9) == 0)
    {
        if(strcmp(line + 9, " on") == 0)       g_heartbeat = true;
        else if(strcmp(line + 9, " off") == 0) g_heartbeat = false;
        TtPrintLine("heartbeat=%s  (5 s status line)", g_heartbeat ? "on" : "off");
        return;
    }
    if(strcmp(line, "reamp") == 0)
    {
        // Reamp OUT status: is the host streaming audio INTO the pedal, packets, ring fill, mix levels.
        TtPrintLine("reamp streaming=%u packets=%lu fill=%lu samples  live=%.2f reamp=%.2f",
                     (unsigned)tt_reamp_streaming(),
                     (unsigned long)tt_reamp_packets(),
                     (unsigned long)tt_reamp_ring_fill(),
                     (double)g_live_level, (double)g_reamp_level);
        // ⚠ Diagnostics for the after-idle scratch (2026-12-09): pads rising = ring STARVED (fixable in the
        // ring); incomp rising / packets stalled / pkt sizes odd = the OUT ENDPOINT. Ranges since last `reamp`.
        uint32_t c[15];
        tt_reamp_counters(c);
        TtPrintLine("reamp pads=%lu blk/%lu smp slips=%lu dups=%lu jumps=%lu fulldrop=%lu incomp=%lu pkt=%lu..%lu fill=%lu..%lu",
                     (unsigned long)c[0], (unsigned long)c[1], (unsigned long)c[2], (unsigned long)c[14],
                     (unsigned long)c[3], (unsigned long)c[4], (unsigned long)c[5], (unsigned long)c[6],
                     (unsigned long)c[7], (unsigned long)c[8], (unsigned long)c[9]);
        // silent-gap locator: usb = zeros arrived in the packets (host side); out = zeros the engine read
        TtPrintLine("reamp gaps usb=%lu (%lu smp) out=%lu (%lu smp)",
                     (unsigned long)c[10], (unsigned long)c[11], (unsigned long)c[12], (unsigned long)c[13]);
        return;
    }
    if(strncmp(line, "reampmix", 8) == 0)
    {
        // Set the chain-input mix: `reampmix <live> <reamp>`. live1/reamp0 = normal play; live0/reamp1 =
        // bit-exact A/B (recorded DRY through the chain); live1/reamp1 = play over the loop. Bare = report.
        char* p = (char*)line + 8;
        char* q = p;
        float lv = (float)strtod(p, &p);
        if(p != q)   // an argument was given
        {
            float rv = (float)strtod(p, &p);
            g_live_level  = lv < 0.f ? 0.f : lv;
            g_reamp_level = rv < 0.f ? 0.f : rv;
            // Starting a reamp (reamp inject > 0) → prime the OUT ring to target so playback never begins
            // from a ring that drifted to an edge over a long idle (the "crackly + out of sync" symptom).
            if(g_reamp_level > 0.f && tt_reamp_streaming()) tt_reamp_recenter();
        }
        TtPrintLine("reampmix live=%.2f reamp=%.2f  (streaming=%u)",
                     (double)g_live_level, (double)g_reamp_level, (unsigned)tt_reamp_streaming());
        return;
    }
    if(strcmp(line, "dfu") == 0)
    {
        TtPrintLine("rebooting to bootloader...");
        recorder_stop();
        System::Delay(200);
        System::ResetToBootloader(System::BootloaderMode::DAISY);
        return;
    }
    if(strcmp(line, "presets") == 0)
    {
        for(int i = 0; i < g_preset_count; i++)
            TtPrintLine("  %c%c%2d %-16s %-5s ir=%s", i == g_preset_idx[CH_A] ? 'A' : ' ',
                         i == g_preset_idx[CH_B] ? 'B' : ' ', i, dsp_chain_preset_name(i),
                         dsp_chain_kind_name(dsp_chain_preset_kind(i)), dsp_chain_preset_ir(i));
        return;
    }
    if(strncmp(line, "focus", 5) == 0)
    {
        const char* a = line + 5;
        while(*a == ' ') a++;
        if(*a == 'a' || *a == 'A') g_focus = CH_A;
        else if(*a == 'b' || *a == 'B') g_focus = CH_B;
        g_preset_pending = -1;
        g_oled_dirty     = true;
        TtPrintLine("focus=%c", dsp_chain_ch_letter(g_focus));
        return;
    }
    // ⚠ Channel-prefixed board commands (a.preset, b.meter, ...). Anything this does not claim falls
    // through to dsp_chain_command for the stage/param language (a.eq.mid_gain 3).
    if((line[0] == 'a' || line[0] == 'b' || line[0] == 'A' || line[0] == 'B') && line[1] == '.'
       && HandleChanCommand((line[0] == 'b' || line[0] == 'B') ? CH_B : CH_A, line + 2))
    {
        g_oled_dirty = true;
        return;
    }
    if(strncmp(line, "tuner ", 6) == 0)
    {
        g_tuner_on   = (strcmp(line + 6, "on") == 0);
        g_tune.valid = g_tune_shown.valid = false;   // ⚠ or arming shows LAST session's note
        g_tune_cand = -1;
        g_tune_aud_at = 0;
        g_oled_dirty = true;
        TtPrintLine("tuner=%s", g_tuner_on ? "on" : "off");
        return;
    }
    if(strcmp(line, "hpvol") == 0)           // query: copy the number into config.txt hp.vol
    {
        TtPrintLine("hpvol=%d (/63)  -> config.txt  hp.vol: %d", g_hp_vol, g_hp_vol);
        return;
    }
    if(strncmp(line, "hpvol ", 6) == 0)      // TPA6130A2 headphone volume, 6-bit word 0..63
    {
        int v = atoi(line + 6);
        if(v < 0) v = 0;
        if(v > 63) v = 63;
        g_hp_vol = (uint8_t)v;
        HpWrite(0x02, g_hp_vol & 0x3F);       // live, unmuted
        // audio-taper reference: 0x00 −59.5 | 0x0C −30 | 0x14 −20 | 0x20 −11 | 0x30 −1.7 | 0x3F +4 dB
        TtPrintLine("HP vol word = 0x%02X (%d/63)  [0x0C=-30 0x14=-20 0x20=-11 0x30=-1.7 0x3F=+4 dB]",
                     g_hp_vol, g_hp_vol);
        return;
    }
    if(strncmp(line, "hp ", 3) == 0)         // hp on | hp off
    {
        g_hp_on = (strcmp(line + 3, "on") == 0);
        HpWrite(0x01, g_hp_on ? 0xD0 : 0x00);
        TtPrintLine("HP amp=%s", g_hp_on ? "on (dual-mono)" : "off");
        return;
    }
    if(strncmp(line, "phantom ", 8) == 0)    // 48 V phantom enable (D26 PH_EN); default OFF
    {
        // ⚠ Bring the boost up with NO mic connected (or a condenser only). A dynamic/ribbon mic can
        // be damaged by phantom. Measure the 48 V rail + XLR pins 2/3 (each ~48 V, matched) unloaded.
        // ON only if CH B's preset wants it (PhantomSet refuses otherwise); stays until the next CH B preset load
        PhantomSet(strcmp(line + 8, "on") == 0);
        TtPrintLine("phantom 48V = %s  (D26 %s)%s", g_phantom_on ? "ON" : "off",
                     g_phantom_on ? "HIGH" : "LOW",
                     g_phantom_on ? "  -- NO dynamic/ribbon mic connected!" : "");
        return;
    }
    if(strncmp(line, "tunerdbg ", 9) == 0)
    {
        g_tune_dbg = (strcmp(line + 9, "on") == 0);
        TtPrintLine("tuner debug=%s  (gate %.4f, band %.0f-%.0f Hz, confirm %d, smooth %.2f)",
                     g_tune_dbg ? "on" : "off", (double)tuner_min_rms(),
                     (double)kTunerLoHz, (double)kTunerHiHz, kNoteConfirm, (double)kCentsSmooth);
        return;
    }
    if(strncmp(line, "tunergate ", 10) == 0)
    {
        // ⚠ Measure this, do not guess it. Too high and the tuner stops partway down a decaying
        // string; too low and a noisy room drives false readings and the display freezes. Default
        // 0.004 (~-48 dBFS) against a measured idle floor near -68.
        tuner_set_min_rms((float)atof(line + 10));
        TtPrintLine("tuner gate=%.4f  (~%.0f dBFS)", (double)tuner_min_rms(),
                     (double)(20.0 * log10((double)tuner_min_rms())));
        return;
    }
    if(strncmp(line, "i2c ", 4) == 0)
    {
        // ⚠ CLOCK RATE IS PROBABLY THE WRONG LEVER, and this exists to prove that on the bench
        // rather than argue it. EMI comes from the EDGE rate (dV/dt), which is set by the driver
        // impedance, the pull-ups and the bus capacitance -- NOT by the clock. Dropping 400 -> 100
        // kHz leaves every edge exactly as fast and stretches the burst to 4x the duration, so the
        // total number of edges is unchanged and the bus is active far longer. It may sound
        // different; it is not obviously better, and a full frame goes from ~24 ms to ~96 ms.
        //
        // The lever that genuinely softens edges is hardware: LARGER pull-ups (slower rise), or a
        // lower GPIO slew-rate setting on SCL/SDA.
        int khz = atoi(line + 4);
        I2CHandle::Config::Speed sp;
        if(khz == 100)       sp = I2CHandle::Config::Speed::I2C_100KHZ;
        else if(khz == 400)  sp = I2CHandle::Config::Speed::I2C_400KHZ;
        else if(khz == 1000) sp = I2CHandle::Config::Speed::I2C_1MHZ;
        else { TtPrintLine("i2c takes 100, 400 or 1000 (kHz)"); return; }

        if(!SetI2cKhz(khz))
        {
            TtPrintLine("⚠ i2c re-init FAILED -- display may be dead until reboot");
            return;
        }
        TtPrintLine("i2c=%d kHz (panel re-initialised)", khz);
        return;
    }
    if(strncmp(line, "meters ", 7) == 0)
    {
        g_meters_on  = (strcmp(line + 7, "on") == 0);
        g_oled_dirty = true;                 // one last repaint so the screen is not stale
        TtPrintLine("meters=%s", g_meters_on ? "on" : "off (home repaints on events only)");
        if(!g_meters_on)
            TtPrintLine("  ⚠ use this for any noise measurement -- no I2C traffic while idle");
        return;
    }
    if(strcmp(line, "constat") == 0)   // console writer health (never-block logger, 2026-12-08)
    {
        TtPrintLine("constat sent=%lu dropped=%lu stalls=%lu stalled=%d", (unsigned long)g_con_sent,
                    (unsigned long)g_con_dropped, (unsigned long)g_con_stalls, g_con_stalled ? 1 : 0);
        return;
    }
    if(strcmp(line, "grdbg") == 0)   // why the home GR row reads what it does (2026-12-07: grB stuck 0.0)
    {
        TtPrintLine("grdbg gr_on=%d meters_on=%d focus=%d bypass=%d peekA=%.4f peekB=%.4f kindB=%s",
                     g_gr_on ? 1 : 0, g_meters_on ? 1 : 0, g_focus, g_dsp_bypass ? 1 : 0,
                     (double)dsp_chain_comp_gr_peek(CH_A), (double)dsp_chain_comp_gr_peek(CH_B),
                     dsp_chain_kind_name(dsp_chain_kind(CH_B)));
        return;
    }
    if(strncmp(line, "gr ", 3) == 0)
    {
        g_gr_on      = (strcmp(line + 3, "on") == 0);
        g_oled_dirty = true;
        TtPrintLine("gr=%s", g_gr_on ? "on" : "off");
        return;
    }
    if(strcmp(line, "bk") == 0)
    {
        TtPrintLine("  %d track(s), playing=%d", backing_count(), backing_current());
        for(int i = 0; i < backing_count(); i++)
            TtPrintLine("  %c%d %s", i == backing_current() ? '*' : ' ', i, backing_name(i));
        return;
    }
    if(strncmp(line, "bk ", 3) == 0)
    {
        if(strcmp(line + 3, "off") == 0) { backing_stop(); TtPrintLine("bk off"); }
        else                             { backing_play(atoi(line + 3)); }
        return;
    }
    if(strcmp(line, "takes") == 0)
    {
        takes_scan();
        const int pl = takes_playing();
        TtPrintLine("  %d take(s) in /recordings%s", takes_count(), takes_truncated() ? " (newest only)" : "");
        for(int i = 0; i < takes_count(); i++)
        {
            const uint32_t s = takes_seconds(i);
            TtPrintLine("  %c%2d %04d %-8s %3lu:%02lu", i == pl ? '*' : ' ', i, takes_number(i), takes_stream(i),
                         (unsigned long)(s / 60), (unsigned long)(s % 60));
        }
        return;
    }
    if(strncmp(line, "take ", 5) == 0)
    {
        if(strcmp(line + 5, "off") == 0)
        {
            takes_stop();
            TtPrintLine("take off");
            return;
        }
        if(takes_count() == 0)
            takes_scan();                   // `take 0` straight after boot works without `takes` first
        const int i  = atoi(line + 5);
        const int rc = takes_play(i);
        if(rc == 0)
            TtPrintLine("  >> TAKE %s (%lus)", takes_path(i), (unsigned long)takes_seconds(i));
        else
            TtPrintLine("!! take %d: %s", i,
                         rc == TAKES_ERR_RECORDING ? "that take is being recorded" : backing_err_str(rc));
        g_oled_dirty = true;
        return;
    }
    if(strncmp(line, "sdbench", 7) == 0)   // measure SD read throughput (bit-bang SPI) -- sizes the file channel
    {
        const char* path = line + 7;
        while(*path == ' ') path++;
        if(!*path) path = g_irc[CH_A].name;           // default: the current IR (pass a big backing track for realism)
        FIL f;
        if(f_open(&f, path, FA_READ) != FR_OK) { TtPrintLine("sdbench: open FAILED: %s", path); return; }
        static uint8_t buf[2048] __attribute__((section(".sdram_bss")));   // keep it out of precious DTCM
        uint32_t total = 0, t0 = System::GetNow();
        int passes = 0;
        do {
            f_lseek(&f, 0);
            UINT br;
            do {
                if(f_read(&f, buf, sizeof buf, &br) != FR_OK) { br = 0; break; }
                total += br;
            } while(br == sizeof buf);
            passes++;
        } while(System::GetNow() - t0 < 300 && passes < 4000);   // loop ~300 ms so small files still time well
        uint32_t dt = System::GetNow() - t0;
        f_close(&f);
        float kbps = dt > 0 ? (float)total / 1.024f / (float)dt : 0.f;   // bytes/ms * 1000/1024
        TtPrintLine("sdbench %s: %lu B / %lu ms = %.0f KB/s (%d passes, 2 KB reads)",
                     path, (unsigned long)total, (unsigned long)dt, (double)kbps, passes);
        return;
    }
#ifdef TT_SD_SDMMC
    // ⚠ These bit-bang a CMD0 with CS low, which puts the card into SPI mode until VDD is cycled.
    // That would break the native SDMMC driver, so they're refused in this build.
    if(strcmp(line, "sdpu") == 0 || strcmp(line, "sdreset") == 0 || strcmp(line, "sdmiso") == 0)
    {
        TtPrintLine("%s: bit-bang SPI diagnostic -- not available in the SDMMC build (it would switch the card to SPI mode)", line);
        return;
    }
#endif
    if(strcmp(line, "sdpins") == 0)   // SD line float/short test -- REMOVE the card first.
    {                                 // toggles each SD pin's internal pull + checks it follows:
        sd_pin_check();               // a pin that won't follow = shorted or claimed by another peripheral.
        return;
    }
    if(strcmp(line, "sdcheck") == 0)  // re-run the boot microSD test (CMD0) LIVE -- re-seat a card then run this.
    {                                 // avoids a power-cycle whose boot report is lost before CDC enumerates.
        TestSd();                     // prints card-detect + CMD0 and updates the cached status `status` shows.
        return;
    }
    if(strncmp(line, "sdpower", 7) == 0)  // Rev A bodge: switch the SD VDD FET (D28). `sdpower on|off|cycle`.
    {
        const char* a = line + 7;
        while(*a == ' ') a++;
        if(strcmp(a, "off") == 0)        { SdLinesLow(); SdPowerOff(); TtPrintLine("sdpower: SD VDD OFF (D28 HIGH, data lines low -- card fully depowered)"); }
        else if(strcmp(a, "cycle") == 0) { SdPowerCycle(); sd_init();  TtPrintLine("sdpower: SD VDD power-cycled (lines low, off 150ms, on) + re-init"); }
        else                             { SdPowerOn(); sd_init();     TtPrintLine("sdpower: SD VDD ON (D28 LOW) + re-init"); }
        TtPrintLine("  (then `sdcheck` to re-read CMD0 -- 0x01 = card alive; after `off`, use `sdpower on` to restore)");
        return;
    }
    if(strcmp(line, "sdscope") == 0)  // loop sd_init continuously (~8 s) so SCK/MOSI/CS/MISO REPEAT for a scope.
    {
        TtPrintLine("sdscope: looping CMD0 ~30 s -- scope now. Trigger on CS (D1) falling.");
        TtPrintLine("  Daisy pins: SCK=D6 MOSI=D5 CS=D1 MISO=D4");
        TtPrintLine("  DM3AT pads: CLK=5 CMD=3 CS/DAT3=2 DAT0/MISO=7  (VDD=4 VSS=6)");
        uint32_t t0 = System::GetNow(), n = 0;
        while(System::GetNow() - t0 < 30000) { sd_init(); n++; }
        TtPrintLine("sdscope: %lu CMD0 cycles done", (unsigned long)n);
        return;
    }
    if(strncmp(line, "pindrive ", 9) == 0)  // STATIC push-pull drive of any D-pin -- measure its DC level with a DMM.
    {                                        // same shim path the SD bit-bang uses. `pindrive 6 1` then meter D6->GND.
        int pin = -1, val = -1;
        sscanf(line + 9, "%d %d", &pin, &val);
        if(pin >= 0 && pin <= 30 && (val == 0 || val == 1))
        {
            tt_shim_gpio_init((uint32_t)pin);
            tt_shim_gpio_set_dir((uint32_t)pin, 1);  // 1 = push-pull OUTPUT
            tt_shim_gpio_put((uint32_t)pin, val);
            TtPrintLine("D%d driven %s (push-pull) and HELD -- measure D%d to GND now.",
                         pin, val ? "HIGH (expect ~3.3V)" : "LOW (expect ~0V)", pin);
        }
        else
            TtPrintLine("usage: pindrive <0..30> <0|1>   e.g. 'pindrive 6 1' = SCK high, 'pindrive 1 1' = CS high");
        return;
    }
    if(strcmp(line, "sdpu") == 0)  // pull up the floating DAT1(D3)/DAT2(D2) lines, then re-run CMD0.
    {                               // the perfboard breakout pulled these up; the bare DM3AT doesn't.
        tt_shim_gpio_pull_up(3);    // SD_DAT1 -> Daisy D3
        tt_shim_gpio_pull_up(2);    // SD_DAT2 -> Daisy D2
        System::Delay(5);           // let the ~40k pull-ups settle
        TtPrintLine("DAT1(D3)+DAT2(D2) internal pull-ups ON -- re-running CMD0:");
        TestSd();                   // TestSd never touches D2/D3, so the pull-ups persist through it.
        return;
    }
    if(strcmp(line, "sdreset") == 0)  // aggressive clock-reset: can a long clock train recover a cold-boot card?
    {
        sd_cs.Init(tt::P(tt::kSdCs), GPIO::Mode::OUTPUT);
        sd_sck.Init(tt::P(tt::kSdSck), GPIO::Mode::OUTPUT);
        sd_mosi.Init(tt::P(tt::kSdMosi), GPIO::Mode::OUTPUT);
        sd_miso.Init(tt::P(tt::kSdMiso), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
        uint8_t r = 0xFF;
        for(int attempt = 0; attempt < 4 && r != 0x01; attempt++)
        {
            sd_cs.Write(true);
            sd_mosi.Write(true);
            for(int i = 0; i < 256; i++) SdByte(0xFF);   // ~2048 dummy clocks, CS HIGH
            System::Delay(2);
            sd_cs.Write(false);                           // select + CMD0
            const uint8_t cmd0[] = {0x40, 0x00, 0x00, 0x00, 0x00, 0x95};
            for(size_t i = 0; i < sizeof(cmd0); i++) SdByte(cmd0[i]);
            r = 0xFF;
            for(int i = 0; i < 16 && r == 0xFF; i++) r = SdByte(0xFF);
            sd_cs.Write(true);
            SdByte(0xFF);
            TtPrintLine("sdreset attempt %d: CMD0 = 0x%02X", attempt + 1, r);
            System::Delay(10);
        }
        TtPrintLine(r == 0x01 ? "  RECOVERED -> firmware reset works (no hardware needed)"
                               : "  still 0xFF -> card POR hung; needs a VDD power-cycle (load switch)");
        g_sd_r1 = r;
        return;
    }
    if(strcmp(line, "sdmiso") == 0)  // is the card DRIVING MISO at all? flip D4 to pull-DOWN and clock it.
    {
        sd_cs.Init(tt::P(tt::kSdCs), GPIO::Mode::OUTPUT);
        sd_sck.Init(tt::P(tt::kSdSck), GPIO::Mode::OUTPUT);
        sd_mosi.Init(tt::P(tt::kSdMosi), GPIO::Mode::OUTPUT);
        sd_miso.Init(tt::P(tt::kSdMiso), GPIO::Mode::INPUT, GPIO::Pull::PULLDOWN);  // ← pull-DOWN
        System::Delay(10);
        sd_cs.Write(true);
        sd_sck.Write(false);
        for(int i = 0; i < 10; i++) SdByte(0xFF);         // warm-up, CS high
        sd_cs.Write(false);                               // select the card
        const uint8_t cmd0[] = {0x40, 0x00, 0x00, 0x00, 0x00, 0x95};
        for(size_t i = 0; i < sizeof(cmd0); i++) SdByte(cmd0[i]);
        uint8_t  last = 0x00;
        int      nz   = 0;
        for(int i = 0; i < 16; i++) { uint8_t b = SdByte(0xFF); if(b != 0x00) nz++; last = b; }
        sd_cs.Write(true);
        SdByte(0xFF);
        TtPrintLine("MISO pull-DOWN, CMD0: last=0x%02X, non-zero bytes=%d of 16", last, nz);
        TtPrintLine("  all 0x00  -> card is NOT driving MISO (silent / no DAT0 contact)");
        TtPrintLine("  any 1-bits-> card IS driving MISO high (alive, overpowers pull-down)");
        return;
    }
    if(strcmp(line, "scktoggle") == 0)  // toggle D6 ALONE, 50%% duty ~250 kHz, 8 s -- scope-free amplitude test.
    {
        tt_shim_gpio_init(6);
        tt_shim_gpio_set_dir(6, 1);      // push-pull output
        TtPrintLine("D6 toggling 50%% ~250 kHz for 30 s. DMM (DC V) on D6->GND:");
        TtPrintLine("  ~1.6 V = reaching full 3.3 V (clock FINE)  |  ~0.3 V = stuck at ~600 mV (clock WEAK)");
        uint32_t t0 = System::GetNow();
        while(System::GetNow() - t0 < 30000)
        {
            tt_shim_gpio_put(6, 1);
            System::DelayUs(2);
            tt_shim_gpio_put(6, 0);
            System::DelayUs(2);
        }
        TtPrintLine("scktoggle done (D6 left low)");
        return;
    }
    if(strncmp(line, "fput ", 5) == 0)    // host -> card file write (studio Save), see FputCommand
    {
        FputCommand(line + 5);
        return;
    }
    // frm <path> (2026-12-15): delete a file on the card — the studio's Library removes an IR or a take this way.
    // Under /tonetrix/ or /recordings/, no "..". Answers "frm ok <path>" / "frm err <reason>".
    if(strncmp(line, "frm ", 4) == 0)
    {
        const char* path = line + 4;
        const bool rec = strncmp(path, "/recordings/", 12) == 0; // takes (studio Library → Recordings)
        if((!rec && strncmp(path, "/tonetrix/", 10) != 0) || strstr(path, "..")) { TtPrintLine("frm err path"); return; }
        if(g_fput_open) { TtPrintLine("frm err busy"); return; }
        // never delete under an open file: THE take being recorded or played back (others are fine)
        if(rec && recorder_active() && strcmp(recorder_path(), path) == 0) { TtPrintLine("frm err recording"); return; }
        if(rec && takes_playing() >= 0 && strcmp(takes_path(takes_playing()), path) == 0) { TtPrintLine("frm err playing"); return; }
        const bool bk = strncmp(path, "/tonetrix/backing/", 18) == 0;
        if(bk && strcasecmp(backing_current_path(), path) == 0) { TtPrintLine("frm err playing"); return; }
        const FRESULT fr = f_unlink(path);
        if(bk && (fr == FR_OK || fr == FR_NO_FILE)) backing_scan(); // `bk` + songs see it gone at once
        if(fr == FR_OK || fr == FR_NO_FILE) TtPrintLine("frm ok %s", path); // already gone = the same outcome
        else TtPrintLine("frm err %d", (int)fr);
        return;
    }
    if(strncmp(line, "preload", 7) == 0 && (line[7] == 0 || line[7] == ' '))
    {
        const char c = line[7] ? line[8] : 0;   // `preload` alone / `preload none`: re-read, re-select nothing
        PresetsReload((c == 'a' || c == 'A') ? CH_A : (c == 'b' || c == 'B') ? CH_B : -1);
        return;
    }
    if(strcmp(line, "irfiles") == 0)      // the whole /tonetrix/ir list, one per line (2026-12-16: the `irs`
    {                                     // line caps at 128 B and dropped all but ~3 names)
        TtPrintLine("irfiles %d", g_ir_file_count);
        for(int i = 0; i < g_ir_file_count; i++) TtPrintLine("  %s", g_ir_files[i]);
        return;
    }
    if(strcmp(line, "fsend abort") == 0)  // stop a transfer in flight (2026-12-15: a studio restart mid-download
    {                                     // left the pedal streaming the rest of a take into the new session)
        const bool was = g_fsend_active;
        if(was) FsendFinish();
        TtPrintLine("fsend aborted%s", was ? "" : " (none)");
        return;
    }
    if(strncmp(line, "fsend ", 6) == 0)   // async file -> host (non-blocking, foreground-paced over CDC)
    {
        FsendStart(line + 6);
        return;
    }
    if(strcmp(line, "levels") == 0)   // RMS of DRY vs WET since the last call -> loudness match (not peaks)
    {
        uint32_t n = g_lvl_n;
        if(n == 0) { TtPrintLine("levels: no samples — play, then `levels` again"); return; }
        double rd = sqrt(g_lvl_dry / (double)n), rw = sqrt(g_lvl_wet / (double)n);
        g_lvl_dry = g_lvl_wet = 0.0; g_lvl_n = 0;   // reset the window
        double ddb = 20.0 * log10(rd > 1e-9 ? rd : 1e-9);
        double wdb = 20.0 * log10(rw > 1e-9 ? rw : 1e-9);
        TtPrintLine("levels n=%lu (%.2fs)  DRY=%.1f  WET=%.1f dBFS RMS  WET-DRY=%+.2f dB",
                     (unsigned long)n, (double)n / 48000.0, ddb, wdb, wdb - ddb);
        return;
    }
    if(strncmp(line, "bklevel ", 8) == 0)
    {
        backing_set_level((float)atof(line + 8));
        TtPrintLine("bklevel=%.2f", (double)backing_level());
        return;
    }
    if(strncmp(line, "lplevel ", 8) == 0)
    {
        looper_set_level((float)atof(line + 8));
        TtPrintLine("lplevel=%.2f", (double)looper_level());
        return;
    }

    // ⚠ `dump` prints the chain stages AND the board-level state the chain does not know about
    // (IR, ir.dry, byp/bk/lp levels, preset, pga). Keys match presets.txt so the numbers are
    // copy-ready. Without this the dump omitted the IR and everything outside dsp_chain.
    if(strcmp(line, "drive") == 0)
    {
        // Reboot INTO USB drive mode so the host (the studio's Sync) can write the card. Audio stops and
        // the pedal returns as a USB mass-storage disk; ejecting it on the host resets it back to normal
        // (auto-return, bench-verified 2026-11-27). A power cycle is only the fallback.
        TtPrintLine(">> entering USB drive mode -- resetting; the pedal will mount as a disk.");
        TtPrintLine(">> eject it on the host to return to normal (power-cycle if it doesn't).");
        System::Delay(40);                // let the line flush over CDC before the reset
        RebootToDriveMode();              // never returns
        return;
    }

    if(strcmp(line, "crash") == 0)   // the kept boot crash record (the boot print is usually missed)
    {
        CrashPrintKept();
        return;
    }
    if(strcmp(line, "dump") == 0)
    {
        // ⚠ Per channel: the chain's own stages, then the board-level keys the chain cannot see. Keys
        // match presets.txt so a dumped value is copy-ready (the studio's Save composes from this).
        for(int ch = 0; ch < TT_N_CH; ch++)
        {
            const char    L = dsp_chain_ch_letter(ch);
            const ChanIr& c = g_irc[ch];
            const int     i = g_preset_idx[ch];
            dsp_chain_command(ch == CH_B ? "b.dump" : "a.dump");
            TtPrintLine("--- CH %c board ---", L - 32);
            TtPrintLine("    %c.preset    = %s  [%d/%d]  kind=%s", L,
                         (g_preset_count > 0 && i >= 0) ? dsp_chain_preset_name(i) : "-", i + 1, g_preset_count,
                         dsp_chain_kind_name(dsp_chain_kind(ch)));
            TtPrintLine("    %c.ir        = %s%s (%d taps)", L, c.active ? "" : "!", c.active ? c.name : "none", c.len);
            TtPrintLine("    %c.ir.dry    = %6.2f    [0..1]  HP 2.5 kHz dry blend (0 = pure IR)", L, (double)c.dry);
            TtPrintLine("    %c.ir.norm   = %6d    [0..1]  IR normalised to 0 dB in-band (x%.4f applied)", L,
                         c.norm ? 1 : 0, (double)c.norm_applied);
            TtPrintLine("    %c.comp.auto = %6d    [0..1]  comp auto-makeup", L, dsp_chain_comp_auto(ch) ? 1 : 0);
            TtPrintLine("    %c.byp.level = %6.2f    [0..8]  bypass make-up (1.00 = true unity)", L,
                         (double)dsp_chain_byp_level(ch));
        }
        TtPrintLine("--- board ---");
        TtPrintLine("    bk.level    = %6.2f    [0..2]  backing bed", (double)backing_level());
        TtPrintLine("    lp.level    = %6.2f    [0..2]  looper playback", (double)looper_level());
        TtPrintLine("    heap        = %lu / %lu B  (D2 SRAM high-water: 2 convolvers + CH B FX)",
                     (unsigned long)HeapUsed(), (unsigned long)(kHeapLimit - 0x30008000u));
        // want = CH B's preset asks for 48 V (voice/ref + `phantom: on`): the studio enables its 48V button on it
        TtPrintLine("    bypass=%s  tuner=%s  phantom=%s  want=%s  focus=%c", g_dsp_bypass ? "on" : "off",
                     g_tuner_on ? "on" : "off", g_phantom_on ? "on" : "off", g_phantom_want ? "on" : "off",
                     dsp_chain_ch_letter(g_focus));
        return;
    }

    // ⚠ Everything else goes to dsp_chain_command, which already implements the full stage/param
    // language from the Pico build -- "bypass on", "eq.low 3", "comp off" and so on. It returns
    // false for anything it does not recognise.
    if(!dsp_chain_command(line))
        TtPrintLine("? '%s' -- try 'help'", line);
    g_oled_dirty = true;
}

static void PrintFullReport()
{
    TtPrintLine("");
    TtPrintLine("--- Tone Trixter Seed3 bring-up (on demand) ---");
    TtPrintLine("  [1] board      : %s", g_board_ok ? "Daisy Seed3   PASS" : "WRONG         FAIL");
    TtPrintLine("  [2] i2c 0x%02X   : %s", tt::kOledI2cAddr,
                 g_i2c_ok ? "FOUND         PASS" : "absent        FAIL");
    TtPrintLine("  [3] inputs     : bypass%c tuner%c  enc SW%c   (# = pressed)",
                 inputs[0].gpio.Read() ? '.' : '#', inputs[1].gpio.Read() ? '.' : '#',
                 g_enc.Pressed() ? '#' : '.');
    TtPrintLine("  [4] microSD    : CMD0=0x%02X %s · card-detect %s", g_sd_r1,
                 g_sd_ok ? "PASS" : (g_sd_r1 == 0x00 ? "MISO STUCK LOW" : "no card"),
                 g_sd_cd ? "HIGH" : "LOW");
    TtPrintLine("  display        : %s (runtime retries %lu)", oled_ok ? "initialised" : "not running -- retrying every 3 s",
                (unsigned long)g_oled_retries);
    TtPrintLine("  [5] audio      : sr=%d blk=%lu cb=%lu clips=%lu dsp=%s",
                 (int)hw.AudioSampleRate(), (unsigned long)g_cb_size,
                 (unsigned long)g_cb_count, (unsigned long)g_clips,
                 g_dsp_bypass ? "BYPASS" : "ENGAGED");
    TtPrintLine("  [6] SD/preset  : %s", g_sd_status);
    CrashPrintKept();   // why the last reset happened (watchdog/fault record kept from boot)
    for(int ch = 0; ch < TT_N_CH; ch++)
        TtPrintLine("  [6] CH %c IR    : %s (%d taps)", ch == CH_B ? 'B' : 'A',
                     g_irc[ch].active ? g_irc[ch].name : "none loaded", g_irc[ch].len);
    TtPrintLine("  ⚠ audio tests need the 9 V JACK. On USB the rail sits ~4.9 V and the");
    TtPrintLine("    op-amp daughter is outside its common-mode range.");
    TtPrintLine("  encoder: hold 2 s = stats (cpu, clips, ring) · hold 5 s = DFU · held at POWER-UP = USB drive");
    TtPrintLine("-----------------------------------------------");
}

// =====================================================================================================
// USB DRIVE MODE -- the SD card as a USB disk, so it never has to leave the enclosure.
//
// Gesture: ENCODER HELD while power is applied. Decided here, before StartLog() claims the USB port
// for the CDC console and before anything mounts the card, and the only exit is a power cycle.
// Both are load-bearing (audio/usb_msc.h): the host has raw block access and caches it, so the
// pedal must never be a FatFs client and a USB disk at the same time, in either order.
//
// ⚠ Read the switch TWICE, 30 ms apart, after the pull-up has settled. Init-then-read reports a
// false LOW on every pin ([[feedback_gpio_settle_before_first_read]]), which would drop into drive
// mode on every power-up. A stuck-low switch still would -- the panel says so in that case.
static bool BootGestureUsbDrive(void)
{
    GPIO sw;
    sw.Init(tt::P(tt::kEncSw), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
    System::Delay(20);
    if(sw.Read())
        return false;                       // released (pull-up wins) -- the normal boot
    System::Delay(30);
    return !sw.Read();                      // still held
}

// Never returns. Deliberately does NOT reuse the diagnostics' bring-up: no console, no audio, no
// FatFs, no encoder sampler -- the fewer things running beside the USB interrupt, the better.
static void UsbDriveMode(void)
{
    // ⚠ USB FIRST -- before the display, the I2C bus and the SD card. Found by bisection on
    // 2026-09-13 (the CDC console standing in for the disk, started at three points in this path):
    // with the display or the card initialised ahead of the USB stack the host saw nothing, or a
    // half-enumerated device with no strings; started straight after hw.Init() it enumerates.
    // Mechanism not identified; the order is what is known to work, and the storage callbacks
    // tolerate the card not being ready yet (a host polls a removable drive until it is).
    // The second half of the fix is in usb_msc_start(): the OTG core's ULPI clock must be disabled
    // for Sleep, because this loop idles in __WFI.
    const bool usb_ok = usb_msc_start();
    hw.SetLed(true);

    // Display, same recipe as the diagnostics (reset pin driven, then the bus).
    static GPIO oled_res;
    oled_res.Init(tt::P(tt::kOledRes), GPIO::Mode::OUTPUT);
    oled_res.Write(false);
    System::Delay(10);
    oled_res.Write(true);
    System::Delay(50);
    // ⚠ I2C BUS RECOVERY (2026-12-09). A reset (console `dfu`, a flash, a watchdog) that lands mid-byte of an OLED
    // DMA flush leaves the cable-mounted SH1106 -- NOT reset with the MCU -- holding SDA low, waiting for clocks.
    // The bus stays jammed, the probe then fails ("[2] i2c 0x3C absent") and the pedal runs with a dark/frozen
    // display until a power-cycle. Standard cure: clock SCL up to 9 times (open-drain, ~100 kHz) until the slave
    // lets SDA go, then make a STOP (SDA low -> high while SCL high). Harmless on an idle bus.
    {
        GPIO scl, sda;
        scl.Init(tt::P(tt::kOledScl), GPIO::Mode::OPEN_DRAIN, GPIO::Pull::PULLUP);
        sda.Init(tt::P(tt::kOledSda), GPIO::Mode::OPEN_DRAIN, GPIO::Pull::PULLUP);
        sda.Write(true);
        scl.Write(true);
        System::DelayUs(10);
        for(int i = 0; i < 9 && !sda.Read(); i++)
        {
            scl.Write(false); System::DelayUs(5);
            scl.Write(true);  System::DelayUs(5);
        }
        sda.Write(false); System::DelayUs(5);   // STOP: SDA rises while SCL is high
        scl.Write(true);  System::DelayUs(5);
        sda.Write(true);  System::DelayUs(10);
        scl.DeInit();
        sda.DeInit();
    }
    g_i2c_cfg.periph         = I2CHandle::Config::Peripheral::I2C_1;
    g_i2c_cfg.speed          = I2CHandle::Config::Speed::I2C_400KHZ;
    g_i2c_cfg.mode           = I2CHandle::Config::Mode::I2C_MASTER;
    g_i2c_cfg.pin_config.scl = tt::P(tt::kOledScl);
    g_i2c_cfg.pin_config.sda = tt::P(tt::kOledSda);
    if(g_i2c_h.Init(g_i2c_cfg) == I2CHandle::Result::OK)
    {
        tt_oled_init(g_i2c_h, tt::kOledI2cAddr);
        oled_ok = true;
    }

    auto screen = [](const char* l1, const char* l2, const char* l3, const char* l4,
                     const char* l5 = nullptr) {
        if(!oled_ok)
            return;
        oled_clear();
        oled_text(0, 0, "-- USB DRIVE --");
        if(l1) oled_text(0, 16, l1);
        if(l2) oled_text(0, 24, l2);
        if(l3) oled_text(0, 32, l3);
        if(l4) oled_text(0, 40, l4);
        if(l5) oled_text(0, 48, l5);   // eject diagnostics (usb_msc_eject_diag)
        oled_text(0, 56, "eject to exit");   // auto-return; power-cycle is the fallback
        oled_flush();
    };

    // ⚠ CARD-READER BEHAVIOUR (2026-11-20). Do NOT demand a working card at entry. On Rev A the card's
    // power-on reset hangs when it powers up on the shared +3V3D rail at cold boot (pcb_rev_b_backlog #6).
    // ✅ The Rev A bodge (D28 SD-VDD load switch) now powers the card up cleanly BEFORE this runs (main()
    // switches it on after the inrush), so a cold-booted card mounts here without a physical re-insert.
    // Without the bodge, only a physical re-insert power-cycles it. So this mounts like a USB card reader: enumerate with no
    // media and run sd_init() when a card is (re-)inserted -- a fresh insert powers up clean because the
    // SPI lines are already driven. A card already good at entry (insert-after-boot, or Rev B's load
    // switch) mounts immediately. The MSC storage callbacks gate on sd_is_ready(), so the host just polls
    // the removable drive until media appears.
    static GPIO sd_cd_pin;
    sd_cd_pin.Init(tt::P(tt::kSdCd), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
    auto card_in = [&sd_cd_pin]() { return !sd_cd_pin.Read(); };  // CD is active-low: low = card present

    char cap[22] = "insert a card";
    screen("card...", nullptr, nullptr, nullptr);
    if(card_in() && sd_init())
    {
        const uint32_t mb = sd_sector_count() / 2048u;           // 512-byte sectors -> MB
        snprintf(cap, sizeof(cap), "card %lu MB", (unsigned long)mb);
    }

    if(!usb_ok)
    {
        screen(cap, "USB init FAILED", nullptr, nullptr);
        for(;;)
            __WFI();
    }

    // Idle on __WFI (SysTick and the USB interrupt both wake it); repaint on change, 4 Hz at most.
    uint32_t last = 0, lr = 0xFFFFFFFFu, lw = 0xFFFFFFFFu, le = 0xFFFFFFFFu;
    bool     lc = false, lready = false, lpresent = false;
    char     lej[22] = "";
    for(;;)
    {
        __WFI();
        const uint32_t now = System::GetNow();
        if((uint32_t)(now - last) < 250)
            continue;
        last = now;

        // AUTO-RETURN (v2): the host ejected the disk -> reset straight back to normal, no power cycle.
        if(usb_msc_host_ejected())
        {
            screen(cap, "host ejected", "resuming...", nullptr);
            System::Delay(300);
#ifdef TT_SD_SDMMC
            sd_park();   // ⚠ leave the card idle + the bus quiet: a written card came back MUTE otherwise (2026-12-08)
#endif
            NVIC_SystemReset();
        }

        // Track the card like a reader. Touch the SD bus ONLY while not ready -- once ready the host owns
        // it and sd_init() must never race the MSC read/write ISR.
        const bool present = card_in();
        if(present && !sd_is_ready())
        {
            if(sd_init())                                        // (re-)insert powers up clean -> mounts
            {
                const uint32_t mb = sd_sector_count() / 2048u;
                snprintf(cap, sizeof(cap), "card %lu MB", (unsigned long)mb);
            }
        }
        else if(!present && sd_is_ready())
        {
            sd_set_offline();                                    // card pulled -> host sees media gone
        }

        const bool     ready = sd_is_ready();
        const bool     c = usb_msc_configured();
        const uint32_t r = usb_msc_reads(), w = usb_msc_writes(), e = usb_msc_errors();
        hw.SetLed(ready ? (((now / 250) & 1) || r != lr || w != lw) : ((now / 500) & 1));
        char ej[22];
        usb_msc_eject_diag(ej, sizeof(ej));  // md/ss/pa: what the host sent at eject (see usb_msc.h)
        const bool ej_changed = strcmp(ej, lej) != 0;
        if(!ej_changed && c == lc && r == lr && w == lw && e == le && ready == lready
           && present == lpresent)
            continue;                        // nothing changed
        lc = c; lr = r; lw = w; le = e; lready = ready; lpresent = present;
        strcpy(lej, ej);
        if(!ready)
            screen(present ? "RE-INSERT CARD" : "INSERT CARD",
                   present ? "to power-cycle it" : nullptr, nullptr, nullptr);
        else
        {
            char rw[22], er[22];
            snprintf(rw, sizeof(rw), "rd %lu  wr %lu", (unsigned long)r, (unsigned long)w);
            snprintf(er, sizeof(er), "errors %lu", (unsigned long)e);
            screen(cap, c ? "host: connected" : "host: waiting", rw, e ? er : nullptr, ej);
        }
    }
}

int main(void)
{
    hw.Init();
    InstallFaultVectors();   // in-place VTOR patch → our fault handlers (capture CFSR/PC on a CPU fault)

    // ⚠ POWER THE microSD BEFORE ANYTHING TOUCHES IT (Rev A cold-boot bodge, D28 / kSdPwrEn). The card
    // was held OFF through the power-on inrush by the bodge FET's gate->source resistor, so its POR
    // could not latch; now the rails are stable, so switch it on cleanly. ⚠ Must precede BOTH the
    // USB-drive-mode sd_init() just below AND the normal [6] mount. See
    // private/docs/sd_coldboot_bodge_revA.md.
    SdPowerOn();
    System::Delay(10);       // VDD rise through C_out + the card's own power-on reset, before any sd_init

    // ⚠ USB DRIVE MODE is decided FIRST -- before the CDC logger takes the USB port. Either the encoder
    // gesture at power-up, OR the `drive` command set the reset-surviving flag before resetting us here.
    if(BootGestureUsbDrive() || DriveFlagTakeIfSet())
        UsbDriveMode();                     // never returns
    // ⚠ StartLog(FALSE) -- do NOT wait for a PC.
    //
    // StartLog(true) blocks until a terminal opens, which means on a 9 V supply with no USB the
    // board hangs here forever and never reaches the diagnostics at all. That made the onboard LED
    // useless as a "did it boot" indicator on battery/adapter power (2026-09-05).
    //
    // The boot report is instead REPEATED periodically in the monitor loop, so a terminal attached
    // at any time still sees the results. Better than blocking: the board always runs.
    // ⚠ USB: start the COMPOSITE Audio+CDC device, in place of StartLog() (which would init plain CDC
    // on the same handle and port). The composite's CDC half IS libDaisy's CDC, so the console, the
    // logger (CDC_Transmit_FS) and UsbRx all work exactly as before -- the 4-ch audio input just rides
    // alongside on EP 0x83. ALWAYS-ON: it enumerates as a soundcard whenever plugged, no gesture (the
    // bypass-hold gesture is gone). Sits where StartLog did, already ahead of the display / I2C / SD
    // (the USB-first ordering rule from drive mode). ⚠ Audio is only VALID on the 9 V jack; on
    // USB-only power the front-end Vref is out of spec, but it still enumerates and the pedal still runs.
    usb_audio_start();
    setvbuf(stdout, NULL, _IONBF, 0);   // printf → _write immediately, not at 1 kB (see _write above)
    hw.usb_handle.SetReceiveCallback(UsbRx, UsbHandle::FS_INTERNAL);

    // Heartbeat immediately, before anything that could block or fail, so the LED proves the board
    // booted even with no console attached at all.
    for(int i = 0; i < 6; i++)
    {
        hw.SetLed(i % 2 == 0);
        System::Delay(80);
    }
    hw.SetLed(false);

    // ⚠ SYNC PREAMBLE for the CDC enumeration race. StartLog(false) prints before the host's USB
    // CDC is up, so the first bytes are dropped/garbled ("===$$"). We can't wait for a connect flag
    // (libDaisy's CDC never exposes one), so instead: a short settle, then a run of THROWAWAY
    // newlines -- if enumeration finishes during these, the banner below lands intact. It does not
    // block on the host, so battery/adapter boot is unaffected (2026-09-27).
    System::Delay(400);
    for(int i = 0; i < 6; i++)
        TtPrintLine("");

    TtPrintLine("=============================================");
    TtPrintLine(" Tone Trixter -- Daisy Seed3 bring-up");
    TtPrintLine(" built " __DATE__ " " __TIME__ "  build id %s", tt_build_id);
    TtPrintLine("=============================================");

    CrashReportAtBoot();     // print + clear any watchdog/fault record that survived the last reset

    int failures = 0;

    TtPrintLine("");
    TtPrintLine("[1] board identity");
    bool board_ok = CheckBoard();
    TtPrintLine("  %s", board_ok ? "PASS" : "FAIL -- expected Daisy Seed3");
    g_board_ok = board_ok;
    failures += board_ok ? 0 : 1;

    TtPrintLine("");
    TtPrintLine("[2] I2C1 bus scan (SCL=D%d SDA=D%d)", tt::kOledScl, tt::kOledSda);
    I2CHandle&        i2c = g_i2c_h;      // file-scope, so `i2c <khz>` can re-init it live
    I2CHandle::Config& cfg = g_i2c_cfg;
    cfg.periph         = I2CHandle::Config::Peripheral::I2C_1;
    cfg.speed          = I2CHandle::Config::Speed::I2C_400KHZ;
    cfg.mode           = I2CHandle::Config::Mode::I2C_MASTER;
    cfg.pin_config.scl = tt::P(tt::kOledScl);
    cfg.pin_config.sda = tt::P(tt::kOledSda);

    // ⚠ DRIVE THE OLED'S RESET PIN BEFORE TOUCHING THE BUS.
    //
    // RES (D13) is ACTIVE LOW. Left as an unconfigured input it floats, and the SH1106 comes out of
    // reset -- or does not -- differently on each power-up. That is an intermittent that jiggling
    // cannot reproduce, because it is not mechanical.
    //
    // ⚠ It was masked until 2026-09-05 by StartLog(true), which blocked for SECONDS waiting for a
    // terminal and gave the pin ample time to drift high. Switching to StartLog(false) cut that to
    // ~480 ms and the intermittent appeared. The delay was never the fix -- it was the disguise.
    //
    // Assert reset, hold, release, then let the controller come up before addressing it. The pin is
    // left DRIVEN HIGH afterwards, never floating.
    static GPIO oled_res;
    oled_res.Init(tt::P(tt::kOledRes), GPIO::Mode::OUTPUT);
    oled_res.Write(false);
    System::Delay(10);
    oled_res.Write(true);
    System::Delay(50);

    // ⚠ The 4-pin OLED has no RES — the pulse above is for the old 7-pin module. Free the bus by hand
    // instead, in case a warm reset left the SH1106 mid-byte (see I2cBusRecover).
    I2cBusRecover();

    bool i2c_ok = false;
    if(i2c.Init(cfg) != I2CHandle::Result::OK)
        TtPrintLine("  I2C init FAILED");
    else
    {
        i2c_ok = ScanI2c(i2c);
        // ⚠ THE RETRY IS PART OF THE FIX, not a nicety. Bench 2026-12-14, warm `dfu` resets: with the
        // recovery but a broken retry the OLED came up ABSENT; with the retry working it came up FOUND --
        // the first scan after a warm reset can miss a panel that answers a moment later. Before the AF
        // re-mux in I2cBusRecover, every retry killed the bus outright (the HP amp vanished too).
        // ⚠ Boot only: a runtime recover+scan (tried as an `i2cscan` command) reported PHANTOM
        // responders (0x17, 0x48, 0x23, 0x54) 2 runs in 3 with audio running -- do not add a live
        // self-heal on top of this without understanding that first.
        for(int attempt = 2; !i2c_ok && attempt <= 3; attempt++)
        {
            TtPrintLine("  OLED not answering -- recovering the I2C bus, attempt %d/3", attempt);
            System::Delay(20);
            I2cBusRecover();
            if(i2c.Init(cfg) == I2CHandle::Result::OK)
                i2c_ok = ScanI2c(i2c);
        }
        // bring up the TPA6130A2 headphone monitor (bus up, OLED or not) -- verified, see HpAmpVerify
        const bool hp_ok = HpAmpApplyVerified(5);
        TtPrintLine("  HP amp (TPA6130A2 0x60): %s, vol %d/63 %s (`hpvol`/`hp` to adjust)",
                     g_hp_on ? "dual-mono ON" : "off", g_hp_vol,
                     hp_ok ? "verified" : "!! NOT VERIFIED -- rechecked after boot");
    }
    TtPrintLine("  %s", i2c_ok ? "PASS" : "FAIL");
    g_i2c_ok = i2c_ok;
    failures += i2c_ok ? 0 : 1;

    if(i2c_ok)
    {
        // ⚠ Our own SH1106 driver, not libDaisy's -- see audio/oled_shim.cpp for why (libDaisy
        // sends one I2C transaction PER BYTE, ~77 ms a frame, which starved the whole foreground
        // loop). It borrows the already-configured bus rather than re-initialising it.
        tt_oled_init(i2c, tt::kOledI2cAddr);
        oled_ok = true;
        menu_init();
        TtPrintLine("  display initialised (batched page writes)");
        OledBoot("starting...");
    }


    TtPrintLine("");
    OledBoot("inputs");
    TtPrintLine("[3] digital inputs -- all active LOW, internal pull-ups");

    for(size_t i = 0; i < kNumInputs; i++)
        inputs[i].gpio.Init(tt::P(inputs[i].pin), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);

    // CH B: phantom-enable GPIO (D26 PH_EN) driven LOW = 48 V phantom OFF at boot. The hardware gate
    // pulldown already holds it off; this makes it explicit and gives `phantom on|off` a handle.
    g_phantom_en.Init(tt::P(tt::kPhantomEn), GPIO::Mode::OUTPUT);
    g_phantom_en.Write(false);
    g_phantom_ready = true;
    TtPrintLine("  phantom 48V enable (D26) driven LOW -- OFF until a CH B voice/ref preset with phantom: on");

    g_enc.Init(tt::P(tt::kEncA), tt::P(tt::kEncB), tt::P(tt::kEncSw));

    // ⚠ A and B are read by EncoderPoll(), not by libDaisy's broken decode. g_enc keeps the click.
    // Two GPIO objects on one pin is harmless -- both configure it identically and only read it.
    g_enc_a.Init(tt::P(tt::kEncA), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
    g_enc_b.Init(tt::P(tt::kEncB), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
    System::Delay(2);   // let the pull-ups settle before sampling the rest state
    g_q_rest = (uint8_t)((g_enc_a.Read() ? 2 : 0) | (g_enc_b.Read() ? 1 : 0));
    g_q_prev = g_q_rest;
    TtPrintLine("  encoder rest state A/B = %d%d", (g_q_rest >> 1) & 1, g_q_rest & 1);

    // ⚠ 10 kHz sampler. Prescaler is 0 out of Init(), so GetFreq() reports the raw 2x-PClk1 tick
    // rate; dividing that down to 1 MHz and reloading every 100 ticks lands on 10 kHz whatever the
    // core clock is, rather than hard-coding a number that a boost-clock change would silently
    // falsify.
    TimerHandle::Config tcfg;
    tcfg.periph     = TimerHandle::Config::Peripheral::TIM_4;
    tcfg.dir        = TimerHandle::Config::CounterDir::UP;
    tcfg.period     = 0xffff;
    tcfg.enable_irq = true;
    if(g_enc_tim.Init(tcfg) == TimerHandle::Result::OK)
    {
        const uint32_t base = g_enc_tim.GetFreq();          // ticks/s with PSC = 0
        g_enc_tim.SetPrescaler((base / 1000000u) - 1u);     // -> 1 MHz
        g_enc_tim.SetPeriod(99);                            // -> 10 kHz
        g_enc_tim.SetCallback(EncTick, nullptr);
        g_enc_tim.Start();
        TtPrintLine("  encoder sampler: TIM4 @ 10 kHz (base %lu Hz)", (unsigned long)base);
    }
    else
    {
        TtPrintLine("  ⚠ encoder sampler FAILED to init -- detents will be missed");
    }
    tuner_init(48000.f);

    // ⚠ Init ALL pins, then settle, THEN read. Reading straight after Init() returns the pin's
    // pre-pull-up state and every input reports a false LOW -- observed on the first hardware run
    // 2026-09-05, where all five read LOW here and then immediately reported "released" in the
    // monitor loop below. The pins were not even wired yet, so a short was impossible: the
    // diagnostic was lying about the board, which is precisely what it exists to prevent.
    System::Delay(10);

    for(size_t i = 0; i < kNumInputs; i++)
    {
        inputs[i].last = inputs[i].gpio.Read();
        TtPrintLine("  D%-2d %-14s idle=%s",
                     inputs[i].pin,
                     inputs[i].name,
                     inputs[i].last ? "HIGH (ok)" : "LOW  <- shorted to ground, or held down");
    }
    TtPrintLine("  (HIGH is also what an UNCONNECTED pin reads. Until the encoder and");
    TtPrintLine("   footswitches are wired this proves the pull-ups, not the wiring.)");

    TtPrintLine("");
    OledBoot("microSD");
#ifdef TT_SD_SDMMC
    TtPrintLine("[4] microSD -- native SDMMC1 (EXPERIMENTAL build), SD-mode identify");
#else
    TtPrintLine("[4] microSD -- bit-banged SPI, CMD0");
#endif
    bool sd_ok = TestSd();
    TtPrintLine("  %s", sd_ok ? "PASS" : "FAIL (expected until the card + module are in)");
    g_sd_ok = sd_ok;
    failures += sd_ok ? 0 : 1;

    TtPrintLine("");
    OledBoot("audio");
    TtPrintLine("[5] audio passthrough");
    // ⚠ Do NOT call SetAudioSampleRate here. 48 kHz is already libDaisy's default, the working
    // passthrough never called it, and the seed3-updates branch modifies sai.h -- so it is a new
    // variable touching the SAI for no benefit. Removed 2026-09-05 while chasing silent output.
    hw.SetAudioBlockSize(kBlock);

    // ⚠ Unity output level and global bypass ON: complete passthrough at boot, by design.
    dsp_chain_init(48000.f);
    for(int ch = 0; ch < TT_N_CH; ch++)
        biquad_highpass(&g_irc[ch].dry_hp, 48000.f, 2500.f, 0.707f);   // dry-blend high-pass (ChanIr::dry)
    g_dsp_bypass = true;

    // ── SOF-lock Phase 1: trim the audio clock to TRUE 48 kHz ─────────────────────────────────────
    // libDaisy clocks SAI1 from PLL3P with N=295 → 49.1667 MHz, but the SAI's fixed "48 kHz" divider
    // assumes 49.152 MHz, so the pedal actually samples at ~48014.4 Hz — **+299 ppm fast**. That fixed
    // offset is a big part of the residual USB drift (the pedal padding with occasional 49-sample
    // frames → the last pops). Re-point PLL3 to N=294 + FRACN=7471 → 49.1520 MHz (<0.1 ppm), which
    // pulls the real sample rate down to 48000.0 Hz. Done ONCE here, before StartAudio, so the SAI
    // comes up on the corrected clock. PLL3 also feeds I2C4 / ADC / SAI2-3 — all ppm-insensitive — and
    // USB runs off HSI48, so this does NOT move the USB clock (verified in libDaisy system.cpp).
    {
        RCC_PeriphCLKInitTypeDef p = {0};
        p.PeriphClockSelection = RCC_PERIPHCLK_SAI1;
        p.PLL3.PLL3M = 6;  p.PLL3.PLL3N = 294;  p.PLL3.PLL3P = 16;
        p.PLL3.PLL3Q = 4;  p.PLL3.PLL3R = 32;   p.PLL3.PLL3FRACN = 7471;
        p.PLL3.PLL3RGE    = RCC_PLL3VCIRANGE_1;
        p.PLL3.PLL3VCOSEL = RCC_PLL3VCOWIDE;
        p.Sai1ClockSelection = RCC_SAI1CLKSOURCE_PLL3;
        if(HAL_RCCEx_PeriphCLKConfig(&p) == HAL_OK)
            TtPrintLine("  SOF-prep: SAI1 clock -> %lu Hz (target 49152000; was ~49166667)",
                         (unsigned long)HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_SAI1));
        else
            TtPrintLine("  SOF-prep: PLL3 reconfig FAILED — audio clock unchanged (~+299 ppm)");
    }

    hw.StartAudio(AudioCb);

    // ⚠ USB-audio servicing vs DSP load. libDaisy sets BOTH the SAI DMA stream IRQs and OTG_FS to NVIC
    // preempt-priority 0, so they cannot preempt each other. The audio callback — and the IR convolution
    // with it — runs inside the SAI RX DMA ISR (DMA1_Stream0, ~0.58 ms at peak); while it runs, the
    // equal-priority OTG ISR cannot service an iso-IN token, so with the chain engaged the pedal misses
    // ~1.8% of USB frames (studio USB panel: pedal tx ~980 < host poll ~998) and must send ~49 samples/
    // frame to keep 48 kHz up — the sustained packet-size variation macOS crackles on. Drop the two SAI
    // DMA streams one level BELOW OTG so OTG preempts the DSP and always transmits on time. The OTG ISR
    // is ~10 µs, far inside the 1.33 ms audio budget, so audio is unaffected. (Block A = RX = Stream0
    // carries the callback; Block B = TX = Stream1.) Remove these two lines to revert.
    HAL_NVIC_SetPriority(DMA1_Stream0_IRQn, 1, 0);
    HAL_NVIC_SetPriority(DMA1_Stream1_IRQn, 1, 0);

    // Report what the hardware ACTUALLY runs at, rather than what we asked for. If these disagree
    // with 48000 / kBlock, that is the bug rather than anything in the chain.
    TtPrintLine("  actual: %d Hz, block %u, IN 1 -> OUT 1+2",
                 (int)hw.AudioSampleRate(), (unsigned)hw.AudioBlockSize());
    TtPrintLine("  DSP chain loaded, GLOBAL BYPASS ON -- pure passthrough");
    TtPrintLine("  IR: none (loads from SD when a preset asks)");
    TtPrintLine("  ⚠ 0 dBFS is the CODEC ceiling (1.8 V pk), not the buffer's limit");

    TtPrintLine("");
    OledBoot("presets + IR");
    TtPrintLine("[6] SD card: presets and IR");
    if(FATFS_LinkDriver(&tt_sd_driver, g_sd_path) != 0)
    {
        TtPrintLine("  FATFS_LinkDriver failed");
        snprintf(g_sd_status, sizeof(g_sd_status), "LinkDriver failed");
    }
    else if(f_mount(&g_fs, g_sd_path, 1) != FR_OK)
    {
        TtPrintLine("  no filesystem (card absent or not FAT?) -- passthrough only");
        snprintf(g_sd_status, sizeof(g_sd_status), "f_mount FAILED (not FAT / read error)");
    }
    else
    {
        g_sd_mounted = true;
        TtPrintLine("  mounted at \"%s\"", g_sd_path);

        if(tt_store_load())
        {
            const Preset* pr = tt_store_presets(&g_preset_count);
            TtPrintLine("  %d preset(s) from the card", g_preset_count);

            // Power-on headphone volume from config.txt `hp.vol` (BOOT only -- a card reload after a
            // Sync keeps whatever the knob is at). The post-boot HP rechecks verify against g_hp_vol.
            if(tt_store_hp_vol() >= 0)
            {
                app_hp_vol_set(tt_store_hp_vol());
                TtPrintLine("  HP volume %d/63 (config.txt hp.vol)", g_hp_vol);
            }

            // ⚠ INSTALL them into the chain. Reading presets is not the same as installing them:
            // dsp_chain_find_preset() searches the chain's OWN table, so without this it is still
            // looking at the built-ins and returns -1 for every name on the card.
            if(pr && g_preset_count > 0)
                dsp_chain_install_presets(pr, g_preset_count);

                    // ⚠ Loading presets sets stage enables, but global bypass still overrides them -- boot stays
            // passthrough by design. The footswitch is what engages it.
            LoadBootPresets();
        }
        else
        {
            TtPrintLine("  no presets file -- built-in defaults");
            snprintf(g_sd_status, sizeof(g_sd_status), "mounted, NO /tonetrix/presets.txt");
        }

        OledBoot("backing tracks");
        backing_scan();
        TtPrintLine("  %d backing track(s)", backing_count());
        IrScan();
        TtPrintLine("  %d IR file(s) in /tonetrix/ir", g_ir_file_count);
        TtPrintLine("  %d song(s) -- hold the tuner switch for song select", tt_store_song_count());
    }
    // Back from a studio Sync? Restore the preset + bypass the player had before it (see ResumeSave).
    {
        char rname[TT_N_CH][40];
        bool rbyp = true;
        if(ResumeTake(rname, &rbyp))
        {
            bool restored_a = false;
            for(int ch = 0; ch < TT_N_CH; ch++)
            {
                const int ri = (rname[ch][0] && g_preset_count > 0) ? dsp_chain_find_preset(rname[ch]) : -1;
                if(ri >= 0 && dsp_chain_preset_fits(ch, ri))
                {
                    if(ri != g_preset_idx[ch])
                        SelectPreset(ch, ri);    // audio-safe: audio is already running here
                    if(ch == CH_A) restored_a = true;
                    TtPrintLine("  back from Sync: CH %c restored \"%s\"", ch == CH_B ? 'B' : 'A', rname[ch]);
                }
                else if(rname[ch][0])
                    TtPrintLine("  back from Sync: CH %c preset \"%s\" is gone -- staying on the boot preset",
                                 ch == CH_B ? 'B' : 'A', rname[ch]);
            }
            g_dsp_bypass = restored_a ? rbyp : true;   // CH A gone -> BYPASSED, as before
            g_oled_dirty = true;
            TtPrintLine("  back from Sync: bypass %s", g_dsp_bypass ? "ON" : "off");
        }
        else
            TtPrintLine("  ⚠ chain stays BYPASSED at boot. Bypass footswitch toggles it.");
    }

    TtPrintLine("");
    TtPrintLine("---------------------------------------------");
    if(failures == 0)
        TtPrintLine(" ALL AUTOMATED CHECKS PASSED");
    else
        TtPrintLine(" %d CHECK(S) FAILED -- see above", failures);
    TtPrintLine("---------------------------------------------");
    TtPrintLine("");
    TtPrintLine("Live input monitor. Turn the encoder, press the switches.");
    TtPrintLine("Onboard LED blinks once a second while this loop runs.");
    TtPrintLine("");

    // ⚠ The encoder is quadrature: one detent produces transitions on BOTH A and B. Seeing only
    // one of them move is the classic signature of a single bad joint, which is exactly why these
    // are reported as raw edges rather than decoded counts at this stage.
    uint32_t last_blink  = System::GetNow();
    uint32_t last_report = last_blink;
    bool     led         = false;

    // Card-detect watch: auto-load the card's content when one is (re-)inserted at runtime, so the
    // cold-boot/insert-after-boot card dance doesn't need a reboot. Seed from the boot state so a card
    // already loaded at boot does not trigger a redundant reload.
    static GPIO cd_pin;
    cd_pin.Init(tt::P(tt::kSdCd), GPIO::Mode::INPUT, GPIO::Pull::PULLUP);
    bool     cd_last = !cd_pin.Read();          // CD active-low: low = card present
    uint32_t cd_next = last_blink + 500;

    // Start the watchdog only now -- all the long boot-time card work above is done, so it can't trip
    // on a slow boot. From here a foreground hang >8 s resets the board (and the breadcrumb names it).
    WatchdogStart();
    PcSamplerStart();

    // HP amp re-check for the first seconds of play: if its rail/POR lagged the boot-time write, the
    // config is re-applied (and said so) instead of leaving the headphones silent. See HpAmpVerify.
    uint32_t hp_check_next = System::GetNow() + 500;
    uint32_t oled_retry_next = System::GetNow() + 1000;
    int      hp_checks     = 6;

    while(true)
    {
        WatchdogKick();            // foreground alive -> pet the dog
        CrashPhase(PH_IDLE);       // breadcrumb: nothing risky in progress
        g_loop_iter++;             // StallCheckTick: the foreground made a pass
        usb_audio_loop_mark();     // USB episode instrumentation: main-loop age at an episode
        CRUMB();
        uint32_t t = System::GetNow();

        CRUMB();
        // display missing (warm reset left the RES-less OLED unreachable): keep trying, see OledRetry
        if(!oled_ok && (int32_t)(t - oled_retry_next) >= 0)
        {
            oled_retry_next = t + 3000;
            if(OledRetry())
                TtPrintLine("  OLED back after %lu runtime retr%s", (unsigned long)g_oled_retries,
                            g_oled_retries == 1 ? "y" : "ies");
        }

        if(hp_checks > 0 && g_i2c_ok && (int32_t)(t - hp_check_next) >= 0)
        {
            hp_checks--;
            hp_check_next = t + 500;
            if(!HpAmpVerify())
            {
                const bool ok = HpAmpApplyVerified(3);
                TtPrintLine("  HP amp lost its config -- re-applied: %s", ok ? "verified" : "!! still not verified");
            }
        }

        CRUMB();
        // ---- FOOTSWITCHES ------------------------------------------------------------------------------
        // Edges + tap/hold/long-hold for BOTH switches first, so the two-foot chord can be judged before
        // either switch's own action runs.
        struct FswEv { bool down, press, release, tap, hold, long_hold; };
        FswEv ev[kNumInputs];
        for(size_t i = 0; i < kNumInputs; i++)
        {
            Input&     in  = inputs[i];
            const bool now = in.gpio.Read();
            const bool pressed_edge  = (now != in.last) && !now;
            const bool released_edge = (now != in.last) && now;
            if(now != in.last)
            {
                TtPrintLine("  %-14s %s", in.name, now ? "released" : "PRESSED");
                in.last = now;
            }
            if(pressed_edge)
            {
                in.down_at    = t;
                in.hold_level = 0;
            }
            const uint32_t held = (in.down_at != 0) ? (uint32_t)(t - in.down_at) : 0;
            const bool tap       = released_edge && in.hold_level == 0 && in.down_at != 0
                                   && held < kFswHoldMs;
            // Each hold level fires once, while still pressed, the moment its threshold is crossed.
            const bool hold      = !now && in.down_at != 0 && in.hold_level < 1 && held >= kFswHoldMs;
            const bool long_hold = !now && in.down_at != 0 && in.hold_level < 2 && held >= kFswLongHoldMs;
            if(long_hold)      in.hold_level = 2;
            else if(hold)      in.hold_level = 1;
            if(released_edge)
                in.down_at = 0;
            ev[i] = {!now, pressed_edge, released_edge, tap, hold, long_hold};
        }

        // ⚠ RECORD CHORD (2026-11-29): LEFT + RIGHT held TOGETHER for kRecChordMs TOGGLES an SD recording
        // take -- start when idle, stop when recording -- in any mode. It is the ONLY footswitch control for
        // recording. From the moment both are down until BOTH are released every other footswitch action
        // is suppressed (taps on release, the 0.8 s holds), so the chord never also changes song, enters
        // song mode or toggles the tuner.
        // ⚠ Only the FIRST switch's press edge has already run, and it is undone the instant the second
        // foot lands (not at the threshold), so a sound flip lasts only the gap between the feet and an
        // aborted chord leaves nothing: the LEFT press's bypass flip (normal mode), or a RIGHT looper press
        // (looping song). A right press that started/stopped a BACKING song in PLAY cannot be undone --
        // land LEFT first there.
        static bool left_flipped = false;           // this left press toggled bypass (undo pending)
        static constexpr uint32_t kRecChordMs = 800;
        static bool     chord_lock    = false;      // both have been down together; cleared when BOTH are up
        static bool     chord_done    = false;      // the toggle fired for this gesture
        static uint32_t chord_at      = 0;
        const bool      both_down     = ev[0].down && ev[1].down;
        CRUMB();
        if(both_down && !chord_lock)
        {
            chord_lock = true;
            chord_done = false;
            chord_at   = t;
            const bool right_first = inputs[1].down_at < inputs[0].down_at;
            if(!right_first && left_flipped)
            {
                g_dsp_bypass = !g_dsp_bypass;       // undo the left press: it was half of the chord
                g_oled_dirty = true;
                TtPrintLine("  >> DSP %s (undo: that press was the record chord)",
                             g_dsp_bypass ? "BYPASSED" : "ENGAGED");
            }
            else if(right_first && g_song == SongState::Play && SongIsLooping())
                looper_unpress();                   // the right press that began the chord drove the looper
            left_flipped = false;
        }
        CRUMB();
        if(chord_lock)
        {
            for(size_t i = 0; i < kNumInputs; i++)
            {
                inputs[i].hold_level = 2;           // no tap / hold / long hold for the rest of these presses
                ev[i].press = ev[i].tap = ev[i].hold = ev[i].long_hold = false;
            }
            if(both_down && !chord_done && (uint32_t)(t - chord_at) >= kRecChordMs)
            {
                chord_done = true;
                app_rec_toggle();
            }
            if(!ev[0].down && !ev[1].down)
                chord_lock = false;
        }

        for(size_t i = 0; i < kNumInputs; i++)
        {
            const bool pressed_edge = ev[i].press;
            const bool tap          = ev[i].tap;
            const bool hold         = ev[i].hold;
            const bool long_hold    = ev[i].long_hold;

            if(i == 0)                      // LEFT switch (bypass, in normal mode)
            {
                if(ev[0].release)
                    left_flipped = false;           // a completed press keeps its flip
                switch(g_song)
                {
                    case SongState::Off:
                        // ⚠ PRESS EDGE: the A/B this whole project turns on -- the same playing,
                        // with and without the DSP, switched the instant the foot lands.
                        if(pressed_edge)
                        {
                            g_dsp_bypass = !g_dsp_bypass;
                            left_flipped = true;
                            g_oled_dirty = true;
                            TtPrintLine("  >> DSP %s%s",
                                         g_dsp_bypass ? "BYPASSED" : "ENGAGED",
                                         (!g_dsp_bypass && g_irc[CH_A].active) ? " (with IR)" : "");
                        }
                        break;
                    case SongState::Select:
                        if(tap)       SongPick(g_song_idx - 1);
                        else if(hold) SongGo(SongState::Off);
                        break;
                    case SongState::Play:
                        if(long_hold)
                            SongGo(SongState::Select);
                        else if(SongIsLooping())
                        {
                            if(tap)
                                looper_stop();
                            else if(hold && (looper_state() == LOOPER_STOPPED || looper_state() == LOOPER_EMPTY))
                                looper_reset();                 // clear: only while stopped, never mid-record
                            g_oled_dirty = true;
                        }
                        break;
                }
            }
            else if(i == 1)                 // RIGHT switch (tuner, in normal mode) -- the dominant foot
            {
                switch(g_song)
                {
                    case SongState::Off:
                        if(hold)
                            SongGo(SongState::Select);
                        else if(tap)        // tuner toggles on the tap, so a hold can mean song mode
                        {
                            g_tuner_on   = !g_tuner_on;
                            g_tune.valid = g_tune_shown.valid = false;   // ⚠ stale note, see above
                            g_tune_cand  = -1;
                            g_tune_aud_at = 0;
                            g_oled_dirty = true;
                            TtPrintLine("  >> TUNER %s", g_tuner_on ? "ON" : "off");
                        }
                        break;
                    case SongState::Select:
                        if(tap)       SongPick(g_song_idx + 1);
                        else if(hold) { if(tt_store_song_count() > 0) SongGo(SongState::Play); }
                        break;
                    case SongState::Play:
                        // ⚠ PRESS EDGE, not tap: start/stop and rec/play land on the beat the way a
                        // stomp does. A hold that follows is the looper's undo, and by convention it
                        // undoes the layer this very press just closed -- press-then-hold nets out.
                        if(SongIsLooping())
                        {
                            if(pressed_edge) { looper_press(); g_oled_dirty = true; }
                            else if(hold)
                            {
                                // ⚠ The press already fired 0.8 s ago. A hold means the player wanted
                                // UNDO, not "do the press, then undo it" -- so revert the press first.
                                looper_unpress();
                                looper_undo();
                                g_oled_dirty = true;
                            }
                        }
                        else if(pressed_edge)
                            SongStartStop();
                        break;
                }
            }
        }

        // ⚠ Re-print the verdict every 5 s. StartLog(false) means the board no longer waits for a
        // terminal, so the boot report may already have scrolled past -- or never been seen at all
        // if the board was powered from the 9 V jack. This makes the state observable whenever a
        // console is attached, instead of only in the first second after reset.
        CRUMB();
        if(g_heartbeat && t - last_report >= 5000)
        {
            last_report = t;

            // ⚠ START THE FIRST REPORT ON A CLEAN LINE. The boot output is written before the USB
            // CDC device has enumerated, so the host joins mid-stream and what survives is a
            // fragment with no line ending -- "===========$$". Without this the first real report
            // is appended to that fragment ("===========$$        us: flush=...") and the one line
            // that matters is the one made hardest to read.
            static bool first_report = true;
            if(first_report)
            {
                first_report = false;
                TtPrintLine("");
            }

            // ⚠ THIS LINE IS THE REAL REPORT, not a convenience.
            //
            // StartLog(false) means the board prints its boot report immediately -- BEFORE the USB
            // CDC device has enumerated on the host -- so that output is routinely lost or garbled
            // (seen as "===========$$" 2026-09-05). Anything a person needs to read must therefore
            // appear HERE, in a line that repeats. Adding a check above without adding it here
            // makes it invisible in practice.
            TtPrintLine("[%lus] board=%s · i2c 0x%02X=%s · sd CMD0=0x%02X %s · %s",
                         (unsigned long)(t / 1000),
                         board_ok ? "Seed3 ok" : "WRONG",
                         tt::kOledI2cAddr,
                         i2c_ok ? "FOUND" : "absent",
                         g_sd_r1,
                         sd_ok ? "ok" : (g_sd_r1 == 0x00 ? "MISO-LOW!" : "no-card"),
                         g_sd_cd ? "cd=HIGH" : "cd=LOW");
            TtPrintLine("        us: flush=%lu(%dpg) render=%lu svc=%lu loop=%lu per=%lums w=%lu",
                         (unsigned long)g_t_flush, oled_last_pages(),
                         (unsigned long)g_t_render,
                         (unsigned long)g_t_service, (unsigned long)g_t_loop,
                         (unsigned long)g_t_period, (unsigned long)g_t_wraps);
            TtPrintLine("        cpu: %d%% avg  %d%% peak   (audio callback vs block period)",
                         (int)(g_cpu_avg + 0.5f), (int)(g_cpu_pk + 0.5f));
            TtPrintLine("        enc: tick=%lu trans=%lu cnt=%ld raw=%d%d rest=%d%d sub=%d det=%d seen=%c%c%c%c",
                         (unsigned long)g_enc_ticks, (unsigned long)g_enc_trans,
                         (long)g_enc_total,
                         (g_enc_raw >> 1) & 1, g_enc_raw & 1,
                         (g_q_rest >> 1) & 1, g_q_rest & 1,
                         (int)g_q_sub, (int)g_q_per_detent,
                         (g_enc_seen & 1) ? '0' : '.',      // 00
                         (g_enc_seen & 2) ? '1' : '.',      // 01
                         (g_enc_seen & 4) ? '2' : '.',      // 10
                         (g_enc_seen & 8) ? '3' : '.');     // 11
            g_enc_ticks = 0;
            g_enc_trans = 0;
            TtPrintLine("        audio: sr=%d blk=%lu cb=%lu clips=%lu dsp=%s",
                         (int)hw.AudioSampleRate(),
                         (unsigned long)g_cb_size,
                         (unsigned long)g_cb_count,
                         (unsigned long)g_clips,
                         g_dsp_bypass ? "BYPASS" : "on");

        }

        CRUMB();
        // ---- HOLD THE ENCODER SWITCH FOR 2 s TO ENTER DFU ----
        //
        // ⚠ This is not just convenience. The Daisy is UNDER-MOUNTED on the main board, so its BOOT
        // and RESET buttons face the perfboard and may be unreachable -- in which case this is the
        // only way to flash without unseating the module.
        //
        // A 2 s hold with a visible countdown, on a control nothing else uses at this stage, so it
        // cannot fire by accident. Jumps to the STM32 ROM bootloader; `make program-dfu` then works
        // with no button-press dance at all.
        // ⚠ Refill the backing ring from the foreground, never the audio callback: it reads the SD
        // card, which blocks. SERVICE_BUDGET_US caps how long it may spend per pass.
        CRUMB();
        if(g_cmdq_r != g_cmdq_w)
        {
            // drain everything queued this pass, oldest first
            while(g_cmdq_r != g_cmdq_w)
            {
                // ⚠ "@<id> <cmd>" (studio, 2026-12-15): run <cmd>, then print "@<id> done" AFTER all of its
                // output — the host's end-of-reply marker, so it sends one command at a time and knows
                // exactly which lines answered it. "@<id> ack" is the host's probe (no output of its own).
                // A line without '@' (a person typing) runs as always, no marker.
                char* line = g_cmdq[g_cmdq_r];
                if(line[0] == '@')
                {
                    char*         sp = strchr(line, ' ');
                    unsigned long id = strtoul(line + 1, nullptr, 10);
                    const char*   cmd = sp ? sp + 1 : "";
                    if(strcmp(cmd, "ack") != 0 && cmd[0])
                        HandleCommand(cmd);
                    printf("@%lu done\n", id);
                }
                else
                    HandleCommand(line);
                g_cmdq_r = (g_cmdq_r + 1) % CMDQ_N;
            }
            static uint32_t drops_seen = 0;
            if(g_cmdq_drops != drops_seen)
            {
                drops_seen = g_cmdq_drops;
                printf("!! cmd queue full: %lu line(s) dropped\n", (unsigned long)drops_seen);
            }
            // ⚠ Push the periodic summary out a full interval so it does not fire mid-command and
            // splice the 5 s heartbeat into the `dump`/tuning output you are reading (2026-09-27).
            last_report = System::GetNow();
        }

        const uint32_t loop_t0 = tt_shim_now_us();
        {
            // ⚠ PERIOD IS MEASURED IN MILLISECONDS via GetNow(), deliberately.
            //
            // System::GetUs() is GetTick()/(GetFreq()/1e6) -- a 32-bit hardware counter divided
            // down -- so it WRAPS EVERY ~21.5 SECONDS, and because it is divided it does not wrap
            // cleanly at 2^32. Ordinary unsigned delta arithmetic is therefore WRONG across a wrap,
            // which is what produced per=4273494460 (a 21.5 s backwards jump) on 2026-09-06.
            //
            // GetNow() is HAL_GetTick(): a clean millisecond counter that wraps at 49.7 days. For
            // hunting a multi-second stall, millisecond resolution is ample and correctness matters
            // more than granularity.
            static uint32_t prev_ms = 0;
            uint32_t        now_ms  = System::GetNow();
            if(prev_ms)
            {
                uint32_t d = now_ms - prev_ms;
                if(d > g_t_period)
                    g_t_period = d;
            }
            prev_ms = now_ms;
        }

        // Commit a deferred preset change once the encoder has settled.
        CRUMB();
        if(g_preset_pending >= 0 && (t - g_preset_moved_at) >= kPresetSettleMs)
        {
            int want = g_preset_pending;
            g_preset_pending = -1;
            if(want != g_preset_idx[g_preset_pending_ch])
                SelectPreset(g_preset_pending_ch, want);
            g_oled_dirty = true;
        }

        {
            uint32_t t0 = tt_shim_now_us();
            backing_service();
            recorder_service();     // drain the SD recorder ring (no-op unless a take is running)
            uint32_t d = tt_shim_now_us() - t0;
            if(d > 1000000u)        // ⚠ straddled a GetUs wrap -- discard, do not report a fiction
                g_t_wraps++;
            else if(d > g_t_service)
                g_t_service = d;
        }

        // Card-detect watch: (re-)enumerate SD content on insert, drop it on removal. Edge-triggered +
        // rate-limited. ReloadCard blocks and re-inits the convolver (a brief dropout, like a preset
        // switch) -- fine, since a card is inserted at setup, not mid-song.
        CRUMB();
        if((int32_t)(t - cd_next) >= 0)
        {
            cd_next = t + 400;
            const bool cd_now = !cd_pin.Read();
            if(cd_now && !cd_last)              // inserted
            {
                System::Delay(60);             // contact settle before talking to the card
                TtPrintLine("  SD card inserted -- loading...");
                ReloadCard();
            }
            else if(!cd_now && cd_last)        // removed
            {
                if(recorder_active())
                    TtPrintLine("!! rec: card pulled mid-take -- take %d kept up to its last 5 s sync",
                                 recorder_take());
                recorder_abort();              // no I/O: the card is gone
                sd_set_offline();
                g_sd_mounted = false;
                TtPrintLine("  SD card removed (re-insert to reload)");
            }
            cd_last = cd_now;
        }

        FsendPump();   // async file->host transfer: at most kFsendPerPass lines/pass, only while TX idle

        // Drain the tuner buffer here, where a few hundred microseconds costs nothing.
        CRUMB();
        if(g_tuner_on)
        {
            // ⚠ Stamped every iteration, not per render: the blank decision should not depend on
            // how often the panel happens to redraw.
            if(g_in_env > kTunerAudible)
                g_tune_aud_at = t;
            // Feed everything written since last time, in order and without gaps.
            int w = g_tun_w;
            while(g_tun_r != w)
            {
                int end = (g_tun_r < w) ? w : kTunRing;
                int n   = end - g_tun_r;
                if(tuner_feed(&g_tun_buf[g_tun_r], n))
                {
                    g_tune = tuner_result();
                    TunerAccept(g_tune, t);
                }
                g_tun_r = (g_tun_r + n) & (kTunRing - 1);
            }
        }
        else
        {
            g_tun_r = g_tun_w;      // stay in sync while disarmed
        }


        // ⚠ Rotation selects presets. This is what the encoder is FOR, and it frees the tuner
        // footswitch to do its actual job -- cycling presets on a footswitch was always a stopgap.
        // ⚠ BRACES MATTER HERE. A dangling `g_oled_dirty = true;` outside the else-if made the
        // display flush on EVERY loop pass, which was worse than the timer it replaced.
        CRUMB();
        if(g_enc_watch)
        {
            static uint8_t  last_raw = 0xff;
            static uint32_t last_at  = 0;
            const uint8_t   raw      = g_enc_raw;
            const uint32_t  now_ms   = System::GetNow();
            if(raw != last_raw && (uint32_t)(now_ms - last_at) >= 30)
            {
                last_raw = raw;
                last_at  = now_ms;
                TtPrintLine("  A=%d B=%d   (D15=A, D16=B; 1 = released/open)",
                             (raw >> 1) & 1, raw & 1);
            }
        }

        int32_t inc = g_enc_delta;
        g_enc_delta = 0;
        CRUMB();
        if(inc != 0 && g_enc_dbg)
            TtPrintLine("  enc %+ld  (total %ld)", (long)inc, (long)g_enc_total);

        // Switch-down time, shared by QUICK VOLUME (below) and the hold/click handling after it.
        static uint32_t sw_down_at = 0;
        const bool      sw_now     = g_enc.Pressed();
        CRUMB();
        if(sw_now && sw_down_at == 0)
            sw_down_at = t;

        // QUICK VOLUME -- see g_quick. Everywhere except the stats screen, INCLUDING the menu
        // (2026-12-06: picking a take leaves you in the menu, and HP volume must be reachable there).
        // In the menu a PLAIN turn still navigates; only press+turn (or a turn while the overlay is
        // up) goes to the volume, and that press is consumed, so it never selects the menu row.
        CRUMB();
        if(inc != 0 && !g_stats_screen && (sw_now || g_quick != QUICK_OFF))
        {
            g_menu_at = t;                      // volume activity keeps an open menu from timing out
            if(sw_now && (t - sw_down_at) < kQuickPressMs)
            {
                // shaft rocked by the push itself -- drop it (neither volume nor preset)
            }
            else
            {
                if(sw_now)
                    g_sw_turned = true;
                if(g_quick == QUICK_OFF)
                    g_quick = QUICK_HP;
                QuickAdjust((int)inc);
                g_quick_at   = t;
                g_oled_dirty = true;
            }
            inc = 0;
        }

        CRUMB();
        if(inc != 0)
        {
            // ⚠ APPLY EVERY ACCUMULATED DETENT, not just one. The callback banks each detent into
            // g_enc_delta at 750 Hz, but the foreground drains it far less often -- a flush alone is
            // 24 ms. Collapsing a batch of 3 into a single step threw two thirds of the movement
            // away, which felt like the menu ignoring the knob; forward-then-reverse was worst
            // because opposite detents cancelled inside one batch before anything was applied.
            if(g_stats_screen)
            {
                g_stats_top += (int)inc;           // OledStats() clamps; a click still leaves
            }
            else if(g_in_menu)
            {
                g_menu_at     = t;                 // activity: restart the idle timeout
                g_menu_turned = true;              // a turn means the next click is NOT a double-click
                int dir   = inc > 0 ? 1 : -1;
                int steps = inc > 0 ? inc : -inc;
                if(steps > 16)
                    steps = 16;              // a spin should not queue unbounded work
                for(int k = 0; k < steps; k++)
                    menu_event(dir, false);
            }
            else if(g_song == SongState::Play)
            {
                // ⚠ ENCODER DISABLED IN PLAY. A knob brushed mid-song changed the song or opened the
                // menu (2026-09-14). Nothing here is needed while playing; SELECT and normal mode
                // keep the knob.
            }
            else if(g_song == SongState::Select)
            {
                if(tt_store_song_count() > 0)
                    SongPick(g_song_idx + (inc > 0 ? 1 : -1));
            }
            else if(g_preset_count > 0)
            {
                // Step through the FOCUSED channel's presets only (CH A skips voice/ref). Each detent
                // moves to the next preset that channel can run, wrapping.
                int nx = (g_preset_pending >= 0 ? g_preset_pending : g_preset_idx[g_focus]);
                if(nx < 0) nx = 0;
                const int dir = inc > 0 ? 1 : -1;
                for(int k = (int)(inc > 0 ? inc : -inc); k > 0; k--)
                    for(int guard = 0; guard < g_preset_count; guard++)
                    {
                        nx = (nx + dir + g_preset_count) % g_preset_count;
                        if(dsp_chain_preset_fits(g_focus, nx)) break;
                    }
                g_preset_pending    = nx;
                g_preset_pending_ch = g_focus;
                g_preset_moved_at = t;
            }
            g_oled_dirty = true;
        }

        static int      hold_drawn  = 0;     // 0 nothing, 1 "release for STATS", 2 DFU countdown
        static int      hold_tenths = -1;
        static bool     was_held    = false;
        bool            sw_held     = sw_now;
        CRUMB();
        if(sw_held)
        {
            if(!was_held)
            {
                hold_drawn  = 0;
                hold_tenths = -1;
            }
            was_held      = true;
            uint32_t held = t - sw_down_at;
            if(g_sw_turned)
            {
                // QUICK VOLUME press+turn: not a hold. No stats prompt, no DFU countdown.
                g_quick_at = t;                 // keep the overlay up while the knob is held
            }
            else if(held >= kDfuHoldMs)
            {
                if(oled_ok)
                {
                    oled_clear();
                    OledLine(2, "  DFU - WAITING");
                    OledLine(3, "  no timeout");
                    OledLine(5, "  make program-dfu");
                    OledLine(7, "  power-cycle to exit");
                    oled_flush();
                }
                TtPrintLine("Entering DFU bootloader -- run: make program-dfu");
                recorder_stop();
                System::Delay(400);
                // ⚠ DAISY, not STM. With APP_TYPE = BOOT_SRAM the app is loaded by the Daisy
                // bootloader; jumping to the STM ROM bootloader would bypass it.
                //
                // ⚠ INFINITE_TIMEOUT, not plain DAISY. Plain DAISY leaves the bootloader's normal
                // window -- a few seconds -- and then jumps to the app, so you lose the race and
                // hold the switch again. INFINITE_TIMEOUT parks it in DFU until something flashes
                // it, which removes the race entirely: there is no window to miss and no number to
                // tune. The cost is that an accidental DFU entry sits there until a power cycle --
                // acceptable, since getting here needs a deliberate 5 s hold.
                System::ResetToBootloader(System::BootloaderMode::DAISY_INFINITE_TIMEOUT);
            }
            // ⚠ THE COUNTDOWN USED TO START AT 400 ms, which swallowed the whole stats window and
            // then told you "release to cancel" -- so a long press appeared to do nothing but
            // threaten DFU. The hold now has three labelled zones, and the panel says which one you
            // are in rather than leaving it to be guessed.
            // ⚠ These two branches used to flush EVERY pass and then System::Delay(60) -- an 84 ms
            // loop period for as long as the encoder was held. backing_service() runs once per pass
            // with a 2 ms budget (~500 samples) against 4000 consumed, so the 683 ms ring drained in
            // ~0.8 s of hold and every further 100 ms held cost ~72 underruns: a dropout in the
            // backing track each time the stats screen was opened (found 2026-09-16, `bk under`
            // 72 -> 142 across two stats holds, 0 during 60 s of untouched play). Now: draw once,
            // redraw the countdown only when the tenths digit changes, never sleep.
            else if(oled_ok && held > kStatsHoldMs && held <= kStatsMaxMs)
            {
                if(hold_drawn != 1)
                {
                    oled_clear();
                    OledLine(3, "  release for");
                    OledLine(4, "  STATS");
                    oled_flush();
                    hold_drawn = 1;
                }
                continue;
            }
            else if(oled_ok && held > kStatsMaxMs)
            {
                const int tenths = (int)((kDfuHoldMs - held) / 100);
                if(hold_drawn != 2 || tenths != hold_tenths)
                {
                    char b[24];
                    snprintf(b, sizeof(b), "  DFU in %d.%ds", tenths / 10, tenths % 10);
                    oled_clear();
                    OledLine(3, b);
                    OledLine(5, "  release to cancel");
                    oled_flush();
                    hold_drawn  = 2;
                    hold_tenths = tenths;
                }
                continue;                       // hold the countdown on screen
            }
        }
        else
        {
            // Short press (< 2 s): open the menu from home, or select within it.
            // 2-4 s opens the stats screen; 5 s enters DFU (handled in the held branch above).
            //
            // ⚠ This replaces the on-demand report, which now has nowhere to be triggered from. The
            // repeating 5 s summary line carries every check, which is why it was made comprehensive
            // -- the report was a convenience on top of it, not the only route to the information.
            const uint32_t held_ms = (sw_down_at != 0) ? (t - sw_down_at) : 0;
            if(sw_down_at != 0 && g_sw_turned)
            {
                // QUICK VOLUME press+turn released: consumed, not a click.
                g_quick_at = t;
            }
            else if(sw_down_at != 0 && held_ms < kDfuHoldMs && g_quick != QUICK_OFF
                    && !g_stats_screen && held_ms < kStatsHoldMs)
            {
                // QUICK VOLUME overlay up: a click steps HP -> BK -> CH1 -> CH2 -> HP instead of
                // opening the menu.
                g_quick      = (g_quick >= QUICK_N - 1) ? QUICK_HP : g_quick + 1;
                g_quick_at   = t;
                g_oled_dirty = true;
            }
            else if(sw_down_at != 0 && held_ms < kDfuHoldMs)
            {
                g_menu_at = t;
                if(g_stats_screen)
                {
                    g_stats_screen = false;      // any short click leaves
                    g_oled_dirty   = true;
                }
                else if(!g_in_menu && held_ms >= kStatsHoldMs && held_ms <= kStatsMaxMs)
                {
                    g_stats_screen = true;       // ⚠ long press from HOME -- see kStatsHoldMs
                    g_stats_top    = 0;
                    g_oled_dirty   = true;
                }
                else if(!g_in_menu && g_song == SongState::Play)
                {
                    // ⚠ Short click ignored in PLAY -- see the encoder-turn note. The 2 s stats
                    // hold and 5 s DFU hold above still work: those are deliberate.
                }
                else if(!g_in_menu)
                {
                    // ⚠ QUICK 48V (2026-12-09): CH B focused + its preset wants 48 V + it's off (OLED "48V? menu")
                    // -> open ON the 48V row; the next click arms it and goes home. A fast second click (< kDblClickMs)
                    // is still the focus double-click (handled below, before the menu sees it).
                    if(g_focus == CH_B && g_phantom_want && !g_phantom_on)
                        menu_open_phantom();
                    else
                        menu_open();             // short click from HOME opens the menu
                    g_oled_dirty     = true;
                    g_in_menu        = true;
                    g_menu_opened_at = t;
                    g_menu_turned    = false;
                }
                else if(!g_menu_turned && (t - g_menu_opened_at) < kDblClickMs)
                {
                    // ⚠ DOUBLE-CLICK: close the menu again and flip the channel focus. See kDblClickMs.
                    g_in_menu        = false;
                    g_focus          = (g_focus == CH_A) ? CH_B : CH_A;
                    g_preset_pending = -1;       // a half-turned preset belonged to the other channel
                    g_oled_dirty     = true;
                    TtPrintLine("  >> focus CH %c (%s)", g_focus == CH_B ? 'B' : 'A',
                                 dsp_chain_kind_name(dsp_chain_kind(g_focus)));
                }
                else
                {
                    menu_event(0, true);         // short click INSIDE the menu selects
                    g_oled_dirty = true;
                    if(menu_take_home())
                        g_in_menu = false;
                }
            }
            sw_down_at  = 0;
            was_held    = false;
            g_sw_turned = false;
        }

        // QUICK VOLUME idle timeout -> back to whatever screen was underneath.
        CRUMB();
        if(g_quick != QUICK_OFF && !sw_now && (int32_t)(t - g_quick_at) >= (int32_t)kQuickIdleMs)
        {
            g_quick      = QUICK_OFF;
            g_oled_dirty = true;
        }

        // Refresh the screen twice a second -- fast enough to feel live when pressing a switch,
        // slow enough that the I2C traffic is not sitting on top of a high-Z audio input.
        static uint32_t last_oled = 0;
        // ⚠ REDRAW ON CHANGE, not on a timer. Even with batched page writes a full frame is real
        // I2C traffic, and redrawing 10x a second regardless of whether anything moved is what made
        // the menu sluggish and starved backing_service(). The menu now repaints the instant the
        // encoder moves -- which feels FASTER than the old 100 ms timer while doing far less work.
        // The home screen still ticks slowly because its meters genuinely change on their own.
        // ⚠ Event-driven and lightly rate-limited. A FULL flush is ~24 ms of I2C (measured), which
        // is why this was 50 ms. Now that oled_flush() sends only the pages whose content changed,
        // a menu move costs ~6 ms and the floor can come down to 12 ms -- the screen keeps up with
        // the knob instead of trailing it.
        // ⚠ Idle timeout. Checked here rather than inside the render branch so it fires even when
        // nothing has been marked dirty -- an abandoned menu is precisely the case where nothing is
        // changing, so hanging the check off a redraw would mean it never ran.
        // ⚠ SIGNED comparison. g_menu_at must be stamped with `t`, the time captured at the TOP of
        // this iteration -- not with a fresh GetNow(). Stamping it fresh put it AHEAD of t (an
        // iteration can spend 6 ms in backing_service alone), so t - g_menu_at underflowed to ~4.29
        // billion and the menu bounced straight home the moment the knob was touched -- the exact
        // opposite of what activity is supposed to do. The signed cast means a future slip cannot
        // resurrect that: a negative age reads as negative, not as enormous.
        CRUMB();
        if(g_in_menu && (int32_t)(t - g_menu_at) >= (int32_t)kMenuIdleMs)
        {
            g_in_menu    = false;
            g_oled_dirty = true;
        }

        CRUMB();
        if(g_stats_screen)
        {
            if(g_oled_dirty || (t - last_oled) >= 500)
            {
                g_oled_dirty = false;
                last_oled    = t;
                OledStats();
            }
        }
        else if(g_quick != QUICK_OFF)
        {
            if(g_oled_dirty && (t - last_oled) >= 12)   // on change only, same floor as the menu
            {
                g_oled_dirty = false;
                last_oled    = t;
                OledQuick();
            }
        }
        else if(g_in_menu)
        {
            if(g_oled_dirty && (t - last_oled) >= 12)   // ⚠ was 50 -- affordable now the flush is partial
            {
                g_oled_dirty = false;
                last_oled    = t;
                uint32_t t0 = tt_shim_now_us();
                menu_render();
                uint32_t t1 = tt_shim_now_us();
                oled_flush();
                uint32_t t2 = tt_shim_now_us();
                if(t1 - t0 > 1000000u || t2 - t1 > 1000000u)
                    g_t_wraps++;    // ⚠ GetUs wrap -- see the note on g_t_period
                else
                {
                    if(t1 - t0 > g_t_render) g_t_render = t1 - t0;
                    if(t2 - t1 > g_t_flush)  g_t_flush  = t2 - t1;
                }
            }
        }
        else if(g_tuner_on)
        {
            // ⚠ Faster than the home screen's 500 ms: a needle that lags makes you chase it past
            // the note. The tuner produces a new estimate roughly every 85 ms, and the output is
            // muted in this mode, so the flush is free.
            if(t - last_oled >= 100)
            {
                g_oled_dirty = false;
                last_oled    = t;
                OledTuner();
            }
        }
        else if(g_song != SongState::Off)
        {
            const looper_state_t ls = looper_state();
            const uint32_t period = (ls == LOOPER_PLAYING || ls == LOOPER_OD_ARMED || ls == LOOPER_OVERDUB || ls == LOOPER_RECORDING || ls == LOOPER_ARMED) ? 200 : 500;
            if(g_oled_dirty || (t - last_oled) >= period)
            {
                g_oled_dirty = false;
                last_oled    = t;
                OledSong();
            }
        }
        else if(g_oled_dirty || (g_meters_on && (t - last_oled) >= kHomeRefreshMs))
        {
            g_oled_dirty = false;
            last_oled    = t;
            OledHome();
        }

        CRUMB();
        if(t - last_blink >= 1000)
        {
            last_blink = t;
            led        = !led;
            hw.SetLed(led);
        }

        // ⚠ BUSY-WAIT, DELIBERATELY -- and it makes the STM32H750 run hot. See below.
        //
        // System::Delay() is HAL_Delay(), which spins at full clock. Polling five GPIOs does not
        // need a 400 MHz Cortex-M7 flat out, and on 2026-09-05 this made the chip painful to touch
        // (bootloader, by comparison, is cool -- so it is the application, not the board).
        //
        // ⚠ __WFI() FIXES THE HEAT BUT BREAKS THE USB CONSOLE. Tried 2026-09-05: the chip dropped
        // to slightly warm, but `screen` disconnected the instant this loop was reached, every
        // time. libDaisy's USB suspend callback sets SLEEPDEEP and SLEEPONEXIT
        // (src/usbd/usbd_conf.c:314), which would turn __WFI() into STOP mode and gate the USB
        // clocks -- but clearing both bits immediately before __WFI() did NOT fix it, so that is
        // not the whole story and the real cause is still unidentified.
        //
        // Accepting the heat for now: during bring-up a diagnostic that disconnects is worse than
        // one that runs warm.
        //
        // ⚠ REVISIT once the OLED is working. The serial console is only the primary interface
        // while there is no display; report to the screen instead and __WFI() becomes viable, which
        // matters because the DSP chain will spend the thermal headroom this would have bought.
        {
            uint32_t d = tt_shim_now_us() - loop_t0;
            if(d > 1000000u)
                g_t_wraps++;
            else if(d > g_t_loop)
                g_t_loop = d;
        }
        System::Delay(1);
    }
}
