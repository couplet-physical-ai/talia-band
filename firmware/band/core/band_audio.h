/*
 * band_audio.h - BLE audio framing (docs/protocol.md section 5, Omi DevKit compatible):
 * each notification is [packet_index u16 LE][frame_index u8][payload]. One 20 ms PCM16 chunk (640 bytes)
 * is split into as many notifications as the ATT payload allows, each carrying whole samples (an even
 * number of bytes: 240 + 240 + 160 at MTU 247); packet_index increments per notification across the
 * connection, frame_index counts notifications within the chunk.
 */
#ifndef BAND_AUDIO_H
#define BAND_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#define BAND_BLE_AUDIO_HDR 3

typedef int (*band_ble_notify_fn)(void *ctx, const uint8_t *data, size_t len);

/* Little-endian PCM16 bytes of samples (2 x n bytes into out). */
void band_audio_pcm16le(const int16_t *pcm, size_t n, uint8_t *out);
/* Splits bytes into notifications of at most att_payload bytes (MTU - 3). Returns notifications sent,
 * or a negative value from notify (stops at the first failure). Either way packet_index ends past every
 * notification this payload takes, so a payload lost entirely or in part is a gap the host can see. */
int band_audio_ble_packetize(const uint8_t *bytes, size_t len, size_t att_payload, uint16_t *packet_index,
                             band_ble_notify_fn notify, void *ctx);
/* Notifications a payload of len bytes takes at this ATT payload (0 if att_payload cannot carry the header). */
size_t band_audio_ble_count(size_t len, size_t att_payload);
/* A payload that will never be sent (dropped from a queue): advances packet_index past the notifications it
 * would have taken, so the loss is a gap (docs/protocol.md section 5). */
void band_audio_ble_skip(size_t len, size_t att_payload, uint16_t *packet_index);

#endif
