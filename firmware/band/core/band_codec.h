/*
 * band_codec.h - the codec-20 (Opus) audio path (docs/protocol.md section 5: "Opus 16 kHz, 10 ms frames").
 *
 * One 20 ms core chunk (BAND_CHUNK_SAMPLES = 320 samples) becomes one Opus packet that holds two 10 ms frames
 * (RFC 6716 code 1: two equal-size CBR frames behind one TOC byte), which the BLE HAL sends as one Omi audio
 * notification. Any Opus decoder decodes it as one 20 ms packet. libopus 1.5.2 fixed point (firmware/vendor/opus):
 * RESTRICTED_LOWDELAY (CELT only, wideband), 32 kbit/s CBR, complexity 3, voice signal hint; the Omi DevKit settings
 * on this board, except CBR (constant airtime per packet: 79 bytes every 20 ms).
 *
 * All memory is static: encoder state, repacketizer and the libopus pseudostack (band_opus_config.h). Not thread
 * safe: call from one task only (the Band core task on the XIAO).
 */
#ifndef BAND_CODEC_H
#define BAND_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BAND_OPUS_FRAME_SAMPLES 160      /* 10 ms at 16 kHz */
#define BAND_OPUS_BITRATE       32000
#define BAND_OPUS_COMPLEXITY    3        /* power-budget rule 3: <= 3 */
#define BAND_OPUS_FRAME_BYTES   (BAND_OPUS_BITRATE / 8 / 100)          /* 40 bytes per CBR 10 ms frame */
#define BAND_OPUS_PACKET_BYTES  (1 + 2 * (BAND_OPUS_FRAME_BYTES - 1))  /* 79: one TOC + two frames */
#define BAND_OPUS_MAX_PACKET    128      /* output buffer a caller provides */
#define BAND_OPUS_SCRATCH_BYTES 16384    /* = GLOBAL_STACK_SIZE in band_opus_config.h */
#define BAND_OPUS_SCRATCH_GUARD 1024     /* the top 1 kB must stay untouched, checked after every encode */

/* Sets the encoder up. HAL_OK, or an error (the platform then streams PCM16, codec 0, for this boot). */
int band_opus_init(void);
/* Back to a fresh encoder state (a new session), keeping the settings. */
int band_opus_reset(void);
/* Encodes exactly 2 x BAND_OPUS_FRAME_SAMPLES samples into one Opus packet. Returns its length in bytes, or a
 * negative HAL error (not initialised, wrong size, libopus error, scratch guard touched: then permanently). */
int band_opus_encode(const int16_t *pcm, size_t samples, uint8_t *out, size_t cap);
bool band_opus_ready(void);
/* Highest pseudostack use since band_opus_init, in bytes (paint and scan). */
size_t band_opus_scratch_used(void);
/* Bytes of static memory the codec holds (encoder state + repacketizer + scratch). */
size_t band_opus_static_bytes(void);

#endif
