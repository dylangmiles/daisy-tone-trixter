// audio/usb_audio.cpp — start + status for the composite Audio+CDC USB device. See usb_audio.h.
//
// ⚠ Started on libDaisy's OWN hUsbDeviceFS (not a private handle), with the composite class +
// descriptor, and the CDC interface registered with libDaisy's fops — so CDC_Transmit_FS, the logger
// and UsbRx target this device and the console + command set work unchanged. We do NOT call StartLog
// (that would init plain CDC on the same handle and the same port). The FS FIFO is re-carved here for
// the composite endpoint map, which the default libDaisy allocation has no room for.
#include "usb_audio.h"
#include "tt_audio_stream.h"
#include "usbd_core.h"
#include "usbd_cdc.h"          // USBD_CDC_RegisterInterface, USBD_CDC_ItfTypeDef
#include "stm32h7xx_hal.h"
#include <stdio.h>

extern "C" USBD_DescriptorsTypeDef TT_Composite_Desc;      // usbd_desc_composite.c
extern "C" USBD_ClassTypeDef       USBD_TT_Composite;       // usbd_composite.c
extern "C" USBD_CDC_ItfTypeDef     USBD_Interface_fops_FS;   // libDaisy's CDC interface callbacks
extern "C" USBD_HandleTypeDef      hUsbDeviceFS;             // libDaisy's device handle (CDC_Transmit_FS target)
extern "C" PCD_HandleTypeDef       hpcd_USB_OTG_FS;

// ⚠ Composite FS FIFO map, in 32-bit words (total ≤ 320 = the FS core's 1.25 KB). Audio TxFIFO3 is
// sized for the 24-bit worst case; re-called in order after USBD_Init so each SetTxFiFo recomputes its
// start address from the live registers (HAL behaviour).
// ⚠ 5-CH RE-CARVE (2026-11-22): the audio packet grew 4ch→5ch 24-bit = 50×5×3 = 750 B = 188 words (0xBC),
// so Rx and CDC-data were trimmed to fit: Rx 0x50→0x38 (56: reamp-OUT 150 B + setup + control, STM
// min ≈54 — tight, but reamp-OUT only streams during a studio reamp, not plain recording), CDC-data
// Tx1 0x20→0x18 (24: 64 B CDC packets fit).
// ⚠ REAMP-OUT HEADROOM (2026-11-23): 56-word Rx starved the reamp iso-OUT after the 5ch recarve (no WET
// came back during a studio reamp, graphs flat). Give Rx +12 words = the 4 spare + 8 from the CDC-cmd
// (interrupt) EP, which only sends ~10 B SERIAL_STATE notifications so 8 words is ample. Audio IN + CDC
// data keep their full FIFOs.
//   Rx 0x44(68)  Tx0 0x20(32)  Tx1/CDC-in 0x18(24)  Tx2/CDC-cmd 0x08(8)  Tx3/audio 0xBC(188) = 320 ≤ 320
// ⚠ STEREO REAMP / 4-CH CAPTURE (2026-12-09): audio IN 4ch×24bit = 600 B = 150 words (0x96); the freed 38 words
// go to Rx for the 300 B stereo reamp-OUT packet (ST guide ≈ 13 + 76 + 7 ≈ 96 words; 106 leaves margin):
//   Rx 0x6A(106)  Tx0 0x20(32)  Tx1 0x18(24)  Tx2 0x08(8)  Tx3/audio 0x96(150) = 320 ≤ 320
// ⚠ SPLIT-STREAM (2026-12-10): the 150 audio words split into two iso-IN FIFOs, 300 B each = 75 words:
//   Rx 0x6A(106)  Tx0 0x20(32)  Tx1 0x18(24)  Tx2 0x08(8)  Tx3 0x4B(75)  Tx4 0x4B(75) = 320 ≤ 320
// ⚠ SINGLE STREAM AGAIN (2026-12-14, 2 iso-IN streams made macOS restart the device — tt_audio_stream.h):
// 5ch×16bit ≤ 500 B = 125 words; Tx4 is gone and Tx3 takes all 150:
//   Rx 0x6A(106)  Tx0 0x20(32)  Tx1 0x18(24)  Tx2 0x08(8)  Tx3 0x96(150) = 320 ≤ 320
// ⚠ 5ch × 24-BIT IN + 16-BIT REAMP (2026-12-14): audio 750 B = 188 words (0xBC); reamp-OUT 200 B -> Rx 84 w
// (ST guide ≈ 13 + 51 + 7 ≈ 71, +13 margin); EP0 Tx to its 16-word minimum (one 64 B control packet):
//   Rx 0x54(84)  Tx0 0x10(16)  Tx1 0x18(24)  Tx2 0x08(8)  Tx3 0xBC(188) = 320 ≤ 320
static void RecarveFifo(void)
{
    HAL_PCDEx_SetRxFiFo(&hpcd_USB_OTG_FS, 0x54);      // shared OUT: stereo 16-bit reamp-OUT (200 B) + EP0 + CDC data
    HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_FS, 0, 0x10);   // EP0 control (16 w = 64 B, the minimum)
    HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_FS, 1, 0x18);   // EP1 IN  = CDC data   (0x81)
    HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_FS, 2, 0x08);   // EP2 IN  = CDC cmd    (0x82), tiny notifications
    HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_FS, 3, 0xBC);   // EP3 IN  = audio (0x83), 5ch×24bit ≤ 750 B (188 w)
}

bool usb_audio_start(void)
{
    if(USBD_Init(&hUsbDeviceFS, &TT_Composite_Desc, DEVICE_FS) != USBD_OK)
        return false;
    if(USBD_RegisterClass(&hUsbDeviceFS, &USBD_TT_Composite) != USBD_OK)
        return false;
    if(USBD_CDC_RegisterInterface(&hUsbDeviceFS, &USBD_Interface_fops_FS) != USBD_OK)
        return false;
    RecarveFifo();                       // ⚠ after Init (default alloc done), before Start
    if(USBD_Start(&hUsbDeviceFS) != USBD_OK)
        return false;
    HAL_PWREx_EnableUSBVoltageDetector();
    __HAL_RCC_USB2_OTG_FS_ULPI_CLK_SLEEP_DISABLE();
    __HAL_RCC_USB1_OTG_HS_ULPI_CLK_SLEEP_DISABLE();
    // ⚠ libDaisy inits with Sof_enable = DISABLE, so the class SOF callback never fires. Enable the
    // SOF interrupt so we can count host frames (diagnostic: host frame rate vs iso-IN transmits).
    hpcd_USB_OTG_FS.Instance->GINTMSK |= USB_OTG_GINTMSK_SOFM;
    return true;
}

bool     usb_audio_configured(void) { return hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED; }
bool     usb_audio_streaming(void)  { return tt_audio_streaming() != 0; }
uint32_t usb_audio_frames(void)     { return tt_audio_frames(); }
uint32_t usb_audio_underruns(void)  { return tt_audio_underruns(); }
uint32_t usb_audio_overruns(void)   { return tt_audio_overruns(); }

void usb_audio_diag(char *out, int cap)
{
    snprintf(out, cap, "st%d strm%d fr%lu sof%lu un%lu ov%lu ii%lu rc%lu fill%lu",
             (int)hUsbDeviceFS.dev_state, (int)tt_audio_streaming(),
             (unsigned long)tt_audio_frames(), (unsigned long)tt_audio_sof_count(),
             (unsigned long)tt_audio_underruns(), (unsigned long)tt_audio_overruns(),
             (unsigned long)tt_audio_isoincomp(), (unsigned long)tt_audio_recenter(),
             (unsigned long)tt_audio_ring_fill());
}

// Machine-parseable USB-health line for the studio panel: cumulative counters (studio deltas them for
// rates) + per-interval packet histogram and fill range (reset on each read). Prefix "usbstat ".
void usb_audio_stat(char *out, int cap)
{
    uint32_t h[4], fmn, fmx;
    tt_audio_hist_take(h);
    tt_audio_fill_range_take(&fmn, &fmx);
    snprintf(out, cap,
             "usbstat fr=%lu sof=%lu ov=%lu un=%lu ii=%lu rc=%lu fill=%lu fmin=%lu fmax=%lu p47=%lu p48=%lu p49=%lu p50=%lu",
             (unsigned long)tt_audio_frames(), (unsigned long)tt_audio_sof_count(),
             (unsigned long)tt_audio_overruns(), (unsigned long)tt_audio_underruns(),
             (unsigned long)tt_audio_isoincomp(), (unsigned long)tt_audio_recenter(),
             (unsigned long)tt_audio_ring_fill(), (unsigned long)fmn, (unsigned long)fmx,
             (unsigned long)h[0], (unsigned long)h[1], (unsigned long)h[2], (unsigned long)h[3]);
}

// ---- USB episode instrumentation (2026-12-13) — see usbd_audio_in.c ---------------------------------
void usb_audio_loop_mark(void) { tt_audio_loop_mark(); }
void usb_audio_ev_clear(void)  { tt_audio_ev_clear(); }

// Verdict from the timing (thresholds: SOF nominal 1000 us, push nominal 1333 us).
static const char* EvVerdict(const tt_usb_ev_t& e)
{
    const uint32_t sof  = e.sofgap_us  > e.sofgap_lead_us  ? e.sofgap_us  : e.sofgap_lead_us;
    const uint32_t push = e.pushgap_us > e.pushgap_lead_us ? e.pushgap_us : e.pushgap_lead_us;
    const bool sof_bad  = sof > 1500U || e.fn_skips > 0;
    const bool push_bad = push > 2500U;
    if(e.cause == 2 && e.ii[0] == 0 && e.ii[1] == 0) return push_bad ? "UNDERRUN+PRODUCER-STALL" : "UNDERRUN-ONLY";
    if(!sof_bad && !push_bad) return "HOST-SKIPPED-POLLS";
    if(sof_bad && push_bad)   return "PEDAL-IRQS-MASKED";
    if(sof_bad)               return "SOF-GAP(host-or-OTG-isr)";
    return "PRODUCER-STALL";
}

// Line 0 = header; lines 1..n = the retained episodes, oldest first. Returns false past the end.
bool usb_audio_ev_line(int i, char* out, int cap)
{
    const uint32_t total = tt_audio_ev_total();
    const uint32_t slots = tt_audio_ev_slots();
    const uint32_t first = total > slots ? total - slots : 0;
    if(i == 0)
    {
        uint32_t sg, pg; uint8_t open;
        tt_audio_ev_maxima(&sg, &pg, &open);
        snprintf(out, cap, "usbev total=%lu shown=%lu open=%u now=%lu ms | worst ever: sofgap=%lu us pushgap=%lu us",
                 (unsigned long)total, (unsigned long)(total - first), (unsigned)open,
                 (unsigned long)HAL_GetTick(), (unsigned long)sg, (unsigned long)pg);
        return true;
    }
    const uint32_t seq = first + (uint32_t)(i - 1);
    tt_usb_ev_t e, prev;
    if(!tt_audio_ev_get(seq, &e)) return false;
    const uint32_t dt = (seq > first && tt_audio_ev_get(seq - 1, &prev)) ? e.t_ms - prev.t_ms : 0;
    snprintf(out, cap,
             "usbev #%lu t=%lu.%03lus dt=%lu.%03lus %s | ii=%u/%u run=%u/%u sof=%lu(lead %lu)us fn=%u/%u "
             "push=%lu(lead %lu)us loop=%lums fill=%u>%u>%u p47/49/50=%u/%u/%u un=%u@%ums(%u/%u)",
             (unsigned long)seq, (unsigned long)(e.t_ms / 1000), (unsigned long)(e.t_ms % 1000),
             (unsigned long)(dt / 1000), (unsigned long)(dt % 1000), EvVerdict(e),
             e.ii[0], e.ii[1], e.run_max[0], e.run_max[1],
             (unsigned long)e.sofgap_us, (unsigned long)e.sofgap_lead_us, e.fn_skips, e.fn_jump_max,
             (unsigned long)e.pushgap_us, (unsigned long)e.pushgap_lead_us, (unsigned long)e.loop_age_ms,
             e.fill0, e.fill_max, e.fill_min, e.p47, e.p49, e.p50,
             e.un, e.un_at_ms, e.un_pkt, e.un_have);
    return true;
}
