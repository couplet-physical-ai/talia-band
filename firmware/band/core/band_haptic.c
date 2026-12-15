#include "band_haptic.h"

#include <string.h>

#include "band_config.h"
#include "band_hal.h"
#include "band_pins.h"

/* on, off, on, ... (PROVISIONAL: tune on the motor once the band exists) */
static const uint16_t P_ACK[] = {60};
static const uint16_t P_DOUBLE[] = {60, 90, 60};
static const uint16_t P_ERROR[] = {150, 100, 150, 100, 150};
static const uint16_t P_ANSWER[] = {250, 120, 80};
static const uint16_t P_REC_START[] = {400, 150, 400};       /* two long pulses: unlike every other pattern */
static const uint16_t P_PAIRING[] = {60, 90, 60, 90, 60};    /* three short pulses */
static const uint16_t P_LOW_BATTERY[] = {100, 100, 100, 100, 300};   /* two short, one long */

static const struct {
    const uint16_t *s;
    uint8_t n;
} PATTERNS[BAND_HAPTIC__COUNT] = {
    [BAND_HAPTIC_ACK] = {P_ACK, 1},
    [BAND_HAPTIC_DOUBLE] = {P_DOUBLE, 3},
    [BAND_HAPTIC_ERROR] = {P_ERROR, 5},
    [BAND_HAPTIC_ANSWER_READY] = {P_ANSWER, 3},
    [BAND_HAPTIC_REC_START] = {P_REC_START, 3},
    [BAND_HAPTIC_PAIRING] = {P_PAIRING, 5},
    [BAND_HAPTIC_LOW_BATTERY] = {P_LOW_BATTERY, 5},
};

static void motor(band_haptic_t *h, bool on)
{
    if (hal_gpio_set(BAND_PIN_MOTOR, on ? 1 : 0) != HAL_OK) h->pin_errors++;
    h->on = on;
}

int band_haptic_init(band_haptic_t *h)
{
    memset(h, 0, sizeof *h);
    return hal_gpio_config_output(BAND_PIN_MOTOR, 0);
}

void band_haptic_play(band_haptic_t *h, band_haptic_pattern_t p, uint32_t now_ms)
{
    if ((unsigned)p >= BAND_HAPTIC__COUNT) return;
    bool was_on = h->on;
    h->pattern = p;
    h->steps = PATTERNS[p].s;
    h->nsteps = PATTERNS[p].n;
    h->step = 0;
    h->step_ms = now_ms;
    h->played++;
    /* Restarting a pattern while the motor runs would extend the current pulse: a host repeating "haptic" every
     * 50 ms kept the motor on indefinitely. Stop, then start the new pattern after an off gap. */
    h->lead_gap = was_on;
    motor(h, !was_on);
}

void band_haptic_tick(band_haptic_t *h, uint32_t now_ms)
{
    if (!h->steps) {
        if (h->on) motor(h, false);
        return;
    }
    if (h->lead_gap) {
        if (now_ms - h->step_ms < BAND_HAPTIC_GAP_MS) return;
        h->lead_gap = false;
        h->step_ms = now_ms;
        motor(h, true);
    }
    uint32_t dur = h->steps[h->step];
    if (h->on && dur > BAND_HAPTIC_MAX_ON_MS) dur = BAND_HAPTIC_MAX_ON_MS;
    while (h->steps && now_ms - h->step_ms >= dur) {
        h->step_ms += dur;
        h->step++;
        if (h->step >= h->nsteps) {
            h->steps = NULL;
            motor(h, false);
            break;
        }
        motor(h, (h->step % 2) == 0);
        dur = h->steps[h->step];
    }
}

bool band_haptic_busy(const band_haptic_t *h)
{
    return h->steps != NULL;
}

bool band_haptic_playing(const band_haptic_t *h, band_haptic_pattern_t p)
{
    return h->steps != NULL && h->pattern == p;
}

uint32_t band_haptic_duration(band_haptic_pattern_t p)
{
    uint32_t t = 0;
    if ((unsigned)p >= BAND_HAPTIC__COUNT) return 0;
    for (uint8_t i = 0; i < PATTERNS[p].n; i++) t += PATTERNS[p].s[i];
    return t;
}
