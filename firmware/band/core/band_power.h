/*
 * band_power.h - TALIA Band power policy (bench notes, unpublished). Pure functions and one small state machine; the
 * core (band_device.c) applies the results through the HAL, nothing here touches hardware.
 *
 *   BLE connection parameters: which profile the host link should use and what numbers that profile is.
 *     STREAM whenever a session is underway (armed .. asking, or capture still running / stop unconfirmed), IDLE
 *     once at rest and BAND_CONN_SETTLE_MS after the link came up, NONE (leave it alone) otherwise.
 *   Low battery: from the HAL's loaded, filtered VBAT. OK -> LOW (warning) after BAND_BAT_HOLD_MS below
 *     BAND_BAT_WARN_MV, LOW -> OK above BAND_BAT_WARN_CLEAR_MV or when charging; any -> CUTOFF after
 *     BAND_BAT_HOLD_MS below BAND_BAT_CUTOFF_MV. CUTOFF latches until the next boot, and a boot below
 *     BAND_BAT_BOOT_MIN_MV is refused unless charging. Nothing triggers while charging.
 */
#ifndef BAND_POWER_H
#define BAND_POWER_H

#include <stdbool.h>
#include <stdint.h>

#include "band_hal.h"

typedef enum {
    BAND_CONN_NONE = 0,     /* no request: no host link, or the link is still settling */
    BAND_CONN_IDLE,
    BAND_CONN_STREAM,
} band_conn_profile_t;

/* link_up: the core's host link; ms_since_up: time since it came up; session_active: armed, consented,
 * connecting, recording, asking, or capture still running (including an unconfirmed stop). */
band_conn_profile_t band_conn_select(bool link_up, uint32_t ms_since_up, bool session_active);
/* The numbers for a profile and codec (BAND_CODEC_PCM16 / BAND_CODEC_OPUS). false for BAND_CONN_NONE. */
bool band_conn_params(band_conn_profile_t p, int codec, band_conn_params_t *out);
/* Bluetooth Core spec + Apple Accessory Design Guidelines limits (see band_config.h). */
bool band_conn_params_valid(const band_conn_params_t *p);
const char *band_conn_profile_str(band_conn_profile_t p);

typedef enum { BAND_BAT_OK = 0, BAND_BAT_LOW, BAND_BAT_CUTOFF } band_bat_level_t;
typedef enum { BAND_BAT_EV_NONE = 0, BAND_BAT_EV_WARN, BAND_BAT_EV_CLEAR, BAND_BAT_EV_CUTOFF } band_bat_event_t;

typedef struct {
    band_bat_level_t level;
    bool     below_warn, below_cut;     /* the last valid sample was under that threshold ... */
    uint32_t warn_since, cut_since;     /* ... continuously since then */
} band_lowbat_t;

void band_lowbat_init(band_lowbat_t *b);
/* One sample (any rate). vbat_mv <= 0 = no valid reading: nothing changes. Returns the transition, if any. */
band_bat_event_t band_lowbat_update(band_lowbat_t *b, int vbat_mv, bool charging, uint32_t now_ms);
/* At boot: false = go straight back to System OFF (below BAND_BAT_BOOT_MIN_MV and not charging). An invalid
 * reading (<= 0) allows the boot: the DW01 protection remains the backstop. */
bool band_lowbat_boot_allowed(int vbat_mv, bool charging);

#endif
