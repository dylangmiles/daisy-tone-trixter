// audio/usbd_audio_in.c — the USB audio-IN streaming logic (ring + push + iso-IN drain + alt).
//
// Increment 2: this is now the audio HALF of the composite Audio+CDC device. No class/descriptor here
// anymore — usbd_composite.c owns the USBD_ClassTypeDef and the config descriptor and calls the
// tt_audio_* ops below (tt_audio_stream.h). The streaming model is unchanged from Phase 1: the pedal
// is the clock master, so the iso IN endpoint (now EP 0x83) is ASYNCHRONOUS — ~48 samples/frame
// nudged ±1 to keep the ring centred, no feedback endpoint.
//
// ⚠ The ring stores 24-bit precision (int32); BuildAndSend packs ONE iso-IN stream, all 5 channels as
// TPDF-dithered 16-bit — see the single-stream note in tt_audio_stream.h (two streams made macOS restart the
// device). Channel order per frame: [A DRY, B DRY, MAIN, A WET, B WET].
#include "tt_audio_stream.h"
#include "usbd_core.h"
#include "usbd_ctlreq.h"
#include "stm32h7xx.h"      // __DMB
#include "stm32h7xx_hal.h"  // HAL_GetTick, PCD handle (episode instrumentation)
#include <math.h>
#include <string.h>

// ---- lock-free SPSC ring (producer = audio callback; consumer = OTG IN interrupt) -----------------
// int32 words, 24-bit-scaled samples. ⚠ Capacity is RING_WORDS / AUDIO_RING_CH FRAMES, so the 5ch
// recarve cut it from 8192/4 = 2048 to 8192/5 = 1638 frames — less overflow headroom, which let the ring
// drop 64-sample blocks (overrun) / hard-re-center under load, each a single-sample STEP = an audible
// click (bit 2026-11-23, caught in a studio recording). Doubled to 16384 (power-of-2 for the mask) →
// 16384/5 = 3276 frames, more headroom than 4ch ever had. 64 KB in SDRAM (64 MB free), trivial.
#define RING_WORDS         16384U
#define RING_MASK          (RING_WORDS - 1U)
static int32_t  s_ring[RING_WORDS] __attribute__((section(".sdram_bss")));
static volatile uint32_t  s_wr, s_rd;

static volatile uint8_t   s_alt        = 0;   // IF3 alt
static volatile uint8_t   s_streaming  = 0;
static volatile uint32_t  s_frames     = 0;
static volatile uint32_t  s_underruns  = 0;
static volatile uint32_t  s_overruns   = 0;
static volatile uint32_t  s_isoincomp  = 0;   // iso IN tokens the host missed (dropped frames)
static volatile uint32_t  s_sof        = 0;   // USB SOFs seen while streaming (host frame clock)
static volatile uint32_t  s_hist[4]    = {0, 0, 0, 0};  // packet-size histogram since last read: [47,48,49,50]
static volatile uint32_t  s_fmin       = 0xFFFFFFFFU;   // ring fill min since last read (frames)
static volatile uint32_t  s_fmax       = 0;             // ring fill max since last read
static volatile uint32_t  s_recenter   = 0;   // times the ring was force-drained back to target

// Fill controller: a 64-sample block lands in the ring at once while the wire drains ~48/frame, so the
// INSTANTANEOUS fill rides a ~±32-frame sawtooth at the block rate. Controlling the fine 47/49 nudge on
// that sawtooth makes it hunt every frame (seen on the studio USB panel). So the fine decision runs on an
// EMA of the fill (τ ≈ 2^FILL_AVG_K frames) that smooths the sawtooth out; the fast safety drain + the
// re-center still use the RAW fill so a real backlog is caught immediately.
#define FILL_AVG_K  5                 // EMA shift: τ ≈ 32 frames ≈ 32 ms (sawtooth period is ~1.3 frames)
static int32_t  s_favg = 0;           // EMA accumulator; filtered fill = s_favg >> FILL_AVG_K (0 = unseeded)

static uint8_t  s_tx[AUDIO_MAX_PACKET]   __attribute__((aligned(4), section(".sdram_bss")));  // the one IN packet

// ONE iso-IN stream (2026-12-14). The [2] arrays below are left from the two-stream build (2026-12-10..14);
// only index 0 (EP 0x83) is ever opened now, so the "pair" logic reduces to one packet per frame.
static volatile uint8_t  s_on[2]   = {0, 0};   // EP open (its interface at alt 1)
static volatile uint8_t  s_busy[2] = {0, 0};   // a packet is armed on that EP
static uint32_t          s_len[2]  = {0, 0};   // armed packet length (bytes), for a re-send
static uint32_t          s_dither  = 0x1234567U; // LCG state for the TPDF dither (OTG interrupt only)

static inline uint32_t lcg(void) { s_dither = s_dither * 1664525U + 1013904223U; return s_dither; }
// 24-bit -> 16-bit with TPDF dither (±1 LSB16 triangular): the quantisation error becomes a steady hiss far
// below the pedal's analog floor instead of signal-correlated grain on reverb tails / fades.
static inline int16_t to16_dither(int32_t v)
{
    const int32_t d = (int32_t)(lcg() >> 24) + (int32_t)(lcg() >> 24) - 255;   // [-255, 255] in 24-bit LSBs
    int32_t x = (v + d + 128) >> 8;
    if(x > 32767) x = 32767; else if(x < -32768) x = -32768;
    return (int16_t)x;
}

static void ev_packet(uint32_t fill, uint32_t samples, uint32_t have);   // episode instrumentation (below)
static void ev_push(void);
static void ev_open(uint8_t cause);
static void ev_sof(USBD_HandleTypeDef *pdev);
static void ev_init_clock(void);
static uint32_t s_run[2];
static uint32_t s_last_sof_cyc, s_last_push_cyc, s_last_fn;
static tt_usb_ev_t s_cur;

// ---- frame-pair assembly + transmit (OTG interrupt) -----------------------------------------------
static void BuildAndSend(USBD_HandleTypeDef *pdev)
{
    const uint32_t wr = s_wr;
    uint32_t fill = (wr - s_rd) / AUDIO_RING_CH;    // whole frames available
    if(fill < s_fmin) s_fmin = fill;                // telemetry: fill range before any re-center
    if(fill > s_fmax) s_fmax = fill;

    // ⚠ KEEP THE RING NEAR TARGET so it can't fill and overflow under DSP load — the overflow-drop
    // (tt_audio_push dropping whole 64-sample blocks) was the crackle: `ov` climbed while `fill` rode
    // near full (1947/2048) with the chain engaged. A transient (a preset load blocks ~100s of ms,
    // the IR re-inits under the callback) pumps the ring up, and a weak ±1 drain can't claw it back.
    //   1) Hard re-center: if the ring ever runs far over, drop the oldest frames back to TARGET in
    //      one step. One small discontinuity on a rare transient beats continuous overflow drops.
    //   2) Strong proportional drain: send up to +2 samples/frame when backed up so the ring returns
    //      to TARGET in ~1 s. macOS tolerates the packet-size variation (the UAC2 test proved the
    //      host SRC is not the issue), so a firm controller is fine.
    const int32_t TARGET = 256;                 // ~5.3 ms
    if(fill > (uint32_t)(4 * TARGET))           // ~21 ms backlog -> recover now
    {
        s_rd = wr - (uint32_t)TARGET * AUDIO_RING_CH;
        fill = (uint32_t)TARGET;
        s_recenter++;
        s_favg = (int32_t)TARGET << FILL_AVG_K; // re-seed the filter after a hard jump
    }
    // Update the fill EMA (seed on the first frame so it doesn't ramp from 0).
    if(s_favg == 0) s_favg = (int32_t)fill << FILL_AVG_K;
    else            s_favg += (int32_t)fill - (s_favg >> FILL_AVG_K);
    const int32_t fill_avg = s_favg >> FILL_AVG_K;

    // Two-rate controller. FAST (raw fill): a real backlog drains hard NOW — up to +2/frame — so a DSP-
    // load / IR-load pump is clawed back before it grows. FINE (filtered fill): the ±1 nudge that holds the
    // ring against the slow codec-vs-USB clock drift runs on the SMOOTHED fill, so it doesn't hunt 47/49 on
    // the per-block sawtooth.
    const int32_t err_raw = (int32_t)fill - TARGET;
    const int32_t err     = fill_avg - TARGET;
    uint32_t samples = AUDIO_NOM_SAMPLES;
    if(err_raw > 192)   samples = AUDIO_NOM_SAMPLES + 2U;   // real backlog  -> drain hard (50), fast
    else if(err > 8)    samples = AUDIO_NOM_SAMPLES + 1U;   // drifting over -> ease drain (49)
    else if(err < -8)   samples = AUDIO_NOM_SAMPLES - 1U;   // drifting under-> ease fill  (47)
    if(samples > AUDIO_MAX_SAMPLES) samples = AUDIO_MAX_SAMPLES;
    if(samples >= 47U && samples <= 50U) s_hist[samples - 47U]++;   // telemetry: packet-size histogram

    const uint32_t avail = (wr - s_rd) / AUDIO_RING_CH;
    const uint32_t have  = (samples <= avail) ? samples : avail;
    if(have < samples) s_underruns++;
    ev_packet(fill, samples, have);

    uint8_t *d = s_tx;
    uint32_t rd = s_rd;
    for(uint32_t f = 0; f < samples; f++)
    {
        int32_t v[AUDIO_RING_CH] = {0, 0, 0, 0, 0};          // pad on underrun
        if(f < have)
            for(uint32_t c = 0; c < AUDIO_RING_CH; c++) v[c] = s_ring[rd++ & RING_MASK];
        for(uint32_t c = 0; c < AUDIO_CHANNELS; c++)         // A DRY, B DRY, MAIN, A WET, B WET — 16-bit dithered
        {
            const int16_t q = to16_dither(v[c]);
            *d++ = (uint8_t)(q); *d++ = (uint8_t)((uint16_t)q >> 8);
        }
    }
    s_rd = rd;
    s_frames++;
    s_len[0] = samples * AUDIO_CHANNELS * AUDIO_SUBFRAME;
    if(s_on[0]) { s_busy[0] = 1; USBD_LL_Transmit(pdev, AUDIO_IN_EP, s_tx, s_len[0]); }
}

// Build the next pair only when every OPEN endpoint is idle (lockstep).
static void TrySend(USBD_HandleTypeDef *pdev)
{
    if(!s_streaming) return;
    if((s_on[0] && s_busy[0]) || (s_on[1] && s_busy[1])) return;
    BuildAndSend(pdev);
}

// ---- producer: audio callback, once per block -----------------------------------------------------
static inline int32_t f2i24(float x)
{
    x *= 8388607.0f;
    if(x > 8388607.0f)       x = 8388607.0f;
    else if(x < -8388608.0f) x = -8388608.0f;
    return (int32_t)lrintf(x);
}

void usb_audio_push(const float *master, const float *cha_dry, const float *cha_wet,
                    const float *chb_dry, const float *chb_wet, uint32_t n)
{
    if(!s_streaming) return;
    ev_push();
    const uint32_t wr   = s_wr;
    const uint32_t fill = wr - s_rd;
    if((RING_WORDS - fill) < (n * AUDIO_RING_CH)) { s_overruns++; return; }   // would overflow -> drop
    uint32_t w = wr;
    for(uint32_t i = 0; i < n; i++)
    {
        s_ring[w++ & RING_MASK] = f2i24(cha_dry[i]);   // USB ch1: CH A DRY
        s_ring[w++ & RING_MASK] = f2i24(chb_dry[i]);   // USB ch2: CH B DRY
        s_ring[w++ & RING_MASK] = f2i24(master[i]);    // USB ch3: MAIN
        s_ring[w++ & RING_MASK] = f2i24(cha_wet[i]);   // USB ch4: CH A WET
        s_ring[w++ & RING_MASK] = f2i24(chb_wet[i]);   // USB ch5: CH B WET   (all sent 16-bit dithered)
    }
    __DMB();
    s_wr = w;
}

// ---- ops called by the composite class ------------------------------------------------------------
void tt_audio_init(void)
{
    s_alt = 0; s_streaming = 0; s_wr = s_rd = 0; s_favg = 0;
    s_on[0] = s_on[1] = 0; s_busy[0] = s_busy[1] = 0;
    ev_init_clock();
}

static uint8_t ep_of(int k) { (void)k; return AUDIO_IN_EP; }   // one IN stream now (index 0)

static void CloseOne(USBD_HandleTypeDef *pdev, int k)
{
    if(!s_on[k]) return;
    s_on[k] = 0; s_busy[k] = 0;
    USBD_LL_FlushEP(pdev, ep_of(k));
    USBD_LL_CloseEP(pdev, ep_of(k));
    pdev->ep_in[ep_of(k) & 0x0FU].is_used = 0U;
    s_streaming = s_on[0] || s_on[1];
}

void tt_audio_deinit(USBD_HandleTypeDef *pdev)
{
    CloseOne(pdev, 0);
    CloseOne(pdev, 1);
    s_alt = 0; s_streaming = 0;
}

// Open one stream's EP. The first stream to open resets the ring; a stream joining a running one keeps it, and
// waits for the pair in flight to complete so it joins on a pair boundary (lockstep).
static void OpenOne(USBD_HandleTypeDef *pdev, int k)
{
    if(s_on[k]) return;
    USBD_LL_OpenEP(pdev, ep_of(k), USBD_EP_TYPE_ISOC, AUDIO_MAX_PACKET);
    pdev->ep_in[ep_of(k) & 0x0FU].is_used = 1U;
    s_busy[k] = 0;
    if(!s_streaming)
    {
        s_wr = s_rd = 0;
        s_favg = 0;                  // fresh fill filter each time recording (re)starts
        s_last_sof_cyc = s_last_push_cyc = 0;   // instrumentation: no bogus gap across a stream restart
        s_last_fn = 0xFFFFFFFFU;
    }
    s_on[k] = 1;
    s_streaming = 1;
    TrySend(pdev);                   // prime: the first transmit starts the DataIn cadence
}

uint8_t tt_audio_setup(USBD_HandleTypeDef *pdev, USBD_SetupReqTypedef *req)
{
    switch(req->bmRequest & USB_REQ_TYPE_MASK)
    {
        case USB_REQ_TYPE_STANDARD:
            switch(req->bRequest)
            {
                case USB_REQ_GET_INTERFACE:
                {
                    static uint8_t alt;
                    alt = s_alt;
                    USBD_CtlSendData(pdev, &alt, 1U);
                    break;
                }
                case USB_REQ_SET_INTERFACE:
                {
                    const uint8_t ifn = (uint8_t)(req->wIndex & 0xFFU);
                    const uint8_t alt = (uint8_t)(req->wValue & 0xFFU);
                    if(ifn == AUDIO_AS_INTERFACE)
                    {
                        if(alt == 1U) OpenOne(pdev, 0);
                        else          CloseOne(pdev, 0);
                        s_alt = alt;
                    }
                    break;
                }
                case USB_REQ_GET_STATUS:
                {
                    uint16_t st = 0U;
                    USBD_CtlSendData(pdev, (uint8_t *)&st, 2U);
                    break;
                }
                default:
                    USBD_CtlError(pdev, req);
                    return USBD_FAIL;
            }
            break;

        case USB_REQ_TYPE_CLASS:
        {
            // UAC2 Clock Source controls. macOS queries the sample rate + validity from the clock
            // entity (ID AUDIO_CLOCK_ID) before it will stream, and uses the reported rate to drive
            // its (smooth) async sample-rate converter — the whole reason for the UAC2 port.
            static uint8_t ctl[14];
            const uint8_t entity = (uint8_t)(req->wIndex >> 8);     // high byte of wIndex = entity ID
            const uint8_t cs     = (uint8_t)(req->wValue >> 8);     // high byte of wValue = control sel
            if((req->bmRequest & 0x80U) && entity == AUDIO_CLOCK_ID)
            {
                const uint32_t f = AUDIO_FREQ;
                if(cs == 0x01U && req->bRequest == 0x01U)            // SAM_FREQ, GET CUR -> u32 rate
                {
                    ctl[0] = (uint8_t)f; ctl[1] = (uint8_t)(f >> 8);
                    ctl[2] = (uint8_t)(f >> 16); ctl[3] = (uint8_t)(f >> 24);
                    USBD_CtlSendData(pdev, ctl, 4U);
                    return USBD_OK;
                }
                if(cs == 0x01U && req->bRequest == 0x02U)            // SAM_FREQ, GET RANGE
                {
                    ctl[0] = 0x01U; ctl[1] = 0x00U;                   // wNumSubRanges = 1
                    ctl[2] = (uint8_t)f; ctl[3] = (uint8_t)(f >> 8);  // MIN
                    ctl[4] = (uint8_t)(f >> 16); ctl[5] = (uint8_t)(f >> 24);
                    ctl[6] = ctl[2]; ctl[7] = ctl[3]; ctl[8] = ctl[4]; ctl[9] = ctl[5];  // MAX
                    ctl[10] = 0; ctl[11] = 0; ctl[12] = 0; ctl[13] = 0;                   // RES = 0
                    USBD_CtlSendData(pdev, ctl, 14U);
                    return USBD_OK;
                }
                if(cs == 0x02U && req->bRequest == 0x01U)            // CLOCK_VALID, GET CUR -> 1 = valid
                {
                    ctl[0] = 1U;
                    USBD_CtlSendData(pdev, ctl, 1U);
                    return USBD_OK;
                }
            }
            USBD_CtlError(pdev, req);
            return USBD_FAIL;
        }

        default:
            USBD_CtlError(pdev, req);
            return USBD_FAIL;
    }
    return USBD_OK;
}

void tt_audio_datain(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
    (void)epnum;
    const int k = 0;
    s_busy[k] = 0;
    s_run[k] = 0;                    // instrumentation: the miss run on this EP ended
    TrySend(pdev);
}

// The host missed this frame's packet: drop it and move on (see the end of the function).
void tt_audio_isoincomplete(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
    (void)epnum;
    const int k = 0;
    if(!s_on[k]) return;
    s_isoincomp++;
    ev_open(1);                                  // instrumentation
    s_cur.ii[k]++;
    if(++s_run[k] > s_cur.run_max[k]) s_cur.run_max[k] = s_run[k];
    s_cur.last_ms = HAL_GetTick();
    // One stream: nothing to keep aligned, so DROP the missed packet and build the next frame (the pre-split
    // behaviour that ran for weeks). Re-sending held the ring back and forced a p50 drain afterwards.
    USBD_LL_FlushEP(pdev, ep_of(k));
    s_busy[k] = 0;
    TrySend(pdev);
}

// ---- status ---------------------------------------------------------------------------------------
uint8_t  tt_audio_streaming(void)  { return s_streaming; }
uint32_t tt_audio_frames(void)     { return s_frames; }
uint32_t tt_audio_underruns(void)  { return s_underruns; }
uint32_t tt_audio_overruns(void)   { return s_overruns; }
uint32_t tt_audio_isoincomp(void)  { return s_isoincomp; }
uint32_t tt_audio_recenter(void)   { return s_recenter; }
uint32_t tt_audio_sof_count(void)  { return s_sof; }
void     tt_audio_sof(USBD_HandleTypeDef *pdev) { if(s_streaming) { s_sof++; ev_sof(pdev); } }   // composite SOF cb

// Snapshot + reset the per-interval telemetry (packet histogram, fill range). For the USB-health panel.
void tt_audio_hist_take(uint32_t out[4])
{
    out[0] = s_hist[0]; out[1] = s_hist[1]; out[2] = s_hist[2]; out[3] = s_hist[3];
    s_hist[0] = s_hist[1] = s_hist[2] = s_hist[3] = 0;
}
void tt_audio_fill_range_take(uint32_t *mn, uint32_t *mx)
{
    *mn = (s_fmin == 0xFFFFFFFFU) ? 0U : s_fmin;
    *mx = s_fmax;
    s_fmin = 0xFFFFFFFFU;
    s_fmax = 0;
}
uint32_t tt_audio_ring_fill(void)  { return (s_wr - s_rd) / AUDIO_RING_CH; }

// ======================================================================================================
// ---- USB EPISODE INSTRUMENTATION (2026-12-13) -------------------------------------------------------
// Studio live-monitor stutter: every 1–6 min the host misses 15–27 iso-IN packets in a burst, the ring
// backs up 700–1000 frames, drains with p50/p49, then hits fmin=0 (+1 underrun). Episode gaps are integer
// multiples of ~65.5 s. This records each episode so the CAUSE can be split:
//   * SOF gaps stay ~1000 us + push gaps ~1333 us while packets are missed  -> the HOST skipped polls.
//   * long SOF gap (frame number jumps) AND long push gap                    -> pedal IRQs globally masked.
//   * long SOF gap, normal push gap                                         -> host stopped SOFs / OTG ISR stuck.
//   * long push gap only                                                    -> audio callback (producer) stalled.
// Timing uses the DWT cycle counter (µs) + HAL_GetTick (ms, for the period analysis). `usbev` prints.
// Episode opens on the first iso-incomplete OR underrun and closes EV_CLOSE_MS after the last one.
#define EV_N         16U
#define EV_CLOSE_MS  1500U
#define EV_BUCKET_MS 100U
static tt_usb_ev_t        s_ev[EV_N];
static volatile uint32_t  s_ev_total  = 0;        // episodes closed since boot / clear
static tt_usb_ev_t        s_cur;                  // the open episode (valid when s_cur.open)
static volatile uint32_t  s_loop_ms   = 0;        // main loop's last pass (HAL tick)
static uint32_t           s_cyc_per_us = 400;
static uint32_t           s_last_sof_cyc = 0, s_last_push_cyc = 0, s_last_fn = 0xFFFFFFFFU;
static uint32_t           s_run[2]    = {0, 0};   // current consecutive-miss run per EP
// "Recent" maxima over two rolling 100 ms buckets, so the gap that LED INTO an episode is captured too.
static uint32_t           s_sofgap_b[2] = {0, 0}, s_pushgap_b[2] = {0, 0}, s_bucket_ms = 0;
static uint32_t           s_sofgap_all = 0, s_pushgap_all = 0;   // since boot / clear (any time)

static inline uint32_t cyc_now(void) { return DWT->CYCCNT; }

static void ev_init_clock(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->LAR = 0xC5ACCE55U;                       // unlock (M7); harmless if not required
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    s_cyc_per_us = SystemCoreClock / 1000000U;
    if(s_cyc_per_us == 0) s_cyc_per_us = 1;
}

static void ev_bucket_roll(uint32_t now_ms)
{
    if((uint32_t)(now_ms - s_bucket_ms) >= EV_BUCKET_MS)
    {
        s_bucket_ms = now_ms;
        s_sofgap_b[1] = s_sofgap_b[0];  s_sofgap_b[0] = 0;
        s_pushgap_b[1] = s_pushgap_b[0]; s_pushgap_b[0] = 0;
    }
}

static void ev_open(uint8_t cause)
{
    if(s_cur.open) return;
    const uint32_t now = HAL_GetTick();
    memset(&s_cur, 0, sizeof(s_cur));
    s_cur.open        = 1;
    s_cur.cause       = cause;
    s_cur.t_ms        = now;
    s_cur.last_ms     = now;
    s_cur.loop_age_ms = now - s_loop_ms;
    s_cur.fill0       = (s_wr - s_rd) / AUDIO_RING_CH;
    s_cur.fill_max    = s_cur.fill0;
    s_cur.fill_min    = s_cur.fill0;
    // lead-in: worst gaps in the last 100–200 ms
    s_cur.sofgap_lead_us  = s_sofgap_b[0] > s_sofgap_b[1] ? s_sofgap_b[0] : s_sofgap_b[1];
    s_cur.pushgap_lead_us = s_pushgap_b[0] > s_pushgap_b[1] ? s_pushgap_b[0] : s_pushgap_b[1];
}

static void ev_close(void)
{
    s_ev[s_ev_total % EV_N] = s_cur;
    s_ev[s_ev_total % EV_N].open = 0;
    s_ev_total++;
    s_cur.open = 0;
}

static void ev_sof(USBD_HandleTypeDef *pdev)
{
    const uint32_t c = cyc_now();
    const uint32_t now = HAL_GetTick();
    PCD_HandleTypeDef *hpcd = (PCD_HandleTypeDef *)pdev->pData;
    const uint32_t fn = hpcd ? ((USB_OTG_DeviceTypeDef *)((uint32_t)hpcd->Instance + USB_OTG_DEVICE_BASE))->DSTS >> 8 & 0x3FFFU : 0;
    // ⚠ The class SOF callback fires TWICE per 1 ms frame here (sof ≈ 2×fr in usbstat, long-standing). The
    // duplicate has the same frame number: ignore it, so gaps are frame-to-frame and only a real forward
    // jump (d > 1) counts as a frame skip.
    if(s_last_fn != 0xFFFFFFFFU && fn == s_last_fn) return;
    const uint32_t gap = (c - s_last_sof_cyc) / s_cyc_per_us;
    if(s_last_sof_cyc != 0)
    {
        ev_bucket_roll(now);
        if(gap > s_sofgap_b[0]) s_sofgap_b[0] = gap;
        if(gap > s_sofgap_all)  s_sofgap_all = gap;
        if(s_cur.open)
        {
            if(gap > s_cur.sofgap_us) s_cur.sofgap_us = gap;
            if(s_last_fn != 0xFFFFFFFFU)
            {
                const uint32_t d = (fn - s_last_fn) & 0x3FFFU;
                if(d > 1U) { s_cur.fn_skips++; if(d > s_cur.fn_jump_max) s_cur.fn_jump_max = d; }
            }
        }
    }
    s_last_sof_cyc = c;
    s_last_fn = fn;
    if(s_cur.open && (uint32_t)(now - s_cur.last_ms) > EV_CLOSE_MS) ev_close();
}

static void ev_push(void)
{
    const uint32_t c = cyc_now();
    if(s_last_push_cyc != 0)
    {
        const uint32_t gap = (c - s_last_push_cyc) / s_cyc_per_us;
        if(gap > s_pushgap_b[0]) s_pushgap_b[0] = gap;
        if(gap > s_pushgap_all)  s_pushgap_all = gap;
        if(s_cur.open && gap > s_cur.pushgap_us) s_cur.pushgap_us = gap;
    }
    s_last_push_cyc = c;
}

// From BuildAndSend: fill + packet size + underrun for the open episode.
static void ev_packet(uint32_t fill, uint32_t samples, uint32_t have)
{
    if(have < samples) ev_open(2);
    if(!s_cur.open) return;
    if(fill > s_cur.fill_max) s_cur.fill_max = fill;
    if(fill < s_cur.fill_min) s_cur.fill_min = fill;
    if(samples == 49U) s_cur.p49++;
    else if(samples >= 50U) s_cur.p50++;
    else if(samples == 47U) s_cur.p47++;
    if(have < samples)
    {
        if(s_cur.un == 0) { s_cur.un_at_ms = HAL_GetTick() - s_cur.t_ms; s_cur.un_pkt = samples; s_cur.un_have = have; }
        s_cur.un++;
        s_cur.last_ms = HAL_GetTick();
    }
}

void     tt_audio_loop_mark(void) { s_loop_ms = HAL_GetTick(); }
uint32_t tt_audio_ev_total(void)  { return s_ev_total; }
uint32_t tt_audio_ev_slots(void)  { return EV_N; }
int      tt_audio_ev_get(uint32_t seq, tt_usb_ev_t *out)
{
    if(seq >= s_ev_total || s_ev_total - seq > EV_N) return 0;
    *out = s_ev[seq % EV_N];
    return 1;
}
void tt_audio_ev_maxima(uint32_t *sofgap_us, uint32_t *pushgap_us, uint8_t *open)
{
    *sofgap_us = s_sofgap_all; *pushgap_us = s_pushgap_all; *open = s_cur.open;
}
void tt_audio_ev_clear(void)
{
    s_ev_total = 0; s_sofgap_all = 0; s_pushgap_all = 0;
}

// ======================================================================================================
// ---- REAMP OUT: host -> pedal iso-OUT stream (spike, 2026-11-12) --------------------------------------
// Mirrors the IN path the other way: a lock-free SPSC ring, producer = the OTG OUT interrupt
// (tt_reamp_dataout, writes s_ro_wr only), consumer = the audio callback (tt_reamp_read, writes s_ro_rd
// only). ADAPTIVE sync, NO feedback EP — the consumer RE-CENTERS the ring on host-vs-SAI clock drift
// (too full -> skip to ~21 ms target in one step; too empty -> pad silence), so it holds near target
// instead of saturating and crackling. Samples arrive 24-bit LE, stored as float [-1,1); main.cpp sums
// them into the chain input as the reamp source (reampmix).
// ======================================================================================================
#define REAMP_RING   4096U
#define REAMP_RMASK  (REAMP_RING - 1U)
#define REAMP_TARGET 1024U       // ~21 ms target fill; the consumer eases back toward this as the clock drifts
#define REAMP_DEAD   256U        // deadband (~5 ms) around target before a single-sample slip corrects drift
static float             s_ro[REAMP_RING] __attribute__((section(".sdram_bss")));    // L = CH A source (frame-indexed)
static float             s_ro_b[REAMP_RING] __attribute__((section(".sdram_bss")));  // R = CH B source, same index
static volatile uint32_t s_ro_wr, s_ro_rd;
static uint8_t           s_ro_rx[REAMP_MAX_PACKET] __attribute__((aligned(4), section(".sdram_bss")));
static volatile uint8_t  s_ro_alt       = 0;
static volatile uint8_t  s_ro_streaming = 0;
static volatile uint32_t s_ro_packets   = 0;
static volatile uint8_t  s_ro_recenter  = 0;   // consumer primes the ring to target on its next read when set
// ⚠ DIAGNOSTIC COUNTERS (2026-12-09) for the open "reamp goes scratchy after ~10 min idle, only a replug clears
// it" bug: tell a STARVED ring (pads rising) from a sick ENDPOINT (incomplete rising / packets stalling / odd
// packet sizes). Cumulative since boot except the min/max ranges, which reset on each `reamp` read.
static volatile uint32_t s_ro_padblk   = 0;     // consumer blocks that ran short -> zero-padded
static volatile uint32_t s_ro_padsmp   = 0;     // samples padded with zeros
static volatile uint32_t s_ro_slips    = 0;     // drift drop-one corrections (too full)
static volatile uint32_t s_ro_dups     = 0;     // drift repeat-one corrections (too empty), 2026-12-10
static uint8_t           s_ro_refill   = 0;     // after an underrun: hold silence until the ring is half-target
static volatile uint32_t s_ro_jumps    = 0;     // catastrophic re-centers (one big step)
static volatile uint32_t s_ro_fulldrop = 0;     // producer samples dropped on a full ring
static volatile uint32_t s_ro_incomp   = 0;     // iso-OUT incomplete events (missed OUT token -> flush + re-arm)
static volatile uint32_t s_ro_pmin = 0xFFFFFFFFu, s_ro_pmax = 0;   // packet size range (samples) since last read
static volatile uint32_t s_ro_fmin = 0xFFFFFFFFu, s_ro_fmax = 0;   // ring fill range at the consumer since last read
// Gap locator (2026-12-09 "underwater" hunt): runs of EXACT digital silence, 24 samples .. 1 s, bounded by sound
// (so idle silence never counts; the clip itself has none). Counted where the USB packets ARRIVE and where the
// audio engine READS — gaps in "usb" = the host sent zeros; gaps only in "out" = made inside the pedal.
typedef struct { uint32_t run, cnt, smp; } ZeroRuns;
static ZeroRuns s_zr_usb, s_zr_out;
static inline void zr_feed(ZeroRuns *z, int is_zero)
{
    if(is_zero) { z->run++; return; }
    if(z->run >= 24u && z->run <= 48000u) { z->cnt++; z->smp += z->run; }
    z->run = 0;
}

void tt_reamp_init(void)
{
    s_ro_alt = 0; s_ro_streaming = 0; s_ro_wr = s_ro_rd = 0; s_ro_packets = 0; s_ro_recenter = 0;
}

// Ask the consumer to prime the ring to the ~21 ms target on its next read. Called when a reamp actually
// STARTS (studio `reampmix 0 1`) so playback never begins from a ring that drifted to an edge over a long
// idle — the "play a clip after leaving it on for ages → crackly + out of sync" symptom. Only sets a flag:
// the consumer owns s_ro_rd, so this stays SPSC-correct when called from the foreground command handler.
void tt_reamp_recenter(void) { s_ro_recenter = 1; }

// ---- reamp FEEDBACK (EP 0x84) — v3, 2026-12-14: the MEASURED codec rate, 16.16 ------------------------------
// v1 (12-10, dc76025) and v2 (12-14, 36ea254) sent 10.14 values SERVOED on the OUT-ring fill. Both killed the drift
// but made macOS insert silence (~55-120 gaps/s; v2: whenever input + output were open in ONE process = the studio).
// A servo value wanders (-10..-55 ppm read to read) and disagrees with the clock the async IN implies. v3 sends
// what a real interface sends: the codec's actual samples per USB frame, MEASURED — audio-callback sample count
// over its DWT cycle span, divided by SOF frames over theirs (the CPU clock cancels) — averaged over ~1 s and
// lightly smoothed. Same clock the IN stream follows, so the host sees ONE consistent rate. 4-byte 16.16 (the
// 12-10 note's other untried variable). The pedal's slip/dup deadband still mops up any residual.
#define FB_NOMINAL  (48UL << 16)
#define FB_WIN      1024U                 // SOF frames per measurement window (~1.02 s)
static uint8_t           s_fb_buf[4];
static volatile uint8_t  s_fb_busy   = 0;
static volatile uint32_t s_fb_val    = FB_NOMINAL;
static volatile uint32_t s_fb_sent   = 0;
static volatile uint32_t s_fb_incomp = 0;
static volatile uint32_t s_fb_meas   = 0;     // last smoothed measurement (0 = none yet)
static volatile uint32_t s_fb_reject = 0;     // windows rejected as implausible (> ±1 %)
static volatile uint32_t s_fb_raw    = 0;     // last raw window value, 16.16 (diag)
volatile uint32_t s_fb_reject_raw_dbg = 0;

// audio side: written by the audio callback (usb_audio_push), read by the SOF ISR through a seqlock
static volatile uint32_t s_rt_seq = 0, s_rt_smp = 0, s_rt_cyc = 0;
void tt_reamp_rate_tick(uint32_t n)   // EVERY audio callback (main.cpp), recording or not
{
    s_rt_seq++; __DMB();
    s_rt_smp += n;
    s_rt_cyc  = DWT->CYCCNT;
    __DMB(); s_rt_seq++;
}
static void rate_read(uint32_t *smp, uint32_t *cyc)
{
    uint32_t q;
    do { q = s_rt_seq; __DMB(); *smp = s_rt_smp; *cyc = s_rt_cyc; __DMB(); } while((q & 1U) || q != s_rt_seq);
}

// SOF side: every frame while the reamp streams
static uint32_t s_fs_n = 0, s_fs_cyc0 = 0, s_fs_smp0 = 0, s_fs_acyc0 = 0;
// ⚠ The composite SOF hook runs TWICE per USB frame (first build measured exactly 24.0 smp/frame), so frames are
// counted from the core's own frame number (OTG DSTS.FNSOF), and a repeat call in the same frame is ignored.
static uint32_t s_fs_lastfn = 0xFFFFFFFFU;
void tt_reamp_sof(USBD_HandleTypeDef *pdev)
{
    if(!s_ro_streaming) { s_fs_n = 0; return; }
    const uint32_t base = (uint32_t)((PCD_HandleTypeDef *)pdev->pData)->Instance;
    const uint32_t fn   = (((USB_OTG_DeviceTypeDef *)(base + USB_OTG_DEVICE_BASE))->DSTS >> 8) & 0x3FFFU;
    if(fn == s_fs_lastfn) return;
    s_fs_lastfn = fn;
    const uint32_t now = DWT->CYCCNT;
    if(s_fs_n == 0)
    {
        s_fs_cyc0 = now;
        rate_read(&s_fs_smp0, &s_fs_acyc0);
        s_fs_n = 1;
        return;
    }
    if(s_fs_n++ < FB_WIN) return;
    uint32_t smp1, acyc1;
    rate_read(&smp1, &acyc1);
    const uint64_t dfr   = FB_WIN;                    // frames between the two SOF stamps
    const uint64_t dfcyc = (uint32_t)(now - s_fs_cyc0);
    const uint64_t dsmp  = (uint32_t)(smp1 - s_fs_smp0);
    const uint64_t dacyc = (uint32_t)(acyc1 - s_fs_acyc0);
    if(dacyc && dsmp)
    {
        const uint64_t v = (dsmp * dfcyc * 65536ULL) / (dacyc * dfr);   // samples per frame, 16.16
        s_fb_raw = (uint32_t)v;
        if(v > FB_NOMINAL - FB_NOMINAL / 100U && v < FB_NOMINAL + FB_NOMINAL / 100U)
            s_fb_meas = s_fb_meas ? (uint32_t)((3ULL * s_fb_meas + v) / 4U) : (uint32_t)v;
        else
            s_fb_reject++;
    }
    s_fs_cyc0 = now; s_fs_smp0 = smp1; s_fs_acyc0 = acyc1; s_fs_n = 1;
}

static uint32_t FbValue(void) { return s_fb_meas ? s_fb_meas : FB_NOMINAL; }

static void FbSend(USBD_HandleTypeDef *pdev)
{
    if(!s_ro_streaming || s_fb_busy) return;
    const uint32_t v = FbValue();
    s_fb_val = v;
    const uint32_t w = (v + 2U) >> 2;            // 16.16 -> 10.14 for the wire
    s_fb_buf[0] = (uint8_t)(w);
    s_fb_buf[1] = (uint8_t)(w >> 8);
    s_fb_buf[2] = (uint8_t)(w >> 16);
    s_fb_busy = 1;
    s_fb_sent++;
    USBD_LL_Transmit(pdev, REAMP_FB_EP, s_fb_buf, REAMP_FB_SIZE);
}

void tt_reamp_fb_datain(USBD_HandleTypeDef *pdev)
{
    s_fb_busy = 0;
    FbSend(pdev);
}

void tt_reamp_fb_isoincomplete(USBD_HandleTypeDef *pdev)
{
    if(!s_ro_streaming) return;
    s_fb_incomp++;
    USBD_LL_FlushEP(pdev, REAMP_FB_EP);
    s_fb_busy = 0;
    FbSend(pdev);
}

void tt_reamp_fb_stats(uint32_t *fb, uint32_t *sent, uint32_t *incomp, uint32_t *fill_filt)
{
    *fb = s_fb_val; *sent = s_fb_sent; *incomp = s_fb_incomp; *fill_filt = s_fb_reject; s_fb_reject_raw_dbg = s_fb_raw;
}

void tt_reamp_deinit(USBD_HandleTypeDef *pdev)
{
    if(s_ro_streaming)
    {
        USBD_LL_CloseEP(pdev, REAMP_OUT_EP);
#if REAMP_EXPLICIT_FB
        USBD_LL_CloseEP(pdev, REAMP_FB_EP);
#endif
    }
    s_ro_alt = 0; s_ro_streaming = 0; s_fb_busy = 0;
}

static void ReampStart(USBD_HandleTypeDef *pdev)
{
    USBD_LL_OpenEP(pdev, REAMP_OUT_EP, USBD_EP_TYPE_ISOC, REAMP_MAX_PACKET);
    pdev->ep_out[REAMP_OUT_EP & 0x0FU].is_used = 1U;
    s_ro_wr = s_ro_rd = 0;
    s_ro_recenter = 0;
    s_ro_streaming = 1;
    USBD_LL_PrepareReceive(pdev, REAMP_OUT_EP, s_ro_rx, REAMP_MAX_PACKET);  // arm the first receive
    // feedback EP: opens with the data EP (same alt setting), first value sent at once
#if REAMP_EXPLICIT_FB
    USBD_LL_OpenEP(pdev, REAMP_FB_EP, USBD_EP_TYPE_ISOC, REAMP_FB_SIZE);
    pdev->ep_in[REAMP_FB_EP & 0x0FU].is_used = 1U;
    s_fb_busy = 0;
    s_fs_n = 0;                                   // restart the rate window (keep the last measurement)
    FbSend(pdev);
#endif
}

static void ReampStop(USBD_HandleTypeDef *pdev)
{
    s_ro_streaming = 0;
    USBD_LL_FlushEP(pdev, REAMP_OUT_EP);
    USBD_LL_CloseEP(pdev, REAMP_OUT_EP);
    pdev->ep_out[REAMP_OUT_EP & 0x0FU].is_used = 0U;
#if REAMP_EXPLICIT_FB
    USBD_LL_FlushEP(pdev, REAMP_FB_EP);
    USBD_LL_CloseEP(pdev, REAMP_FB_EP);
    pdev->ep_in[REAMP_FB_EP & 0x0FU].is_used = 0U;
#endif
    s_fb_busy = 0;
}

uint8_t tt_reamp_setup(USBD_HandleTypeDef *pdev, USBD_SetupReqTypedef *req)
{
    // IF4 is an AudioStreaming interface: only standard interface requests (GET/SET_INTERFACE, status).
    // The clock entity lives on the AudioControl interface, so no class requests reach here.
    if((req->bmRequest & USB_REQ_TYPE_MASK) != USB_REQ_TYPE_STANDARD)
    {
        USBD_CtlError(pdev, req);
        return USBD_FAIL;
    }
    switch(req->bRequest)
    {
        case USB_REQ_GET_INTERFACE:
        {
            uint8_t alt = s_ro_alt;
            USBD_CtlSendData(pdev, &alt, 1U);
            break;
        }
        case USB_REQ_SET_INTERFACE:
        {
            uint8_t alt = (uint8_t)(req->wValue & 0xFFU);
            if(alt != s_ro_alt)
            {
                if(alt == 1U)           ReampStart(pdev);
                else if(s_ro_streaming) ReampStop(pdev);
                s_ro_alt = alt;
            }
            break;
        }
        case USB_REQ_GET_STATUS:
        {
            uint16_t st = 0U;
            USBD_CtlSendData(pdev, (uint8_t *)&st, 2U);
            break;
        }
        default:
            USBD_CtlError(pdev, req);
            return USBD_FAIL;
    }
    return USBD_OK;
}

void tt_reamp_dataout(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
    if(!s_ro_streaming) return;
    const uint32_t bytes = USBD_LL_GetRxDataSize(pdev, epnum);
    const uint32_t n     = bytes / (REAMP_CHANNELS * REAMP_SUBFRAME);   // stereo FRAMES this packet
    uint32_t w = s_ro_wr;
    const uint8_t *p = s_ro_rx;
    for(uint32_t i = 0; i < n; i++)
    {
        int32_t v[REAMP_CHANNELS];
        for(uint32_t c = 0; c < REAMP_CHANNELS; c++)
        {
#if REAMP_SUBFRAME == 3
            int32_t x = (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24));
            x >>= 8;                        // sign-extend 24-bit into 32-bit
            p += 3;
#else
            int32_t x = (int32_t)(int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
            x <<= 8;                        // 16 -> 24-bit scale
            p += 2;
#endif
            v[c] = x;
        }
        zr_feed(&s_zr_usb, v[0] == 0);      // gap locator watches the guitar (L) channel
        // Only write if there's room — the CONSUMER owns s_ro_rd (it re-centers), so the producer never
        // writes it (SPSC). On a genuinely full ring, drop the incoming frame; the consumer's re-center
        // keeps the fill well below full, so this is just a safety and rarely fires.
        if((w - s_ro_rd) < REAMP_RING)
        {
            s_ro[w & REAMP_RMASK]   = (float)v[0] * (1.0f / 8388608.0f);
            s_ro_b[w & REAMP_RMASK] = (REAMP_CHANNELS > 1) ? (float)v[REAMP_CHANNELS - 1] * (1.0f / 8388608.0f) : 0.f;
            w++;
        }
        else
            s_ro_fulldrop++;
    }
    if(n < s_ro_pmin) s_ro_pmin = n;
    if(n > s_ro_pmax) s_ro_pmax = n;
    __DMB();
    s_ro_wr = w;
    s_ro_packets++;
    USBD_LL_PrepareReceive(pdev, REAMP_OUT_EP, s_ro_rx, REAMP_MAX_PACKET);  // re-arm for the next packet
}

void tt_reamp_isoincomplete(USBD_HandleTypeDef *pdev)
{
    if(s_ro_streaming)
    {
        s_ro_incomp++;
        USBD_LL_FlushEP(pdev, REAMP_OUT_EP);
        USBD_LL_PrepareReceive(pdev, REAMP_OUT_EP, s_ro_rx, REAMP_MAX_PACKET);
    }
}

uint32_t tt_reamp_read(float *out, float *out_b, uint32_t n)
{
    const uint32_t wr = s_ro_wr;
    uint32_t rd = s_ro_rd;
    // Prime on play-start: jump rd to a target-fill buffer of the most-recent samples, so a clip never
    // begins from a ring that drifted near-empty (continuous underrun) or near-full during a long idle.
    if(s_ro_recenter) { rd = (wr > REAMP_TARGET) ? (wr - REAMP_TARGET) : rd; s_ro_recenter = 0; }
    // Gentle drift correction (host clock vs the SAI): when the ring sits past the deadband around target,
    // skip exactly ONE sample this block — many sub-sample slips track the drift inaudibly, like the monitor
    // ring's ±1 nudge. The OLD code jumped the full ~21 ms to target in one step, which clicked once per
    // drift-period = the "goes crackly after a while, re-plug clears it" symptom (fill sat mid-cycle at ~1120
    // between jumps). The empty side is covered by the pad below + the prime-on-start above (re-primed each
    // play). A hard re-center only guards a catastrophic gap. Consumer owns s_ro_rd, so this stays SPSC.
    const uint32_t fill = wr - rd;
    if(fill < s_ro_fmin) s_ro_fmin = fill;
    if(fill > s_ro_fmax) s_ro_fmax = fill;
    if(fill > REAMP_RING - 2U * REAMP_TARGET) { rd = wr - REAMP_TARGET; s_ro_jumps++; } // catastrophic: one big step beats garbage
    else if(fill > REAMP_TARGET + REAMP_DEAD) { rd++; s_ro_slips++; }                  // a bit too full: drop one sample
    // ⚠ SYMMETRIC DRIFT CORRECTION (2026-12-10). Only "too full" was corrected, so after any interruption (a studio
    // reopen, a host hiccup) the ring sat near EMPTY indefinitely — refilled only by the slow clock drift — and
    // every small host wobble then underran = the "drop / deja-vu" moments (bench: fill stuck at 112..208 of 1024).
    // Now "too empty" REPEATS one sample per block (the mirror of the slip, equally inaudible): ~750 smp/s back
    // toward target. And after a real underrun, hold silence until the ring is half-target, so a dry spell is ONE
    // clean gap instead of a run of stutters at the edge.
    uint32_t dup = 0;
    if(s_ro_refill)
    {
        if(fill >= REAMP_TARGET / 2U) s_ro_refill = 0;
        else
        {
            for(uint32_t i = 0; i < n; i++) { out[i] = 0.0f; out_b[i] = 0.0f; zr_feed(&s_zr_out, 1); }
            s_ro_padblk++; s_ro_padsmp += n;
            s_ro_rd = rd;
            return 0;
        }
    }
    else if(fill + REAMP_DEAD < REAMP_TARGET && fill > 0U) { dup = 1; s_ro_dups++; }   // a bit too empty: repeat one
    const uint32_t need  = n - dup;                       // ring samples this block (one fewer when repeating)
    const uint32_t avail = wr - rd;
    const uint32_t have  = (need <= avail) ? need : avail;
    if(have < need) { s_ro_padblk++; s_ro_padsmp += need - have; s_ro_refill = 1; }
    uint32_t o = 0;
    for(uint32_t i = 0; i < have; i++)
    {
        out[o] = s_ro[rd & REAMP_RMASK]; out_b[o] = s_ro_b[rd & REAMP_RMASK]; o++;
        if(dup && i == have / 2U) { out[o] = out[o - 1]; out_b[o] = out_b[o - 1]; o++; }   // repeat mid-block
        rd++;
    }
    for(; o < n; o++) { out[o] = 0.0f; out_b[o] = 0.0f; }   // pad on underrun
    for(uint32_t i = 0;    i < n;    i++) zr_feed(&s_zr_out, out[i] == 0.0f);
    s_ro_rd = rd;
    return have;
}

uint8_t  tt_reamp_streaming(void) { return s_ro_streaming; }
uint32_t tt_reamp_packets(void)   { return s_ro_packets; }
uint32_t tt_reamp_ring_fill(void) { return s_ro_wr - s_ro_rd; }

// Diagnostic snapshot for `reamp` (see the counter block above). Ranges reset on each call.
void tt_reamp_counters(uint32_t c[15])
{
    c[10] = s_zr_usb.cnt; c[11] = s_zr_usb.smp; c[12] = s_zr_out.cnt; c[13] = s_zr_out.smp;
    c[0] = s_ro_padblk;  c[1] = s_ro_padsmp; c[2] = s_ro_slips; c[3] = s_ro_jumps;
    c[4] = s_ro_fulldrop; c[5] = s_ro_incomp;
    c[14] = s_ro_dups;
    c[6] = (s_ro_pmin == 0xFFFFFFFFu) ? 0 : s_ro_pmin; c[7] = s_ro_pmax;
    c[8] = (s_ro_fmin == 0xFFFFFFFFu) ? 0 : s_ro_fmin; c[9] = s_ro_fmax;
    s_ro_pmin = 0xFFFFFFFFu; s_ro_pmax = 0; s_ro_fmin = 0xFFFFFFFFu; s_ro_fmax = 0;
}
