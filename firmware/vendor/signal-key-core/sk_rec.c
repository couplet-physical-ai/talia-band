#include "sk_rec.h"

#include "hal.h"

static const char *TAG = "rec";

void sk_rec_init(sk_rec_t *rec, sk_led_t *led, sk_mic_t *mic, sk_amp_t *amp)
{
    *rec = (sk_rec_t){0};
    rec->led = led;
    rec->mic = mic;
    rec->amp = amp;
}

bool sk_rec_capturing(sk_rec_t *rec)
{
    rec->capturing = sk_mic_running(rec->mic);
    return rec->capturing;
}

/* After RX is confirmed off: LED off, then unmute. */
static void finish_stop(sk_rec_t *rec)
{
    rec->capturing = false;
    if (rec->stop_requested || rec->led->on) {
        if (sk_led_set(rec->led, false) != 0)
            hal_log(HAL_LOG_WARN, TAG, "LED off failed after confirmed stop (fails visible, not silent)");
    }
    sk_amp_capture_lock(rec->amp, false);
    if (rec->stop_requested) rec->stops_confirmed++;
    rec->stop_requested = false;
    rec->stop_attempts = 0;
}

int sk_rec_start(sk_rec_t *rec, uint32_t now_ms)
{
    if (sk_rec_capturing(rec)) return SK_REC_OK;
    if (rec->stop_requested) return SK_REC_PENDING;

    if (sk_amp_capture_lock(rec->amp, true) != 0) {
        hal_log(HAL_LOG_ERROR, TAG, "start refused: amplifier not confirmed muted");
        sk_amp_capture_lock(rec->amp, false);
        return SK_REC_ERR_AMP;
    }
    if (sk_led_set(rec->led, true) != 0) {
        hal_log(HAL_LOG_ERROR, TAG, "start refused: REC LED not confirmed on");
        sk_led_set(rec->led, false);
        sk_amp_capture_lock(rec->amp, false);
        return SK_REC_ERR_LED;
    }
    if (sk_mic_start(rec->mic, now_ms) != 0) {
        /* Undo, but only turn the LED off once RX is confirmed off. */
        rec->stop_requested = true;
        if (sk_mic_stop(rec->mic) == 0) {
            finish_stop(rec);
            rec->stops_confirmed--;   /* not a session stop */
        } else {
            rec->capturing = true;
        }
        return SK_REC_ERR_MIC;
    }
    rec->capturing = true;
    rec->starts++;
    hal_log(HAL_LOG_INFO, TAG, "capture started (LED confirmed on)");
    return SK_REC_OK;
}

int sk_rec_stop(sk_rec_t *rec)
{
    if (!sk_rec_capturing(rec) && !rec->stop_requested) {
        if (rec->led->on) finish_stop(rec);
        return SK_REC_OK;
    }
    rec->stop_requested = true;
    rec->stop_attempts++;
    if (sk_mic_stop(rec->mic) == 0) {
        finish_stop(rec);
        hal_log(HAL_LOG_INFO, TAG, "capture stop confirmed by I2S state; LED off");
        return SK_REC_OK;
    }
    rec->capturing = true;
    return SK_REC_PENDING;
}

bool sk_rec_enforce(sk_rec_t *rec)
{
    if (!sk_rec_capturing(rec)) {
        if (rec->stop_requested) finish_stop(rec);
        return false;
    }
    if (!sk_led_confirmed_on(rec->led)) {
        if (sk_led_set(rec->led, true) == 0) {
            rec->led_repairs++;
            hal_log(HAL_LOG_WARN, TAG, "REC LED found off while capturing: re-driven");
        } else {
            hal_log(HAL_LOG_ERROR, TAG, "REC LED cannot be held on: emergency capture stop");
            rec->emergency_stops++;
            rec->stop_requested = true;
            rec->stop_attempts++;
            if (sk_mic_stop(rec->mic) == 0) finish_stop(rec);
            return true;
        }
    }
    if (rec->stop_requested) {
        rec->stop_attempts++;
        if (sk_mic_stop(rec->mic) == 0) finish_stop(rec);
    }
    return false;
}

int sk_rec_led_selftest(sk_rec_t *rec)
{
    if (sk_rec_capturing(rec) || rec->stop_requested) return HAL_ERR_STATE;
    /* Lighting the LED without capture is harmless; capturing without it is not. */
    int rc = sk_led_set(rec->led, true);
    int rc2 = sk_led_set(rec->led, false);
    return rc != HAL_OK ? rc : rc2;
}
