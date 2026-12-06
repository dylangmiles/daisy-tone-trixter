// audio/takes.cpp — see takes.h.
#include "audio/takes.h"
#include "audio/backing.h"
#include "audio/recorder.h"
#include "ff.h"
#include "daisy_seed.h"                    // DSY_SDRAM_BSS

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define REC_DIR         "/recordings"
#define REC_HDR_BYTES   512u               // recorder.cpp: RIFF + fmt + JUNK pad + data header
#define REC_BYTES_PER_S (48000u * 3u)      // recorder.cpp: 48 kHz, 24-bit, mono

struct Take { int num; char stream[12]; uint32_t bytes; };

// ⚠ SDRAM, not DTCM: DTCM is ~88 % full (the song tables moved out for the same reason). Read only
// in the foreground menu/console path, so SDRAM latency is irrelevant. Not zeroed at boot -- s_n is.
static Take DSY_SDRAM_BSS s_takes[TAKES_MAX];
static int  s_n         = 0;
static bool s_truncated = false;
static char s_path[64];
static char s_playing_path[64];            // path handed to the engine; "" = none of ours

// Newest first: higher take number, then stream name so a take's streams group together.
static bool newer(const Take *a, const Take *b) {
    if (a->num != b->num) return a->num > b->num;
    return strcmp(a->stream, b->stream) < 0;
}

// Parse "take-NNNN-<stream>.wav". Returns false for anything else (sidecars, stray files).
static bool parse_name(const char *fn, Take *t) {
    if (strncmp(fn, "take-", 5) != 0) return false;
    char *end;
    long n = strtol(fn + 5, &end, 10);
    if (end == fn + 5 || *end != '-' || n <= 0) return false;
    const char *st = end + 1;
    size_t l = strlen(st);
    if (l < 5 || strcasecmp(st + l - 4, ".wav") != 0) return false;
    size_t sl = l - 4;
    if (sl == 0 || sl >= sizeof t->stream) return false;
    memcpy(t->stream, st, sl); t->stream[sl] = 0;
    t->num = (int)n;
    return true;
}

void takes_scan(void) {
    s_n = 0;
    s_truncated = false;
    DIR dir;
    if (f_opendir(&dir, REC_DIR) != FR_OK) return;
    FILINFO fno;
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
        if (fno.fattrib & AM_DIR) continue;
        if (fno.fname[0] == '.') continue;               // macOS AppleDouble sidecars
        Take t;
        if (!parse_name(fno.fname, &t)) continue;
        t.bytes = (uint32_t)fno.fsize;
        // Keep the newest TAKES_MAX: insertion into a sorted array, dropping the oldest when full.
        if (s_n == TAKES_MAX) {
            s_truncated = true;
            if (!newer(&t, &s_takes[s_n - 1])) continue;
            s_n--;
        }
        int k = s_n++;
        while (k > 0 && newer(&t, &s_takes[k - 1])) { s_takes[k] = s_takes[k - 1]; k--; }
        s_takes[k] = t;
    }
    f_closedir(&dir);
    // ⚠ Say so when the table fills -- every silent cap on the card's contents has bitten once.
    if (s_truncated)
        printf("!! /recordings has more than %d takes -- only the newest %d are listed\n", TAKES_MAX, TAKES_MAX);
}

int         takes_count(void)     { return s_n; }
bool        takes_truncated(void) { return s_truncated; }
int         takes_number(int i)   { return (i >= 0 && i < s_n) ? s_takes[i].num : 0; }
const char *takes_stream(int i)   { return (i >= 0 && i < s_n) ? s_takes[i].stream : ""; }

uint32_t takes_seconds(int i) {
    if (i < 0 || i >= s_n || s_takes[i].bytes <= REC_HDR_BYTES) return 0;
    return (s_takes[i].bytes - REC_HDR_BYTES) / REC_BYTES_PER_S;
}

const char *takes_path(int i) {
    if (i < 0 || i >= s_n) return "";
    snprintf(s_path, sizeof s_path, REC_DIR "/take-%04d-%s.wav", s_takes[i].num, s_takes[i].stream);
    return s_path;
}

int takes_play(int i) {
    if (i < 0 || i >= s_n) return BACKING_ERR_NOFILE;
    const char *p = takes_path(i);
    if (recorder_active() && strcmp(p, recorder_path()) == 0) return TAKES_ERR_RECORDING;
    strncpy(s_playing_path, p, sizeof s_playing_path - 1); s_playing_path[sizeof s_playing_path - 1] = 0;
    int rc = backing_play_file(s_playing_path);
    if (rc != 0) s_playing_path[0] = 0;
    return rc;
}

void takes_stop(void) {
    if (backing_file_mode()) backing_stop();
    s_playing_path[0] = 0;
}

int takes_playing(void) {
    if (!backing_file_mode() || !s_playing_path[0]) return -1;
    char p[64];
    for (int i = 0; i < s_n; i++) {
        snprintf(p, sizeof p, REC_DIR "/take-%04d-%s.wav", s_takes[i].num, s_takes[i].stream);
        if (strcmp(p, s_playing_path) == 0) return i;
    }
    return -1;
}
