// audio/recorder.h — record the pedal's output to the SD card as WAV.
//
// Phase 1 records ONE stream: MAIN = the final mix that goes to the out jack AND the headphone amp
// (g_work after the tuner mute -- the same signal as USB ch1). Mono, 48 kHz, 24-bit PCM.
//
// FILES: /recordings/take-NNNN-<stream>.wav, e.g. /recordings/take-0007-main.wav.
//   - NNNN is the TAKE number: one per start/stop, 1 + the highest take already in the folder, so a
//     reboot never overwrites an earlier take. Survives deletions (it never fills gaps backwards).
//   - <stream> names the signal-graph node, matching the USB routing convention (main, cha-dry,
//     cha-wet, chb-dry, chb-wet). When more streams are recorded later, one take writes one file per
//     stream with the SAME take number, so they sort together and line up sample-for-sample.
//   - /recordings is at the card ROOT, outside /tonetrix, so the studio's Sync never touches it.
//
// SPLIT, same as backing.cpp but in the other direction:
//   recorder_push()    -- AUDIO CALLBACK. Copies the block into an SDRAM ring. Never blocks, never
//                         touches the card. Drops (and counts) samples if the ring is full.
//   recorder_service() -- FOREGROUND LOOP. Drains the ring to the card in sector-aligned chunks.
//   start/stop          -- FOREGROUND only (open/close/header I/O).
//
// ⚠ The ring is ~2.7 s, so the foreground may block for that long (an IR load, a slow card write
// while the card erases) without losing audio. `rec stat` reports drops + the worst write time.
//
// ⚠ Power-pull safe-ish: the WAV header and the FAT entry are refreshed every few seconds, so a take
// cut short by pulling the power keeps everything up to the last refresh.
#ifndef TT_RECORDER_H
#define TT_RECORDER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Start a new take. Returns 0 on success, else a negative RECORDER_ERR_*.
int         recorder_start(void);
// Stop: drains what is left in the ring, finalises the header, closes the file. Safe when idle.
void        recorder_stop(void);
// The card vanished (removed / about to reset): drop the session WITHOUT touching the card.
void        recorder_abort(void);

bool        recorder_active(void);
int         recorder_take(void);              // current (or last) take number, 0 = none yet
const char *recorder_path(void);              // current (or last) file path, "" if none
uint32_t    recorder_seconds(void);           // length of the current take, from samples written

// AUDIO CALLBACK: append one block of the MAIN stream. No-op unless recording.
void        recorder_push(const float *main, size_t n);
// FOREGROUND: write buffered audio to the card. Cheap when idle.
void        recorder_service(void);

// Diagnostics for `rec stat`.
void        recorder_stats(uint32_t *dropped, int *ring_pct, uint32_t *max_write_us, uint32_t *errors);

const char *recorder_err_str(int code);

#define RECORDER_ERR_BUSY    (-1)   // already recording
#define RECORDER_ERR_NOCARD  (-2)   // no mounted card
#define RECORDER_ERR_MKDIR   (-3)   // could not create /recordings
#define RECORDER_ERR_OPEN    (-4)   // could not create the file
#define RECORDER_ERR_WRITE   (-5)   // header write failed

#ifdef __cplusplus
}
#endif

#endif // TT_RECORDER_H
