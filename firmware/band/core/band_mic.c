/*
 * band_mic.c - PDM microphone (XIAO Sense MSM261D3526H1CPM) behind the sk_mic API used by the vendored
 * capture gate. The only file that starts or stops the PDM peripheral.
 */
#include "sk_mic.h"

#include <string.h>

#include "band_config.h"
#include "band_hal.h"

static const char *TAG = "mic";

void sk_mic_init(sk_mic_t *mic)
{
    memset(mic, 0, sizeof *mic);
}

bool sk_mic_running(sk_mic_t *mic)
{
    int r = hal_pdm_running();
    mic->running = (r != 0);   /* unknown (<0) counts as running: never claim capture is off unconfirmed */
    return mic->running;
}

int sk_mic_start(sk_mic_t *mic, uint32_t now_ms)
{
    int rc = hal_pdm_start(BAND_MIC_RATE_HZ);
    if (rc == HAL_OK && hal_pdm_running() != 1) rc = HAL_ERR_STATE;
    if (rc != HAL_OK) {
        hal_log(HAL_LOG_ERROR, TAG, "PDM start failed (%d)", rc);
        sk_mic_running(mic);
        return rc;
    }
    mic->running = true;
    mic->dead = false;
    mic->start_ms = now_ms;
    mic->last_frame_ms = now_ms;
    mic->session_frames = 0;
    return HAL_OK;
}

int sk_mic_stop(sk_mic_t *mic)
{
    int rc = hal_pdm_stop();
    if (sk_mic_running(mic)) return rc != HAL_OK ? rc : HAL_ERR_STATE;
    return HAL_OK;
}

size_t sk_mic_poll(sk_mic_t *mic, uint32_t now_ms, int16_t *pcm, size_t max_pcm)
{
    size_t total = 0;
    if (!mic->running || !pcm) return 0;
    while (total < max_pcm) {
        size_t got = 0;
        if (hal_pdm_read(pcm + total, max_pcm - total, &got) != HAL_OK) {
            mic->read_errors++;
            break;
        }
        if (got == 0) break;
        total += got;
    }
    if (total) {
        mic->frames += total;
        mic->session_frames += total;
        mic->last_frame_ms = now_ms;
    }
    if (now_ms - mic->start_ms >= BAND_MIC_STARTUP_MS && now_ms - mic->last_frame_ms >= BAND_MIC_DEAD_MS) {
        if (!mic->dead) hal_log(HAL_LOG_ERROR, TAG, "no PDM samples for %u ms: mic dead", (unsigned)BAND_MIC_DEAD_MS);
        mic->dead = true;
    }
    return total;
}
