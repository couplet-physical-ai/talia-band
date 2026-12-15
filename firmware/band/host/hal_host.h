/*
 * hal_host.h - simulated XIAO nRF52840 Sense for the host tests: GPIO pads with readback and fault
 * injection, a synthetic PDM microphone driven by simulated time, a captured host link and a battery.
 * Synthetic data only: no files, sockets or real audio.
 */
#ifndef HAL_HOST_H
#define HAL_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "band_hal.h"

#define HAL_HOST_MAX_LINES 256

void hal_host_reset(void);
void hal_host_set_time(uint32_t now_ms);
void hal_host_set_battery(int pct, bool charging);
void hal_host_set_battery_fails(bool fail);
void hal_host_set_battery_mv(int mv);         /* loaded VBAT the HAL reports (default 3900 mV) */
void hal_host_set_codec(int codec);           /* hal_audio_codec() from the next boot (default 0 = PCM16) */
void hal_host_set_log(bool on);

/* fault injection */
void hal_host_led_stuck_low(bool stuck);      /* the REC LED pad never reads high */
void hal_host_pdm_start_fails(bool fail);
void hal_host_pdm_stop_fails(bool fail);      /* PDM keeps running after stop until cleared */
void hal_host_pdm_running_unknown(bool unknown);
void hal_host_pdm_silent(bool silent);        /* running but delivers no samples (dead mic) */

/* observation */
int  hal_host_pad(int gpio);                  /* physical pad level (after polarity) as the core sees it */
bool hal_host_pdm_is_running(void);
uint32_t hal_host_pdm_starts(void);
size_t hal_host_nlines(void);
const char *hal_host_line(size_t i);          /* without the trailing newline */
void hal_host_clear_lines(void);
uint32_t hal_host_audio_chunks(void);
const band_audio_chunk_t *hal_host_last_chunk(void);
const char *hal_host_last_stream(void);
const char *hal_host_last_session(void);
uint32_t hal_host_audio_violations(void);     /* chunks sent while the LED pad was low */
bool hal_host_off_called(void);
bool hal_host_pairing_open(void);             /* last hal_link_set_pairing() value */
uint32_t hal_host_pairing_calls(void);
void hal_host_pairing_fails(bool fail);       /* hal_link_set_pairing returns an error */
uint32_t hal_host_critical_violations(void);  /* nested enter, or exit without enter */
int  hal_host_critical_depth(void);
void hal_host_refuse_off(bool refuse);
uint32_t hal_host_log_errors(void);
/* BLE connection parameter requests */
uint32_t hal_host_conn_calls(void);           /* hal_link_set_conn_params calls (accepted or not) */
const band_conn_params_t *hal_host_conn_last(void);   /* last accepted request, NULL if none */
void hal_host_conn_fails(bool fail);          /* hal_link_set_conn_params returns an error */

#endif
