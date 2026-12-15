#include "band_link.h"

#include <string.h>

#include "band_hal.h"

void band_link_init(band_link_t *l)
{
    memset(l, 0, sizeof *l);
}

/* ====================================================================== radio side */

/* Caller holds the critical section. */
static void set_state(band_link_t *l, bool connected, bool secured, bool notify)
{
    if (l->connected == connected && l->secured == secured && l->notify == notify) return;
    l->connected = connected;
    l->secured = secured;
    l->notify = notify;
    l->epoch++;
    l->overflow = 0;   /* refused lines of the old epoch are not answered on the new one */
}

void band_link_radio_connected(band_link_t *l)
{
    hal_critical_enter();
    set_state(l, false, false, false);   /* a new connection is always a new epoch */
    set_state(l, true, false, false);
    hal_critical_exit();
}

void band_link_radio_disconnected(band_link_t *l)
{
    hal_critical_enter();
    set_state(l, false, false, false);
    hal_critical_exit();
}

void band_link_radio_secured(band_link_t *l, bool notify_enabled)
{
    hal_critical_enter();
    if (l->connected) set_state(l, true, true, l->notify || notify_enabled);
    hal_critical_exit();
}

void band_link_radio_notify(band_link_t *l, bool enabled)
{
    hal_critical_enter();
    if (l->connected) set_state(l, true, l->secured, enabled);
    hal_critical_exit();
}

void band_link_radio_bonded(band_link_t *l)
{
    hal_critical_enter();
    l->bonded_pending = true;
    hal_critical_exit();
}

static void push_line(band_link_t *l)
{
    if (!l->rx_text) return;   /* blank: the core would answer nothing */
    hal_critical_enter();
    if (!l->connected || !l->secured || l->epoch != l->rx_epoch) {
        l->lines_unsecured++;
        hal_critical_exit();
        return;
    }
    if (l->overflow || l->w - l->r >= BAND_LINK_QUEUE) {
        if (!l->overflow) l->overflow_epoch = l->epoch;
        l->overflow++;
        l->lines_overflowed++;
        hal_critical_exit();
        return;
    }
    uint32_t w = l->w;
    uint32_t epoch = l->epoch;
    hal_critical_exit();
    /* slot w is ours until w advances: the main loop reads only slots below w */
    band_link_line_t *e = &l->q[w % BAND_LINK_QUEUE];
    e->epoch = epoch;
    e->len = l->rx_len;
    memcpy(e->data, l->rx, l->rx_len);
    hal_critical_enter();
    l->w = w + 1;
    hal_critical_exit();
}

void band_link_radio_rx(band_link_t *l, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        uint32_t epoch = l->epoch;   /* one aligned word: atomic read */
        if (l->rx_epoch != epoch) {  /* a partial line never crosses a link change */
            l->rx_epoch = epoch;
            l->rx_len = 0;
            l->rx_text = false;
        }
        char c = (char)data[i];
        if (c == '\n') {
            push_line(l);
            l->rx_len = 0;
            l->rx_text = false;
        } else if (l->rx_len < BAND_MAX_LINE + 1) {
            l->rx[l->rx_len++] = c;
            if (c != ' ' && c != '\t' && c != '\r') l->rx_text = true;
        } else {
            l->rx_text = true;   /* over-long: still answered once */
        }
    }
}

/* ====================================================================== main loop */

bool band_link_current(band_link_t *l)
{
    hal_critical_enter();
    bool cur = l->core_up && l->core_epoch == l->epoch && l->connected && l->secured && l->notify;
    hal_critical_exit();
    return cur;
}

void band_link_poll(band_link_t *l, band_device_t *d, bool radio_alive, uint32_t now_ms)
{
    hal_critical_enter();
    uint32_t epoch = l->epoch;
    bool up = l->connected && l->secured && l->notify;
    bool bonded = l->bonded_pending;
    l->bonded_pending = false;
    hal_critical_exit();

    if (bonded) band_device_pairing_bonded(d, now_ms);

    /* 1. down: derived from the latched state, so it cannot be lost behind queued lines */
    if (l->core_up && (epoch != l->core_epoch || !up || !radio_alive)) {
        if (epoch == l->core_epoch && up) l->forced_downs++;   /* the radio is gone but no callback said so */
        l->core_up = false;
        l->spent_epoch = l->core_epoch;
        band_device_link_down(d, now_ms);
    }
    /* 2. up: a new epoch only (new connection_id, seq 1, hello) */
    if (!l->core_up && up && radio_alive && epoch != l->spent_epoch) {
        l->core_up = true;
        l->core_epoch = epoch;
        band_device_link_up(d, now_ms);
    }
    /* 3. lines, in arrival order, then one denial per line that did not fit */
    for (;;) {
        uint32_t over = 0, over_epoch = 0;
        hal_critical_enter();
        bool empty = l->r == l->w;
        if (empty) {
            over = l->overflow;
            over_epoch = l->overflow_epoch;
            l->overflow = 0;
        }
        hal_critical_exit();
        if (empty) {
            if (over && l->core_up && over_epoch == l->core_epoch)
                for (uint32_t i = 0; i < over; i++) band_device_line_dropped(d, now_ms);
            break;
        }
        band_link_line_t *e = &l->q[l->r % BAND_LINK_QUEUE];
        if (l->core_up && e->epoch == l->core_epoch) band_device_on_line(d, e->data, e->len, now_ms);
        else l->lines_stale++;
        hal_critical_enter();
        l->r++;
        hal_critical_exit();
    }
}
