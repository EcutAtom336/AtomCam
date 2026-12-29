#pragma once

#include <stdbool.h>
#include <stdint.h>

/* One raw AAC-LC access unit per buffer (mono, 16 kHz, 32 kb/s, 1024 samples).
 * MP4 AudioSpecificConfig: 0x14 0x08. No ADTS header. */
#define VIDEO_AAC_BYTES 2048

/* Single owner: serialize all calls on the audio worker. Stop the music player
 * first. Close before switching direction, pausing or seeking. */
bool video_mic_open(void);
/* Supply VIDEO_AAC_BYTES. Each successful non-flush call captures 64 ms,
 * returning bytes or 0 for encoder delay (including skipped priming frames).
 * At end, repeat with flush=true until 0 (EOF); no more PCM is read.
 * Either mode returns -1 on error. */
int video_mic_read(uint8_t *aac, bool flush);
void video_mic_close(void);

bool video_speaker_open(int volume); /* 0 (muted) through 100 */
/* Queues one access unit, blocking for space. Close discards pending PCM. */
bool video_speaker_write(uint8_t *aac, unsigned bytes);
void video_speaker_drain(void); /* Normal EOF only, not pause or seek. */
void video_speaker_close(void);
