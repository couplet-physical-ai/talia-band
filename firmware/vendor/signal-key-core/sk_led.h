/*
 * sk_led.h - REC LED driver (REC_LED_DRV, GPIO18 on r3 -> R21 -> D1). Every write is read back from the pad.
 * Only sk_rec.c may call sk_led_set(): that is where "capturing implies LED on" is enforced.
 */
#ifndef SK_LED_H
#define SK_LED_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     on;            /* pad confirmed high by readback after the last write */
    bool     fault;         /* last write or readback failed */
    uint32_t write_errors;  /* cumulative */
} sk_led_t;

int  sk_led_init(sk_led_t *led);             /* configures the pad low; returns HAL status */
int  sk_led_set(sk_led_t *led, bool on);     /* HAL_OK only when the readback matches */
bool sk_led_confirmed_on(sk_led_t *led);     /* re-reads the pad */

#endif
