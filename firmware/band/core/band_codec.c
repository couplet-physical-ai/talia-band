#include "band_codec.h"

#include <string.h>

#include "band_hal.h"
#include "band_opus_config.h"
#include "opus.h"

_Static_assert(GLOBAL_STACK_SIZE == BAND_OPUS_SCRATCH_BYTES, "band_opus_config.h and band_codec.h disagree");
_Static_assert(BAND_OPUS_SCRATCH_GUARD < BAND_OPUS_SCRATCH_BYTES, "guard larger than the scratch");

static const char *TAG = "opus";

/* Encoder state: opus_encoder_get_size(1) is 24,612 bytes on a 64-bit host, a little less on the Cortex-M4. */
#define ENC_BYTES 26624
#define RP_BYTES 2048     /* 1.5 tracks padding and extensions per frame: about 1.1 kB on a 64-bit host */
#define PAINT 0xA5

static uint64_t g_enc_mem[ENC_BYTES / 8];
static uint64_t g_rp_mem[RP_BYTES / 8];
static uint64_t g_scratch_mem[BAND_OPUS_SCRATCH_BYTES / 8];
static bool g_ready, g_failed;

/* libopus asks for its pseudostack once (OVERRIDE_OPUS_ALLOC_SCRATCH): always this static buffer. */
void *opus_alloc_scratch(size_t size)
{
    if (size > sizeof g_scratch_mem) return NULL;
    return g_scratch_mem;
}

static OpusEncoder *enc(void) { return (OpusEncoder *)(void *)g_enc_mem; }
static OpusRepacketizer *rp(void) { return (OpusRepacketizer *)(void *)g_rp_mem; }

static int configure(void)
{
    if (opus_encoder_init(enc(), 16000, 1, OPUS_APPLICATION_RESTRICTED_LOWDELAY) != OPUS_OK) return HAL_ERR;
    if (opus_encoder_ctl(enc(), OPUS_SET_BITRATE(BAND_OPUS_BITRATE)) != OPUS_OK) return HAL_ERR;
    if (opus_encoder_ctl(enc(), OPUS_SET_VBR(0)) != OPUS_OK) return HAL_ERR;
    if (opus_encoder_ctl(enc(), OPUS_SET_COMPLEXITY(BAND_OPUS_COMPLEXITY)) != OPUS_OK) return HAL_ERR;
    if (opus_encoder_ctl(enc(), OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)) != OPUS_OK) return HAL_ERR;
    if (opus_encoder_ctl(enc(), OPUS_SET_BANDWIDTH(OPUS_BANDWIDTH_WIDEBAND)) != OPUS_OK) return HAL_ERR;
    return HAL_OK;
}

int band_opus_init(void)
{
    g_ready = false;
    if ((size_t)opus_encoder_get_size(1) > sizeof g_enc_mem || (size_t)opus_repacketizer_get_size() > sizeof g_rp_mem) {
        hal_log(HAL_LOG_ERROR, TAG, "state does not fit: encoder %d B, repacketizer %d B", opus_encoder_get_size(1),
                opus_repacketizer_get_size());
        g_failed = true;
        return HAL_ERR_FULL;
    }
    memset(g_scratch_mem, PAINT, sizeof g_scratch_mem);
    if (configure() != HAL_OK) {
        hal_log(HAL_LOG_ERROR, TAG, "encoder setup failed");
        g_failed = true;
        return HAL_ERR;
    }
    g_failed = false;
    g_ready = true;
    return HAL_OK;
}

int band_opus_reset(void)
{
    if (!g_ready) return HAL_ERR_STATE;
    return opus_encoder_ctl(enc(), OPUS_RESET_STATE) == OPUS_OK ? HAL_OK : HAL_ERR;
}

bool band_opus_ready(void) { return g_ready && !g_failed; }

size_t band_opus_scratch_used(void)
{
    const uint8_t *s = (const uint8_t *)g_scratch_mem;
    size_t n = sizeof g_scratch_mem;
    while (n > 0 && s[n - 1] == PAINT) n--;
    return n;
}

size_t band_opus_static_bytes(void) { return sizeof g_enc_mem + sizeof g_rp_mem + sizeof g_scratch_mem; }

/* The top BAND_OPUS_SCRATCH_GUARD bytes are never expected to be used; check a few words at their bottom edge. */
static bool guard_intact(void)
{
    const uint8_t *s = (const uint8_t *)g_scratch_mem + sizeof g_scratch_mem - BAND_OPUS_SCRATCH_GUARD;
    for (size_t i = 0; i < 32; i++)
        if (s[i] != PAINT) return false;
    return true;
}

int band_opus_encode(const int16_t *pcm, size_t samples, uint8_t *out, size_t cap)
{
    unsigned char frame[2][BAND_OPUS_MAX_PACKET];
    opus_int32 len[2];
    if (!band_opus_ready()) return HAL_ERR_STATE;
    if (!pcm || !out || samples != 2 * BAND_OPUS_FRAME_SAMPLES) return HAL_ERR_ARG;
    for (int k = 0; k < 2; k++) {
        len[k] = opus_encode(enc(), pcm + k * BAND_OPUS_FRAME_SAMPLES, BAND_OPUS_FRAME_SAMPLES, frame[k],
                             (opus_int32)sizeof frame[k]);
        if (len[k] < 0) {
            hal_log(HAL_LOG_ERROR, TAG, "encode failed (%d)", (int)len[k]);
            return HAL_ERR_IO;
        }
    }
    if (!guard_intact()) {
        g_failed = true;   /* never expected: stop encoding rather than run on a corrupted pseudostack */
        hal_log(HAL_LOG_ERROR, TAG, "pseudostack guard touched (%u B used): encoder stopped", (unsigned)band_opus_scratch_used());
        return HAL_ERR_FULL;
    }
    opus_repacketizer_init(rp());
    if (opus_repacketizer_cat(rp(), frame[0], len[0]) != OPUS_OK || opus_repacketizer_cat(rp(), frame[1], len[1]) != OPUS_OK)
        return HAL_ERR_IO;
    opus_int32 n = opus_repacketizer_out(rp(), out, (opus_int32)cap);
    return n > 0 ? (int)n : HAL_ERR_FULL;
}
