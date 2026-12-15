/*
 * compat/sk_mic.h - the Band's PDM microphone behind the Signal Key sk_mic API, so the vendored capture
 * gate (sk_rec.c) runs unmodified. Implemented in band_mic.c over hal_pdm_*.
 * Only sk_rec.c may call sk_mic_start/sk_mic_stop (check_gate.py).
 */
#ifndef SK_MIC_H
#define SK_MIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool     running;          /* last HAL-confirmed state */
    bool     dead;             /* no frames for BAND_MIC_DEAD_MS while running (after startup) */
    uint32_t start_ms;
    uint32_t last_frame_ms;    /* last poll that delivered samples */
    uint64_t frames;           /* all samples since boot */
    uint64_t session_frames;   /* samples since the last start */
    uint32_t read_errors;
} sk_mic_t;

void   sk_mic_init(sk_mic_t *mic);
int    sk_mic_start(sk_mic_t *mic, uint32_t now_ms);
int    sk_mic_stop(sk_mic_t *mic);           /* HAL_OK only when the HAL confirms PDM is stopped */
bool   sk_mic_running(sk_mic_t *mic);        /* asks the HAL; an unknown answer counts as running */
/* Reads pending samples into pcm (up to max_pcm). Updates counters and dead detection. */
size_t sk_mic_poll(sk_mic_t *mic, uint32_t now_ms, int16_t *pcm, size_t max_pcm);

#endif
