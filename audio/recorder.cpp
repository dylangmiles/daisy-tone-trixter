// audio/recorder.cpp — SD-card WAV recorder. See recorder.h for the contract.
#include "audio/recorder.h"
#include "ff.h"
#include "daisy_seed.h"              // DSY_SDRAM_BSS
#include "audio/sd_daisy_shim.h"     // time_us_32()

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REC_DIR        "/recordings"
#define REC_RATE       48000u
#define REC_CHANS      1u
#define REC_BYTES      3u                       // 24-bit PCM
#define REC_STREAM     "main"

// ⚠ Ring of FLOATS in SDRAM, 2^17 = 131072 samples = 2.73 s at 48 kHz (512 kB). Sized for the
// foreground's worst stalls, not for throughput: an IR load or card reload blocks the loop for a few
// hundred ms, and an SD card may hold a write busy for up to 250 ms while it erases. Power of two:
// the index masking assumes it.
#define RING_SAMPLES   131072u
#define RING_MASK      (RING_SAMPLES - 1u)

// ⚠ 4096 samples x 3 bytes = 12288 B = EXACTLY 24 sectors. Together with the 512-byte header (see
// below) every chunk starts on a sector boundary, so FatFs hands our buffer straight to a multi-block
// write instead of going through its one-sector window. ~85 ms of audio per chunk; at the SDMMC
// driver's ~6 MB/s it costs ~2 ms of foreground time.
#define CHUNK_SAMPLES  4096u
#define CHUNK_BYTES    (CHUNK_SAMPLES * REC_BYTES)
#define MAX_CHUNKS_PER_SERVICE 4                // catch-up after a stall, still bounded per pass

// Header + FAT entry refresh period: a take cut short by a power pull keeps up to this much less.
#define SYNC_MS        5000u

// ⚠ 512-byte header: RIFF + fmt(16) + a JUNK pad + data header, so the samples start at byte 512 --
// sector-aligned. JUNK is a standard RIFF filler chunk; every reader skips it.
#define HDR_BYTES      512u
#define JUNK_BYTES     (HDR_BYTES - 12u - 24u - 8u - 8u)   // = 460

static float   DSY_SDRAM_BSS s_ring[RING_SAMPLES];
static uint8_t DSY_SDRAM_BSS s_buf[CHUNK_BYTES];
static uint8_t               s_hdr[HDR_BYTES];

static volatile bool     s_active = false;      // callback may push
static volatile uint32_t s_head   = 0;          // written by the callback only (monotonic)
static volatile uint32_t s_tail   = 0;          // written by the foreground only (monotonic)
static volatile uint32_t s_dropped = 0;

static bool     s_open = false;                 // file open (foreground state)
static FIL      s_fil;
static int      s_take = 0;
static char     s_path[48] = "";
static uint32_t s_data_bytes = 0;
static uint32_t s_last_sync_ms = 0;
static uint32_t s_max_write_us = 0;
static uint32_t s_errors = 0;

static inline void compiler_barrier(void) { __asm volatile("" ::: "memory"); }

const char *recorder_err_str(int c)
{
    switch(c)
    {
        case RECORDER_ERR_BUSY:   return "already recording";
        case RECORDER_ERR_NOCARD: return "no SD card mounted";
        case RECORDER_ERR_MKDIR:  return "could not create " REC_DIR;
        case RECORDER_ERR_OPEN:   return "could not create the file";
        case RECORDER_ERR_WRITE:  return "header write failed";
        default:                  return "ok";
    }
}

bool        recorder_active(void)  { return s_open; }
int         recorder_take(void)    { return s_take; }
const char *recorder_path(void)    { return s_path; }
uint32_t    recorder_seconds(void) { return s_data_bytes / (REC_BYTES * REC_CHANS) / REC_RATE; }

void recorder_stats(uint32_t *dropped, int *ring_pct, uint32_t *max_write_us, uint32_t *errors)
{
    if(dropped)      *dropped      = s_dropped;
    if(ring_pct)     *ring_pct     = (int)((s_head - s_tail) * 100u / RING_SAMPLES);
    if(max_write_us) *max_write_us = s_max_write_us;
    if(errors)       *errors       = s_errors;
}

// ------------------------------------------------------------------ header

static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

static void build_header(uint32_t data_bytes)
{
    memset(s_hdr, 0, sizeof s_hdr);
    const uint32_t pad = data_bytes & 1u;                       // RIFF chunks are word-aligned
    memcpy(s_hdr + 0, "RIFF", 4);
    wr32(s_hdr + 4, HDR_BYTES - 8u + data_bytes + pad);
    memcpy(s_hdr + 8, "WAVE", 4);
    memcpy(s_hdr + 12, "fmt ", 4);
    wr32(s_hdr + 16, 16);
    wr16(s_hdr + 20, 1);                                        // PCM
    wr16(s_hdr + 22, REC_CHANS);
    wr32(s_hdr + 24, REC_RATE);
    wr32(s_hdr + 28, REC_RATE * REC_CHANS * REC_BYTES);
    wr16(s_hdr + 32, REC_CHANS * REC_BYTES);
    wr16(s_hdr + 34, REC_BYTES * 8);
    memcpy(s_hdr + 36, "JUNK", 4);
    wr32(s_hdr + 40, JUNK_BYTES);
    memcpy(s_hdr + HDR_BYTES - 8u, "data", 4);
    wr32(s_hdr + HDR_BYTES - 4u, data_bytes);
}

// Rewrite the header with the current length, return to the end, and flush the FAT entry.
static bool refresh_header(void)
{
    const FSIZE_t end = f_tell(&s_fil);
    build_header(s_data_bytes);
    UINT bw = 0;
    if(f_lseek(&s_fil, 0) != FR_OK) return false;
    if(f_write(&s_fil, s_hdr, HDR_BYTES, &bw) != FR_OK || bw != HDR_BYTES) return false;
    if(f_lseek(&s_fil, end) != FR_OK) return false;
    return f_sync(&s_fil) == FR_OK;
}

// ------------------------------------------------------------------ naming

// Next take = 1 + the highest "take-NNNN-*" in the folder. Never reuses a number, even after deletes
// in the middle, so a take number always means the same recording.
static int next_take(void)
{
    int max = 0;
    DIR dir;
    if(f_opendir(&dir, REC_DIR) != FR_OK) return 1;
    FILINFO fno;
    while(f_readdir(&dir, &fno) == FR_OK && fno.fname[0])
    {
        if(strncmp(fno.fname, "take-", 5) != 0) continue;
        int n = (int)strtol(fno.fname + 5, NULL, 10);
        if(n > max) max = n;
    }
    f_closedir(&dir);
    return max + 1;
}

// ------------------------------------------------------------------ control

static void close_file(bool finalize)
{
    if(!s_open) return;
    if(finalize)
    {
        if(s_data_bytes & 1u)                                   // RIFF pad byte, not part of "data"
        {
            const uint8_t z = 0; UINT bw;
            f_write(&s_fil, &z, 1, &bw);
        }
        if(!refresh_header()) s_errors++;
        f_close(&s_fil);
    }
    s_open = false;
}

// A write went wrong (card full, card error): keep what is already on the card and stop cleanly.
static void fail(const char *why)
{
    s_errors++;
    s_active = false;
    printf("!! rec: %s -- take %d stopped at %lus (%s)\n", why, s_take,
           (unsigned long)recorder_seconds(), s_path);
    close_file(true);
}

int recorder_start(void)
{
    if(s_open) return RECORDER_ERR_BUSY;

    FRESULT mr = f_mkdir(REC_DIR);
    if(mr != FR_OK && mr != FR_EXIST)
        return (mr == FR_NOT_READY || mr == FR_NOT_ENABLED || mr == FR_DISK_ERR) ? RECORDER_ERR_NOCARD
                                                                                  : RECORDER_ERR_MKDIR;
    s_take = next_take();
    snprintf(s_path, sizeof s_path, REC_DIR "/take-%04d-" REC_STREAM ".wav", s_take);

    if(f_open(&s_fil, s_path, FA_WRITE | FA_CREATE_NEW) != FR_OK)
        return RECORDER_ERR_OPEN;

    build_header(0);
    UINT bw = 0;
    if(f_write(&s_fil, s_hdr, HDR_BYTES, &bw) != FR_OK || bw != HDR_BYTES || f_sync(&s_fil) != FR_OK)
    {
        f_close(&s_fil);
        f_unlink(s_path);
        return RECORDER_ERR_WRITE;
    }

    s_open          = true;
    s_data_bytes    = 0;
    s_dropped       = 0;
    s_max_write_us  = 0;
    s_errors        = 0;
    s_last_sync_ms  = daisy::System::GetNow();
    s_tail          = s_head;                                   // empty ring (callback is idle)
    compiler_barrier();
    s_active        = true;                                     // ⚠ LAST: the callback starts pushing now
    return 0;
}

// Pack n samples from the ring to 24-bit LE and write them. false = write failed (already handled).
static bool write_samples(uint32_t n)
{
    const uint32_t tail = s_tail;
    for(uint32_t i = 0; i < n; i++)
    {
        float x = s_ring[(tail + i) & RING_MASK];
        // Clamp to the 24-bit range: the codec clips at full scale too, so the file holds what the
        // out jack played.
        int32_t v = (int32_t)lrintf(x * 8388607.0f);
        if(v >  8388607) v =  8388607;
        if(v < -8388608) v = -8388608;
        uint8_t *p = s_buf + i * REC_BYTES;
        p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16);
    }
    compiler_barrier();
    s_tail = tail + n;                                          // ring slots free once packed

    const uint32_t bytes = n * REC_BYTES;
    const uint32_t t0 = time_us_32();
    UINT bw = 0;
    const FRESULT fr = f_write(&s_fil, s_buf, bytes, &bw);
    const uint32_t dt = time_us_32() - t0;
    if(dt < 10000000u && dt > s_max_write_us) s_max_write_us = dt;   // discard a timer-wrap fiction
    if(fr != FR_OK)  { fail("SD write error"); return false; }
    if(bw != bytes)  { s_data_bytes += bw - (bw % REC_BYTES); fail("card full"); return false; }
    s_data_bytes += bytes;
    return true;
}

void recorder_service(void)
{
    if(!s_open) return;
    for(int k = 0; k < MAX_CHUNKS_PER_SERVICE; k++)
    {
        if(s_head - s_tail < CHUNK_SAMPLES) break;
        if(!write_samples(CHUNK_SAMPLES)) return;
    }
    const uint32_t now = daisy::System::GetNow();
    if(now - s_last_sync_ms >= SYNC_MS)
    {
        s_last_sync_ms = now;
        if(!refresh_header()) fail("header refresh failed");
    }
}

void recorder_stop(void)
{
    if(!s_open) return;
    s_active = false;                                           // callback stops pushing at its next block
    compiler_barrier();
    for(;;)                                                     // drain everything still in the ring
    {
        uint32_t avail = s_head - s_tail;
        if(avail == 0) break;
        if(avail > CHUNK_SAMPLES) avail = CHUNK_SAMPLES;
        if(!write_samples(avail)) return;                       // fail() already closed it
    }
    close_file(true);
}

void recorder_abort(void)
{
    s_active = false;
    if(s_open) { s_open = false; s_errors++; }                  // no I/O: the card is gone
}

// ------------------------------------------------------------- audio thread

void recorder_push(const float *main, size_t n)
{
    if(!s_active) return;
    const uint32_t head = s_head;
    if(RING_SAMPLES - (head - s_tail) < n) { s_dropped += (uint32_t)n; return; }
    for(size_t i = 0; i < n; i++)
        s_ring[(head + i) & RING_MASK] = main[i];
    compiler_barrier();                                         // samples land before the head moves
    s_head = head + (uint32_t)n;
}
