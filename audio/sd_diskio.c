// audio/sd_diskio.c — FatFs disk I/O for the bit-banged SD driver (sd_spi.c).
//
// ⚠ REGISTERED DRIVER, not the classic diskio API the Pico build uses.
//
// libDaisy's own diskio.c already defines disk_read / disk_write / disk_status / disk_ioctl and
// dispatches them to drivers registered through ff_gen_drv. Defining those symbols here as well
// would be a duplicate-symbol collision the moment anything pulled libDaisy's diskio.o in. So this
// exposes a Diskio_drvTypeDef instead and hands it to FATFS_LinkDriver().
//
// ⚠ We cannot use libDaisy's FatFSInterface either: it only links its own SDMMC peripheral driver
// or USB host, and SDMMC is impossible on this board — the Daisy's SDMMC CMD line is D5, which is
// wired to the microSD module's GND (row 15, cut and jumpered). Hence the bit-bang.
//
// Single volume, 512-byte sectors. Writes are for the recorder only (see tt_sd_write).

#include "ff.h"
#include "ff_gen_drv.h"
#include "audio/sd_spi.h"

#include <stddef.h>
#include <stdint.h>

static DSTATUS tt_sd_status(BYTE lun)
{
    (void)lun;
    return sd_is_ready() ? 0 : STA_NOINIT;
}

static DSTATUS tt_sd_initialize(BYTE lun)
{
    (void)lun;
    return sd_init() ? 0 : STA_NOINIT;
}

static DRESULT tt_sd_read(BYTE lun, BYTE *buff, DWORD sector, UINT count)
{
    (void)lun;
#ifdef TT_SD_SDMMC
    return sd_read_blocks((uint32_t)sector, buff, count) ? RES_OK : RES_ERROR;   // one CMD18
#endif
    for(UINT i = 0; i < count; i++)
        if(!sd_read_block((uint32_t)sector + i, buff + (size_t)i * 512))
            return RES_ERROR;
    return RES_OK;
}

#if _USE_WRITE == 1
// ⚠ WRITABLE since 2026-11-29, for the SD recorder (audio/recorder.cpp, /recordings). It used to return
// RES_WRPRT on the grounds that nothing on the audio path writes the card; the recorder is the one
// deliberate exception, and it writes from the FOREGROUND only, never the callback. The MSC (drive mode)
// path writes through sd_write_blocks directly and never came through here.
// ⚠ sd_write_blocks waits for the card to finish programming, so CTRL_SYNC below can stay a no-op.
// ⚠ The bit-bang build (SD_SDMMC=0) is ~166 KB/s against the recorder's 144 KB/s: it links and works,
// but with almost no margin -- `rec stat` will show drops. Record on the SDMMC build.
static DRESULT tt_sd_write(BYTE lun, const BYTE *buff, DWORD sector, UINT count)
{
    (void)lun;
    return sd_write_blocks((uint32_t)sector, buff, count) ? RES_OK : RES_ERROR;
}
#endif

#if _USE_IOCTL == 1
static DRESULT tt_sd_ioctl(BYTE lun, BYTE cmd, void *buff)
{
    (void)lun;
    switch(cmd)
    {
        case CTRL_SYNC:        return RES_OK;
        case GET_SECTOR_COUNT: *(DWORD *)buff = sd_sector_count(); return RES_OK;
        case GET_SECTOR_SIZE:  *(WORD  *)buff = 512;               return RES_OK;
        case GET_BLOCK_SIZE:   *(DWORD *)buff = 1;                 return RES_OK;
        default:               return RES_PARERR;
    }
}
#endif

const Diskio_drvTypeDef tt_sd_driver = {
    tt_sd_initialize,
    tt_sd_status,
    tt_sd_read,
#if _USE_WRITE == 1
    tt_sd_write,
#endif
#if _USE_IOCTL == 1
    tt_sd_ioctl,
#endif
};
