#include "band_audio.h"

#include <string.h>

void band_audio_pcm16le(const int16_t *pcm, size_t n, uint8_t *out)
{
    for (size_t i = 0; i < n; i++) {
        uint16_t v = (uint16_t)pcm[i];
        out[2 * i] = (uint8_t)(v & 0xFF);
        out[2 * i + 1] = (uint8_t)(v >> 8);
    }
}

#define PKT_MAX 256

/* Payload bytes per notification; 0 if the ATT payload cannot carry the header. Always even, so a PCM16 payload
 * carries whole samples: an odd room (241 bytes at MTU 247) splits a sample across two notifications, and one lost
 * notification then shifts a host's byte stream for the rest of the session. */
static size_t ble_room(size_t att_payload)
{
    if (att_payload <= BAND_BLE_AUDIO_HDR) return 0;
    size_t room = att_payload - BAND_BLE_AUDIO_HDR;
    if (room > PKT_MAX - BAND_BLE_AUDIO_HDR) room = PKT_MAX - BAND_BLE_AUDIO_HDR;
    return room & ~(size_t)1;
}

size_t band_audio_ble_count(size_t len, size_t att_payload)
{
    size_t room = ble_room(att_payload);
    return room ? (len + room - 1) / room : 0;
}

void band_audio_ble_skip(size_t len, size_t att_payload, uint16_t *packet_index)
{
    *packet_index = (uint16_t)(*packet_index + band_audio_ble_count(len, att_payload));
}

int band_audio_ble_packetize(const uint8_t *bytes, size_t len, size_t att_payload, uint16_t *packet_index,
                             band_ble_notify_fn notify, void *ctx)
{
    uint8_t pkt[PKT_MAX];
    size_t room = ble_room(att_payload);
    if (room == 0) return -1;
    const uint16_t first = *packet_index;
    int sent = 0;
    uint8_t frame = 0;
    for (size_t off = 0; off < len; off += room) {
        size_t n = len - off < room ? len - off : room;
        pkt[0] = (uint8_t)(*packet_index & 0xFF);
        pkt[1] = (uint8_t)(*packet_index >> 8);
        pkt[2] = frame++;
        memcpy(pkt + BAND_BLE_AUDIO_HDR, bytes + off, n);
        int rc = notify(ctx, pkt, n + BAND_BLE_AUDIO_HDR);
        if (rc < 0) {
            /* the rest of this payload is lost: still use up its indices, so the host sees a gap */
            *packet_index = first;
            band_audio_ble_skip(len, att_payload, packet_index);
            return rc;
        }
        (*packet_index)++;
        sent++;
    }
    return sent;
}
