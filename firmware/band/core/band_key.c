#include "band_key.h"

#include <string.h>

#include "band_config.h"

static const char *const G_STR[BAND_G__COUNT] = {"press", "double", "hold_start", "hold_end", "hold_3s"};

const char *band_gesture_str(band_gesture_t g)
{
    return ((unsigned)g < BAND_G__COUNT) ? G_STR[g] : "press";
}

void band_key_init(band_key_t *k)
{
    memset(k, 0, sizeof *k);
}

static void emit(band_gesture_t g, band_gesture_t *out, int max, int *n)
{
    if (*n < max) out[(*n)++] = g;
}

int band_key_update(band_key_t *k, bool raw_pressed, uint32_t now_ms, band_gesture_t *out, int max)
{
    int n = 0;
    if (!k->started) {
        k->started = true;
        k->raw = raw_pressed;
        k->raw_since_ms = now_ms;
        k->pressed = false;   /* a button held at boot must be released before it counts */
        if (raw_pressed) k->hold3_sent = k->hold_sent = true, k->pressed = true, k->down_ms = now_ms;
        k->boot_hold = raw_pressed;
        return 0;
    }
    if (raw_pressed != k->raw) {
        k->raw = raw_pressed;
        k->raw_since_ms = now_ms;
    }

    /* a single click whose double window has expired */
    if (!k->pressed && k->clicks == 1 && now_ms - k->up_ms > BAND_KEY_DOUBLE_MS) {
        k->clicks = 0;
        emit(BAND_G_PRESS, out, max, &n);
    }

    bool stable = now_ms - k->raw_since_ms >= BAND_KEY_DEBOUNCE_MS;
    if (stable && k->raw != k->pressed) {
        k->pressed = k->raw;
        if (k->pressed) {
            k->down_ms = now_ms;
            k->hold_sent = k->hold3_sent = false;
            k->second = (k->clicks == 1);   /* window still open (checked above) */
        } else {
            k->up_ms = now_ms;
            k->boot_hold = false;
            if (k->hold_sent) {
                if (!k->hold3_sent) emit(BAND_G_HOLD_END, out, max, &n);
                k->clicks = 0;
            } else if (k->second) {
                k->clicks = 0;
                emit(BAND_G_DOUBLE, out, max, &n);
            } else {
                k->clicks = 1;
            }
            k->second = false;
        }
    }

    if (k->pressed) {
        uint32_t held = now_ms - k->down_ms;
        if (!k->hold_sent && held >= BAND_KEY_HOLD_MS) {
            if (k->second) emit(BAND_G_PRESS, out, max, &n);   /* the first click is not lost */
            k->clicks = 0;
            k->second = false;
            k->hold_sent = true;
            emit(BAND_G_HOLD_START, out, max, &n);
        }
        if (k->hold_sent && !k->hold3_sent && held >= BAND_KEY_HOLD3_MS) {
            k->hold3_sent = true;
            emit(BAND_G_HOLD_3S, out, max, &n);
        }
    }
    return n;
}

bool band_key_boot_hold(band_key_t *k, uint32_t now_ms)
{
    if (!k->boot_hold || k->boot_hold_fired || !k->pressed) return false;
    if (now_ms - k->down_ms < BAND_PAIR_BOOT_HOLD_MS) return false;
    k->boot_hold_fired = true;
    return true;
}
