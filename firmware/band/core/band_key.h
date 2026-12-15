/*
 * band_key.h - the one side button: raw level -> debounced gestures (docs/protocol.md, kind "key").
 *
 *   press       released before BAND_KEY_HOLD_MS, and no second press began within BAND_KEY_DOUBLE_MS of
 *               the release (so a single press is reported BAND_KEY_DOUBLE_MS after release)
 *   double      a second short press began within BAND_KEY_DOUBLE_MS of the first release; reported on
 *               the second release
 *   hold_start  held for BAND_KEY_HOLD_MS (reported while still held)
 *   hold_3s     held for BAND_KEY_HOLD3_MS (reported while still held, after hold_start)
 *   hold_end    released after hold_start
 *
 * A pending first click that turns into a hold is reported as press first, then hold_start: a press is
 * never dropped, because a press is also the local stop.
 *
 * A button already held at boot produces no gesture at all (it must be released first). That makes "hold
 * the button through boot" free for the pairing gesture: band_key_boot_hold() reports it once, after the
 * button has stayed down for BAND_PAIR_BOOT_HOLD_MS from boot. It is not a wire gesture (no key event).
 */
#ifndef BAND_KEY_H
#define BAND_KEY_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BAND_G_PRESS,
    BAND_G_DOUBLE,
    BAND_G_HOLD_START,
    BAND_G_HOLD_END,
    BAND_G_HOLD_3S,
    BAND_G__COUNT
} band_gesture_t;

const char *band_gesture_str(band_gesture_t g);

typedef struct {
    bool     raw;            /* last raw sample */
    uint32_t raw_since_ms;   /* when raw last changed */
    bool     pressed;        /* debounced */
    uint32_t down_ms, up_ms;
    int      clicks;         /* short presses awaiting classification (0 or 1) */
    bool     second;         /* the current press is the second click of a double */
    bool     hold_sent, hold3_sent;
    bool     started;
    bool     boot_hold;      /* held continuously since the first sample after boot */
    bool     boot_hold_fired;
} band_key_t;

void band_key_init(band_key_t *k);
/* Feed the raw level (true = pressed) every tick. Writes up to max gestures, returns how many. */
int  band_key_update(band_key_t *k, bool raw_pressed, uint32_t now_ms, band_gesture_t *out, int max);
/* True exactly once per boot: the button has been held from boot for BAND_PAIR_BOOT_HOLD_MS (the pairing
 * gesture). Call after band_key_update. */
bool band_key_boot_hold(band_key_t *k, uint32_t now_ms);

#endif
