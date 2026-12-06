// audio/takes.h — list and play back the SD recorder's takes (/recordings/take-NNNN-<stream>.wav).
//
// The player is the backing engine's ONE-SHOT mode (backing_play_file): same SD streaming ring, same
// post-chain mix point, plays once at unity and stops itself. So a take plays back exactly the way a
// backing track does -- through the out jack AND the headphones -- and you can play along over it.
//
// ⚠ It shares the one streaming engine with backing tracks: playing a take stops any backing track,
// and entering/stepping song mode stops a take.
// ⚠ Recording while a take plays records the take too (the recorder takes MAIN, which includes the
// backing mix). That is allowed on purpose -- it is how you overdub onto a take. Playing the take
// that is BEING recorded is refused (the file is open for writing).
#ifndef TT_TAKES_H
#define TT_TAKES_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TAKES_MAX 64   // newest 64 are listed; older ones stay on the card, just not in the picker

// (Re)scan /recordings. Blocking (one directory read) -- call from the menu / console, not mid-block.
// Sorted NEWEST FIRST (highest take number first, then stream name).
void        takes_scan(void);
int         takes_count(void);
int         takes_number(int i);          // take number NNNN, 0 when out of range
const char *takes_stream(int i);          // "main", "cha-dry", ...; "" when out of range
uint32_t    takes_seconds(int i);         // length, from the file size (recorder format: 24-bit mono 48k)
const char *takes_path(int i);
bool        takes_truncated(void);        // the folder held more than TAKES_MAX takes

// Play take i once (0 = success, else a negative BACKING_ERR_* or TAKES_ERR_RECORDING).
int         takes_play(int i);
void        takes_stop(void);             // stop a playing take; leaves a backing track alone
int         takes_playing(void);          // index of the take playing, or -1

#define TAKES_ERR_RECORDING (-100)        // that take is the one being recorded right now

#ifdef __cplusplus
}
#endif

#endif // TT_TAKES_H
