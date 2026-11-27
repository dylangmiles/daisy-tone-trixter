// audio/usb_msc.cpp — see usb_msc.h.
//
// Mirrors what libDaisy's UsbHandle::Init does for CDC (src/hid/usb.cpp), with the MSC class and
// our own descriptors in place of CDC's. libDaisy's usbd_conf.c supplies the low-level glue
// (USBD_LL_*, the PCD handle, the OTG_FS interrupt) keyed on the device id, so a second
// USBD_HandleTypeDef on DEVICE_FS is all that is needed -- provided the CDC logger was never
// started on the same port. main.cpp checks the boot gesture BEFORE StartLog for that reason.
#include "usb_msc.h"
#include "usbd_core.h"
#include "usbd_msc.h"
#include "usbd_msc_bot.h"   // USBD_MSC_BOT_HandleTypeDef (scsi_medium_state)
#include "usbd_msc_scsi.h"  // SCSI_MEDIUM_EJECTED
#include "stm32h7xx_hal.h"
#include <stdio.h>

extern "C" USBD_DescriptorsTypeDef TT_MSC_Desc;
extern "C" USBD_StorageTypeDef     USBD_TT_Storage;
extern "C" volatile uint32_t       g_msc_reads, g_msc_writes, g_msc_errors;

static USBD_HandleTypeDef hUsbMsc;

bool usb_msc_start(void)
{
    if(USBD_Init(&hUsbMsc, &TT_MSC_Desc, DEVICE_FS) != USBD_OK)
        return false;
    if(USBD_RegisterClass(&hUsbMsc, &USBD_MSC) != USBD_OK)
        return false;
    if(USBD_MSC_RegisterStorage(&hUsbMsc, &USBD_TT_Storage) != USBD_OK)
        return false;
    if(USBD_Start(&hUsbMsc) != USBD_OK)
        return false;
    // ⚠ THE H7's USB TRANSCEIVER NEEDS ITS SUPPLY DETECTOR ENABLED, or the PHY never pulls D+ up
    // and the host sees an empty port. libDaisy does this at the end of UsbHandle::Init; it is the
    // one line in that path that is not the USB device library, and it was the whole fault on
    // 2026-09-13: "host: waiting" with nothing on the Mac's USB tree.
    HAL_PWREx_EnableUSBVoltageDetector();
    // ⚠ THE CPU SLEEPS IN DRIVE MODE (__WFI in the panel loop) AND THE OTG CORE MUST SURVIVE THAT.
    // On the H7 the OTG_FS core's ULPI clock has to be disabled for Sleep mode when the embedded PHY
    // is in use -- CubeMX emits this line in MspInit, libDaisy does not (it never sleeps). Without
    // it every WFI stalls the core: the host sees an idle bus (fn0) or a device that stops
    // answering mid-enumeration (fn stuck, st1). Found 2026-09-13 after the one attempt that
    // enumerated turned out to be the one where the host arrived during the init delays, before
    // the loop first slept.
    __HAL_RCC_USB2_OTG_FS_ULPI_CLK_SLEEP_DISABLE();
    __HAL_RCC_USB1_OTG_HS_ULPI_CLK_SLEEP_DISABLE();
    return true;
}

bool     usb_msc_configured(void) { return hUsbMsc.dev_state == USBD_STATE_CONFIGURED; }

// True once the host has EJECTED the disk (diskutil eject / "Eject" in Finder). SCSI_StartStopUnit()
// records it as SCSI_MEDIUM_EJECTED in the BOT handle; we just read it so drive mode can self-reset back
// to normal -- the auto-return, no power cycle. The reset is a fresh boot, so the "FatFs vs disk in one
// power cycle" rule is still honoured.
bool     usb_msc_host_ejected(void)
{
    USBD_MSC_BOT_HandleTypeDef *hmsc
        = (USBD_MSC_BOT_HandleTypeDef *)hUsbMsc.pClassDataCmsit[hUsbMsc.classId];
    return hmsc != NULL && hmsc->scsi_medium_state == SCSI_MEDIUM_EJECTED;
}

extern "C" volatile uint32_t tt_msc_ss_count, tt_msc_prevent_count;
extern "C" volatile uint8_t  tt_msc_ss_last, tt_msc_ss_state_before, tt_msc_prevent_last;
void usb_msc_eject_diag(char *out, int cap)
{
    USBD_MSC_BOT_HandleTypeDef *hmsc
        = (USBD_MSC_BOT_HandleTypeDef *)hUsbMsc.pClassDataCmsit[hUsbMsc.classId];
    const int  st = hmsc ? (int)hmsc->scsi_medium_state : -1;
    const char md = st == SCSI_MEDIUM_UNLOCKED ? 'U' : st == SCSI_MEDIUM_LOCKED ? 'L'
                    : st == SCSI_MEDIUM_EJECTED ? 'E' : '?';
    snprintf(out, cap, "md%c ss%lu:%02x pa%lu:%02x", md, (unsigned long)tt_msc_ss_count,
             (unsigned)tt_msc_ss_last, (unsigned long)tt_msc_prevent_count, (unsigned)tt_msc_prevent_last);
}

extern "C" PCD_HandleTypeDef hpcd_USB_OTG_FS;
void usb_msc_diag(char *out, int cap)
{
    USB_OTG_GlobalTypeDef *g = hpcd_USB_OTG_FS.Instance;
    if(!g) { snprintf(out, cap, "no pcd"); return; }
    USB_OTG_DeviceTypeDef *d = (USB_OTG_DeviceTypeDef *)((uint32_t)g + USB_OTG_DEVICE_BASE);
    snprintf(out, cap, "st%d vb%d fn%lu gi%lx", (int)hUsbMsc.dev_state,
             (int)((g->GOTGCTL & USB_OTG_GOTGCTL_BSESVLD) ? 1 : 0),
             (unsigned long)((d->DSTS >> 8) & 0x3FFF), (unsigned long)(g->GINTSTS & 0xFFFF));
}

// Second line: DCTL (bit1 = SDIS soft-disconnect -- must be 0), GCCFG (bit16 PWRDWN = transceiver
// powered, bit21 VBDEN), GUSBCFG (bit30 FDMOD forced device), and the PWR USB33 detector/ready bits.
void usb_msc_diag2(char *out, int cap)
{
    USB_OTG_GlobalTypeDef *g = hpcd_USB_OTG_FS.Instance;
    if(!g) { snprintf(out, cap, "no pcd"); return; }
    USB_OTG_DeviceTypeDef *d = (USB_OTG_DeviceTypeDef *)((uint32_t)g + USB_OTG_DEVICE_BASE);
    snprintf(out, cap, "dc%lx gc%lx u%lx p%lx", (unsigned long)(d->DCTL & 0xFF),
             (unsigned long)(g->GCCFG >> 16), (unsigned long)(g->GUSBCFG >> 28),
             (unsigned long)((PWR->CR3 >> 24) & 0xF));
}
uint32_t usb_msc_reads(void)      { return g_msc_reads; }
uint32_t usb_msc_writes(void)     { return g_msc_writes; }
uint32_t usb_msc_errors(void)     { return g_msc_errors; }
