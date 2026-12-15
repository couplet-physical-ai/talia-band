/*
 * band_hal.h - the only way the TALIA Band core touches hardware.
 *
 * It extends the vendored Signal Key HAL (vendor/signal-key-core/hal.h: GPIO with readback, ADC, sleep,
 * time, log; same conventions: HAL_OK or a negative hal_err_t) with what a Band needs: a PDM microphone,
 * the host link and the battery monitor. The Signal Key I2S/I2C/SD calls in hal.h are not used by the
 * Band and are not implemented by the Band HALs.
 *
 * Implementations:
 *   firmware/band/xiao/talia_band/hal_xiao.cpp   Seeed nRF52 Arduino core (Bluefruit + PDM)
 *   firmware/band/host/hal_host.c                 simulated board for the host tests
 */
#ifndef BAND_HAL_H
#define BAND_HAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal.h"

/* ---------------------------------------------------------------- PDM microphone (16 kHz mono PCM16) */
/* Only band_mic.c may call hal_pdm_start/hal_pdm_stop (check_gate.py); only sk_rec.c may call band_mic. */
int hal_pdm_start(uint32_t sample_rate_hz);
int hal_pdm_stop(void);
/* 1 = the PDM peripheral is running (capture possible), 0 = stopped, <0 = unknown (counts as running). */
int hal_pdm_running(void);
/* Non-blocking: copies up to max already-captured samples. */
int hal_pdm_read(int16_t *pcm, size_t max, size_t *got);

/* ---------------------------------------------------------------- host link */
/* One newline-terminated UTF-8 JSON line to the host (BLE: TX notifications chunked to MTU-3). */
int hal_link_send_line(const char *line, size_t len);

typedef struct {
    const char *stream;        /* "session" or "ask" */
    const char *session_id;
    uint32_t    chunk_seq;
    int64_t     t_ms;          /* first sample, ms since set_time */
    const int16_t *pcm;        /* BAND_CHUNK_SAMPLES samples */
    size_t      samples;
} band_audio_chunk_t;
/* One 20 ms audio chunk. BLE: Omi audio characteristic, packetised by band_audio_ble_packetize(). */
int hal_link_send_audio(const band_audio_chunk_t *chunk);

/* The BLE pairing window (docs/protocol.md section 1). The core opens it on the pairing gesture and closes it
 * after BAND_PAIR_WINDOW_MS, after a new bond, and at power-off; it starts closed at boot. While it is closed
 * the HAL refuses every new pairing, so only hosts that are already bonded can encrypt a link. */
int hal_link_set_pairing(bool open);

/* BLE connection parameters for the current host link (units: intervals 1.25 ms, timeout 10 ms). The core picks
 * them (band_power.c: band_conn_select / band_conn_params); the HAL asks the central for them. HAL_OK = the request
 * went out (the central decides what it grants); an error = not sent, the core retries later. */
typedef struct {
    uint16_t min_interval;
    uint16_t max_interval;
    uint16_t latency;          /* peripheral (slave) latency, in connection events */
    uint16_t timeout;          /* supervision timeout */
} band_conn_params_t;
int hal_link_set_conn_params(const band_conn_params_t *p);

/* The codec of the BLE audio characteristic for this boot: BAND_CODEC_PCM16 (0) or BAND_CODEC_OPUS (20). Fixed at
 * boot; hello.codec and every snapshot report it. The host HAL is PCM16 (the emulator and fixtures are codec 0). */
int hal_audio_codec(void);

/* A short critical section around state shared with the radio task (band_link.c). Never nested. */
void hal_critical_enter(void);
void hal_critical_exit(void);

/* ---------------------------------------------------------------- battery */
/* The HAL's latest cached battery state (refreshed every BAND_BAT_SAMPLE_MS; never blocks). */
int hal_battery_read(int *pct, bool *charging);
/* The same cached reading as VBAT in mV (filtered, under the present load): the low-battery thresholds. */
int hal_battery_read_mv(int *vbat_mv);

#endif /* BAND_HAL_H */
