// audio/usb_msc.h — USB DRIVE MODE: the SD card as a USB mass-storage device.
//
// Entered at boot only (encoder held while powering up -- main.cpp), before FatFs mounts anything,
// and left only by a power cycle. The host has raw block access and caches what it reads; the
// pedal must never mount the card while a host holds it, and never hand the card back to a host
// after mounting it. Both rules fall out of "boot in, power-cycle out" and nothing else enforces
// them.
#ifndef TT_USB_MSC_H
#define TT_USB_MSC_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool     usb_msc_start(void);        // sd_init() must already have succeeded
bool     usb_msc_configured(void);   // host has enumerated and configured us
bool     usb_msc_host_ejected(void); // host ejected the disk -> drive mode self-resets (auto-return)
// Eject diagnostics for the panel (counters live in our usbd_msc_scsi_tt.c fork): "md U|L|E" = SCSI medium
// state now, "ss<n>:<b4>" = START STOP UNIT count + last CDB byte 4 (02 = eject), "pa<n>:<b4>" = PREVENT
// ALLOW count + last byte 4 (01 lock, 00 unlock). Tells "host never sent an eject" from "eject rejected".
void     usb_msc_eject_diag(char *out, int cap);
uint32_t usb_msc_reads(void);        // blocks served, for the panel
uint32_t usb_msc_writes(void);
uint32_t usb_msc_errors(void);
// Bring-up diagnostics: "st" = USBD dev_state (1 default, 2 addressed, 3 configured, 4 suspended),
// "vb" = the OTG core's B-session-valid bit (it sees VBUS), "fn" = SOF frame number (ticks only
// while a host is talking to us), "gi" = raw GINTSTS.
void     usb_msc_diag(char *out, int cap);
void     usb_msc_diag2(char *out, int cap);

#ifdef __cplusplus
}
#endif

#endif // TT_USB_MSC_H
