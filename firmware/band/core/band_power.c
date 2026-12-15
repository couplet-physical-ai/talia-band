#include "band_power.h"

#include "band_config.h"

/* ====================================================================== BLE connection parameters */

band_conn_profile_t band_conn_select(bool link_up, uint32_t ms_since_up, bool session_active)
{
    if (!link_up) return BAND_CONN_NONE;
    if (session_active) return BAND_CONN_STREAM;           /* a start must not wait for a slow link */
    if (ms_since_up < BAND_CONN_SETTLE_MS) return BAND_CONN_NONE;   /* hello/status at the central's interval */
    return BAND_CONN_IDLE;
}

bool band_conn_params(band_conn_profile_t p, int codec, band_conn_params_t *out)
{
    switch (p) {
    case BAND_CONN_IDLE:
        *out = (band_conn_params_t){BAND_CONN_IDLE_MIN, BAND_CONN_IDLE_MAX, BAND_CONN_IDLE_LATENCY, BAND_CONN_IDLE_TIMEOUT};
        return true;
    case BAND_CONN_STREAM:
        if (codec == BAND_CODEC_OPUS)
            *out = (band_conn_params_t){BAND_CONN_OPUS_MIN, BAND_CONN_OPUS_MAX, BAND_CONN_STREAM_LATENCY,
                                        BAND_CONN_STREAM_TIMEOUT};
        else
            *out = (band_conn_params_t){BAND_CONN_PCM_MIN, BAND_CONN_PCM_MAX, BAND_CONN_STREAM_LATENCY,
                                        BAND_CONN_STREAM_TIMEOUT};
        return true;
    default:
        return false;
    }
}

bool band_conn_params_valid(const band_conn_params_t *p)
{
    /* everything in microseconds */
    uint32_t min_us = (uint32_t)p->min_interval * 1250u, max_us = (uint32_t)p->max_interval * 1250u;
    uint32_t to_us = (uint32_t)p->timeout * 10000u;
    uint32_t eff_us = max_us * ((uint32_t)p->latency + 1u);
    /* Bluetooth Core spec, LL connection parameters */
    if (p->min_interval < 6 || p->max_interval > 3200 || p->min_interval > p->max_interval) return false;
    if (p->latency > 499 || p->timeout < 10 || p->timeout > 3200) return false;
    if (to_us <= 2u * eff_us) return false;
    /* Apple Accessory Design Guidelines (Bluetooth LE connection parameters) */
    if (min_us < 15000u) return false;
    if (!(min_us + 15000u <= max_us || max_us == 15000u)) return false;
    if (eff_us > 2000000u) return false;
    if (p->latency > 30) return false;
    if (to_us < 2000000u || to_us > 6000000u) return false;
    if (3u * eff_us >= to_us) return false;
    return true;
}

const char *band_conn_profile_str(band_conn_profile_t p)
{
    return p == BAND_CONN_IDLE ? "idle" : p == BAND_CONN_STREAM ? "stream" : "none";
}

/* ====================================================================== low battery */

void band_lowbat_init(band_lowbat_t *b)
{
    *b = (band_lowbat_t){0};
}

/* below-threshold timer: true once the condition has held for BAND_BAT_HOLD_MS */
static bool held(bool cond, bool *below, uint32_t *since, uint32_t now_ms)
{
    if (!cond) {
        *below = false;
        return false;
    }
    if (!*below) {
        *below = true;
        *since = now_ms;
    }
    return now_ms - *since >= BAND_BAT_HOLD_MS;
}

band_bat_event_t band_lowbat_update(band_lowbat_t *b, int vbat_mv, bool charging, uint32_t now_ms)
{
    if (b->level == BAND_BAT_CUTOFF) return BAND_BAT_EV_NONE;   /* latched until the next boot */
    if (vbat_mv <= 0) return BAND_BAT_EV_NONE;
    if (charging) {
        b->below_warn = b->below_cut = false;
        if (b->level == BAND_BAT_LOW) {
            b->level = BAND_BAT_OK;
            return BAND_BAT_EV_CLEAR;
        }
        return BAND_BAT_EV_NONE;
    }
    if (held(vbat_mv < BAND_BAT_CUTOFF_MV, &b->below_cut, &b->cut_since, now_ms)) {
        b->level = BAND_BAT_CUTOFF;
        return BAND_BAT_EV_CUTOFF;
    }
    if (b->level == BAND_BAT_OK) {
        if (held(vbat_mv < BAND_BAT_WARN_MV, &b->below_warn, &b->warn_since, now_ms)) {
            b->level = BAND_BAT_LOW;
            return BAND_BAT_EV_WARN;
        }
    } else if (vbat_mv >= BAND_BAT_WARN_CLEAR_MV) {
        b->level = BAND_BAT_OK;
        b->below_warn = false;
        return BAND_BAT_EV_CLEAR;
    }
    return BAND_BAT_EV_NONE;
}

bool band_lowbat_boot_allowed(int vbat_mv, bool charging)
{
    return charging || vbat_mv <= 0 || vbat_mv >= BAND_BAT_BOOT_MIN_MV;
}
