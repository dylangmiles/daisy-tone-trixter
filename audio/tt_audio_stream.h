// audio/tt_audio_stream.h — geometry + ops for the USB audio-IN streaming function.
//
// Increment 2: the audio function is now one half of a COMPOSITE Audio+CDC device (usbd_composite.c).
// The streaming logic (ring, push, iso-IN drain, alt handling) lives in usbd_audio_in.c; the composite
// class calls the tt_audio_* ops below and embeds the descriptor fragment built from these defines.
#ifndef TT_AUDIO_STREAM_H
#define TT_AUDIO_STREAM_H

#include <stdint.h>
#include "usbd_def.h"   // USBD_HandleTypeDef, USBD_SetupReqTypedef

#ifdef __cplusplus
extern "C" {
#endif

// ---- geometry -------------------------------------------------------------------------------------
// ⚠ ONE iso-IN STREAM, 5 ch, 16-bit TPDF-dithered (2026-12-14, builder). Was SPLIT into two iso-IN streams
// (24-bit dries on EP 0x83 + 16-bit MAIN/wets on EP 0x84, 2026-12-10 → 5610c62) — and from that morning macOS
// usbaudiod began RESTARTING the whole device on USB frame-counter 2^16 wraps (multiples of 65.536 s): a ZLP on
// one input stream + `transaction status error 0xe00002be` on the other → requestConfigurationChange →
// coreaudiod stop/start = ~130 ms with NO input (the studio live-monitor "crackly fade-out + drop-out").
// One stream never did it, so: back to one stream, one bit depth. 16-bit everywhere — the pedal's analog floor
// (~-90 dBFS) sits above 16-bit's -96 and TPDF dither keeps tails smooth. ⚠ DO NOT re-split into 2 iso-IN
// streams on macOS. A 24-bit measuring capture is planned as its own USB MODE (5 ch 24-bit, no reamp OUT).
// Wire = ring order (the studio indexes it): [A DRY, B DRY, MAIN, A WET, B WET].
#define AUDIO_BITS          16U
#define AUDIO_SUBFRAME      (AUDIO_BITS / 8U)         // bytes/sample on the wire
#define AUDIO_RING_CH       5U                        // ring frame: [A DRY, B DRY, MAIN, A WET, B WET]
#define AUDIO_CHANNELS      AUDIO_RING_CH             // all of it on the one stream
#define AUDIO_FREQ          48000U
#define AUDIO_NOM_SAMPLES   48U                       // samples/frame nominal (async nudges ±1)
#define AUDIO_MAX_SAMPLES   50U
#define AUDIO_MAX_PACKET    (AUDIO_MAX_SAMPLES * AUDIO_CHANNELS * AUDIO_SUBFRAME)   // 50*5*2 = 500

// ⚠ Endpoint + interface numbers in the COMPOSITE layout. CDC owns 0x81/0x01/0x82 and interfaces 0/1
// (so libDaisy's CDC/logger/UsbRx keep working unchanged); audio takes EP 0x83 and interfaces 2/3.
#define AUDIO_IN_EP         0x83U
#define AUDIO_AC_INTERFACE  2U
#define AUDIO_AS_INTERFACE  3U

// ---- UAC2 entity IDs (clock-source port, 2026-11-10) ----------------------------------------------
// macOS does smooth async sample-rate conversion only when the device declares a UAC2 Clock Source
// entity it can query for the rate; UAC1 (no clock entity) made it drop a sample every ~2 s.
#define AUDIO_IT_ID         0x01U   // Input Terminal (microphone)
#define AUDIO_OT_ID         0x02U   // Output Terminal (USB streaming)
#define AUDIO_CLOCK_ID      0x03U   // Clock Source entity

// ---- REAMP OUT spike (host -> pedal iso-OUT, 2026-11-12) -------------------------------------------
// A second AudioStreaming interface (IF4) + iso-OUT endpoint carries a mono stream from the host INTO
// the pedal. Spike goal: prove the OUT endpoint enumerates + drains; the app loops it straight to the
// jack (tt_reamp_read). Later this becomes the bit-exact reamp inject at the chain input.
// ⚠ ADAPTIVE sync (no feedback endpoint) for the spike — minimal descriptor, no extra FIFO. The mono
// 24-bit OUT packet (<=150 B) fits the existing RxFIFO (0x50=320 B) so no FIFO re-carve is needed.
#define REAMP_OUT_EP          0x03U    // iso OUT (host -> device), ASYNCHRONOUS since 2026-12-14
#define REAMP_EXPLICIT_FB     0        // 0 = IMPLICIT feedback via the audio IN EP (0x83 attr 0x25); 1 = explicit EP 0x84
#define REAMP_FB_EP           0x84U    // iso IN FEEDBACK for REAMP_OUT_EP: the pedal's real rate, 10.14 samples/frame
#define REAMP_FB_SIZE         3U       // FS 3-byte 10.14. ⚠ 4-byte 16.16 tried 12-14: macOS left ~every feedback IN uncollected and stopped the OUT
#define AUDIO_AS_OUT_INTERFACE 4U      // 2nd AudioStreaming interface (the OUT stream)
#define REAMP_IT_ID           0x04U    // Input Terminal: USB streaming (OUT audio enters here)
#define REAMP_OT_ID           0x05U    // Output Terminal: to the pedal (jack / chain input)
#define REAMP_CHANNELS        2U       // STEREO reamp (2026-12-09): L = CH A source (guitar DRY), R = CH B (mic)
#define REAMP_BITS            24U      // the reamp OUT stays 24-bit (bit-exact DRY replay) — its own format
#define REAMP_SUBFRAME        (REAMP_BITS / 8U)
#define REAMP_MAX_PACKET      (AUDIO_MAX_SAMPLES * REAMP_CHANNELS * REAMP_SUBFRAME)  // 50*2*3 = 300

// ---- ops the composite class calls ----------------------------------------------------------------
void    tt_audio_init(void);                                    // reset static state (composite Init)
void    tt_audio_deinit(USBD_HandleTypeDef* pdev);              // close EP if open (composite DeInit)
uint8_t tt_audio_setup(USBD_HandleTypeDef* pdev, USBD_SetupReqTypedef* req);  // IF2/IF3 requests
void    tt_audio_datain(USBD_HandleTypeDef* pdev, uint8_t epnum);        // iso-IN complete -> next frame pair
void    tt_audio_isoincomplete(USBD_HandleTypeDef* pdev, uint8_t epnum); // missed IN token -> re-arm

// ---- producer + status (also declared in usb_audio.h for app use) ---------------------------------
uint8_t  tt_audio_streaming(void);
uint32_t tt_audio_frames(void);
uint32_t tt_audio_underruns(void);
uint32_t tt_audio_overruns(void);
uint32_t tt_audio_isoincomp(void);
uint32_t tt_audio_recenter(void);
uint32_t tt_audio_sof_count(void);
void     tt_audio_sof(USBD_HandleTypeDef* pdev);

// ---- USB episode instrumentation (2026-12-13; see usbd_audio_in.c) ----------------------------------
typedef struct {
    uint32_t t_ms;            // HAL tick at the episode's first event
    uint32_t last_ms;         // last miss/underrun (episode closes 1.5 s after it)
    uint32_t sofgap_us;       // longest SOF-to-SOF interval inside the episode
    uint32_t sofgap_lead_us;  // longest SOF interval in the 100-200 ms before it opened
    uint32_t pushgap_us;      // longest audio-callback push interval inside (nominal 1333)
    uint32_t pushgap_lead_us; // ...and in the 100-200 ms before
    uint32_t loop_age_ms;     // ms since the main loop's last pass when it opened
    uint16_t ii[2];           // iso-IN misses ([0] = EP 0x83; [1] unused since the single stream)
    uint16_t run_max[2];      // longest consecutive-miss run per EP
    uint16_t fn_skips;        // SOFs whose frame number did not advance by exactly 1
    uint16_t fn_jump_max;     // biggest frame-number jump
    uint16_t fill0, fill_max, fill_min;  // ring fill (frames) at open / peak / trough
    uint16_t p47, p49, p50;   // packet sizes sent during the episode
    uint16_t un;              // underruns (short packets) during the episode
    uint16_t un_at_ms;        // ms after open of the first underrun
    uint8_t  un_pkt, un_have; // that packet's size and the frames that were available
    uint8_t  cause;           // 1 = iso-incomplete, 2 = underrun
    uint8_t  open;
} tt_usb_ev_t;
void     tt_audio_loop_mark(void);                     // main loop: once per pass
uint32_t tt_audio_ev_total(void);
uint32_t tt_audio_ev_slots(void);
int      tt_audio_ev_get(uint32_t seq, tt_usb_ev_t* out);
void     tt_audio_ev_maxima(uint32_t* sofgap_us, uint32_t* pushgap_us, uint8_t* open);
void     tt_audio_ev_clear(void);
void     tt_audio_hist_take(uint32_t out[4]);
void     tt_audio_fill_range_take(uint32_t *mn, uint32_t *mx);
uint32_t tt_audio_ring_fill(void);

// ---- REAMP OUT ops (IF4 / EP 0x03) ----------------------------------------------------------------
void     tt_reamp_init(void);                                   // reset OUT state (composite Init)
void     tt_reamp_deinit(USBD_HandleTypeDef* pdev);             // close OUT EP (composite DeInit)
uint8_t  tt_reamp_setup(USBD_HandleTypeDef* pdev, USBD_SetupReqTypedef* req);   // IF4 requests
void     tt_reamp_dataout(USBD_HandleTypeDef* pdev, uint8_t epnum);             // iso-OUT packet in
void     tt_reamp_isoincomplete(USBD_HandleTypeDef* pdev);      // missed OUT token -> re-arm
void     tt_reamp_fb_datain(USBD_HandleTypeDef* pdev);          // feedback packet sent -> send the next
void     tt_reamp_fb_isoincomplete(USBD_HandleTypeDef* pdev);   // feedback IN missed -> flush + re-send
void     tt_reamp_fb_stats(uint32_t* fb, uint32_t* sent, uint32_t* incomp, uint32_t* rejected);  // diag
void     tt_reamp_sof(USBD_HandleTypeDef* pdev);                                    // per-SOF codec-rate measurement window
uint32_t tt_reamp_read(float* out_a, float* out_b, uint32_t n);  // app: drain n frames (L -> CH A, R -> CH B)
uint8_t  tt_reamp_streaming(void);
uint32_t tt_reamp_packets(void);                                // telemetry: OUT packets received
uint32_t tt_reamp_ring_fill(void);                              // OUT ring fill (samples)
void     tt_reamp_recenter(void);                               // prime ring to target on play-start
void     tt_reamp_counters(uint32_t c[15]);       // diag: padblk padsmp slips jumps fulldrop incomp pmin pmax fmin fmax gaps.. dups (ranges reset)

#ifdef __cplusplus
}
#endif

#endif // TT_AUDIO_STREAM_H
