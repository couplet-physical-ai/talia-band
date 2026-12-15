/*
 * band_haptic.h - pager motor patterns (protocol op "haptic" plus local feedback). Non-blocking: the tick
 * drives the motor pin. Only this module touches BAND_PIN_MOTOR. A pulse never exceeds
 * BAND_HAPTIC_MAX_ON_MS, and the motor is off whenever no pattern is playing. A pattern started while the motor
 * is on begins after a BAND_HAPTIC_GAP_MS off gap, so back-to-back patterns (a host repeating "haptic", or a
 * fault right after the start pulse) can never chain into one continuous run.
 */
#ifndef BAND_HAPTIC_H
#define BAND_HAPTIC_H

#include <stdbool.h>
#include <stdint.h>

#include "band_proto.h"

typedef struct {
    band_haptic_pattern_t pattern;   /* the pattern last started */
    const uint16_t *steps;   /* alternating on/off durations, ms; NULL = idle */
    uint8_t  nsteps, step;
    uint32_t step_ms;        /* start of the current step */
    bool     on;
    bool     lead_gap;       /* started while the motor was on: off for BAND_HAPTIC_GAP_MS first */
    uint32_t played;
    uint32_t pin_errors;
} band_haptic_t;

int  band_haptic_init(band_haptic_t *h);
void band_haptic_play(band_haptic_t *h, band_haptic_pattern_t p, uint32_t now_ms);
void band_haptic_tick(band_haptic_t *h, uint32_t now_ms);
bool band_haptic_busy(const band_haptic_t *h);
/* True while pattern p is still playing. */
bool band_haptic_playing(const band_haptic_t *h, band_haptic_pattern_t p);
/* Total duration of a pattern, ms (tests). */
uint32_t band_haptic_duration(band_haptic_pattern_t p);

#endif
