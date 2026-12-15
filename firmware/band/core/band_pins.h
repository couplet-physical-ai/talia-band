/*
 * band_pins.h - TALIA Band pin map (Seeed XIAO nRF52840 Sense, no custom PCB).
 *
 * Numbers are nRF52840 GPIO numbers: P0.n = n, P1.n = 32 + n (what the vendored hal.h calls "gpio").
 * The HAL owns electrical polarity: the core always uses logical levels (1 = asserted). The onboard RGB
 * LED is active low, so hal_xiao drives P0.26 low for logical 1 and reads the real pad back through the
 * connected input buffer (NRF_P0->IN), inverting again. Only band_pins.h, compat/sk_pins.h, the vendored
 * sk_led.c and HAL implementations may name BAND_PIN_REC_LED (firmware/band/tools/check_gate.py).
 */
#ifndef BAND_PINS_H
#define BAND_PINS_H

#define BAND_PIN_BUTTON        3    /* D1  = P0.03: side tactile switch to GND, internal pull-up, low = pressed */
#define BAND_PIN_MOTOR         28   /* D2  = P0.28: AO3400A gate (100R series, 100k to GND) for the pager motor,
                                     * high = on. Standard drive only: the nRF52840 PS marks P0.28 "standard drive,
                                     * low frequency I/O only", so never H0H1 here (bench notes, unpublished). */
#define BAND_PIN_REC_LED       26   /* LED_RED = P0.26: onboard red LED behind the light pipe (REC) */
#define BAND_PIN_VBAT_ADC      31   /* P0.31 / AIN7: VBAT through the 1M/510k divider */
#define BAND_PIN_VBAT_EN       14   /* P0.14 (READ_BAT): held LOW always - enables the divider and keeps
                                     * P0.31 below VDD while charging (high here exposes P0.31 to VBAT) */
#define BAND_PIN_CHG_N         17   /* P0.17: BQ25101 ~CHG, low = charging */
#define BAND_PIN_HICHG         13   /* P0.13: BQ25101 ISET select through 2.7k. High-Z input = 50 mA (0.33C for
                                     * 150 mAh); output low = 100 mA. NEVER drive it high: that back-drives ISET
                                     * (regulated near 1 V) and collapses the charge current. */

#define BAND_REC_LED_ACTIVE_LOW 1

#endif /* BAND_PINS_H */
