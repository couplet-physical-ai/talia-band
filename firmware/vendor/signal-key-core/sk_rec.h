/*
 * sk_rec.h - the capture gate. THE ONLY PLACE that starts/stops microphone capture or switches the REC
 * LED for capture, so the invariant "capturing implies REC LED on" lives in one file:
 *
 *   start: mute the amplifier (half-duplex) -> LED on, confirmed by readback -> I2S RX on.
 *          The LED step failing aborts the start; capture never begins.
 *   stop:  I2S RX off -> confirmed off by the HAL's state -> only then LED off -> unmute.
 *          Never by timeout: while the HAL cannot confirm RX is off, the LED stays on.
 *   every tick (sk_rec_enforce): if RX is running and the LED pad is not high, re-drive it; if that
 *          fails, stop capture immediately (the invariant wins over the recording).
 *
 * "capturing" is always the HAL's answer (hal_i2s_rx_running), never a cached intention.
 * tools/check_gate.py fails the build checks if any other core file calls sk_mic_start/sk_mic_stop/
 * sk_led_set or the HAL's I2S RX start/stop.
 */
#ifndef SK_REC_H
#define SK_REC_H

#include <stdbool.h>
#include <stdint.h>

#include "sk_amp.h"
#include "sk_led.h"
#include "sk_mic.h"

enum {
    SK_REC_OK = 0,
    SK_REC_ERR_AMP = -20,     /* amplifier could not be confirmed muted */
    SK_REC_ERR_LED = -21,     /* REC LED could not be confirmed on: capture not started */
    SK_REC_ERR_MIC = -22,     /* I2S RX did not start */
    SK_REC_PENDING = -23,     /* stop requested, RX not yet confirmed off (LED stays on) */
};

typedef struct {
    sk_led_t *led;
    sk_mic_t *mic;
    sk_amp_t *amp;
    bool      capturing;        /* last HAL answer */
    bool      stop_requested;
    uint32_t  stop_attempts;
    uint32_t  starts, stops_confirmed;
    uint32_t  emergency_stops;  /* capture stopped because the LED could not be held on */
    uint32_t  led_repairs;      /* LED found low while capturing and re-driven successfully */
} sk_rec_t;

void sk_rec_init(sk_rec_t *rec, sk_led_t *led, sk_mic_t *mic, sk_amp_t *amp);
int  sk_rec_start(sk_rec_t *rec, uint32_t now_ms);
int  sk_rec_stop(sk_rec_t *rec);          /* SK_REC_OK when confirmed stopped and LED off */
/* Returns true when an emergency stop happened this call (the caller raises the LED fault). */
bool sk_rec_enforce(sk_rec_t *rec);
bool sk_rec_capturing(sk_rec_t *rec);
/* LED on/off with readback while NOT capturing (boot / fault-clear self-test). HAL_OK when both confirm. */
int  sk_rec_led_selftest(sk_rec_t *rec);

#endif
