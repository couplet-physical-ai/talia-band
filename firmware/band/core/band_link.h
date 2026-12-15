/*
 * band_link.h - the host link between a radio task (BLE callbacks) and the main loop, without lost events.
 *
 * The radio side never queues "link up" or "link down". It updates a latched link state (connected,
 * encrypted, TX notifications on) and bumps an epoch on every change. The main loop derives up/down from that
 * state on every poll, so a link loss can never be dropped, however many host lines are waiting, and a new
 * connection can never inherit the previous connection_id / seq: any change in between is a new epoch, so the
 * core sees link_down (fault, capture off) and then a fresh link_up (new connection-N, seq 1, hello).
 *
 * Host lines go through a bounded queue tagged with the epoch they arrived in. A line from an older epoch is
 * discarded (its host is gone). A line that does not fit is not lost silently: once the queue overflows,
 * every later line is counted instead of queued until the main loop has drained the queue, and each counted
 * line is then answered with one invalid_envelope denial (nothing consumed), so responses stay strictly in
 * step with the host's lines (docs/protocol.md section 2). Blank lines are dropped at the radio side because
 * the core answers them with nothing.
 *
 * Only an encrypted link (bonded host, docs/protocol.md section 1) counts as up; lines on an unencrypted link
 * are never queued. The main loop also passes its own view of the radio (radio_alive): if that says the
 * connection is gone while the latched state still says up (a lost callback), the core is told link_down and
 * the epoch is not reused.
 *
 * Producer functions (band_link_radio_*) run in the radio task(s); band_link_poll / band_link_current run in
 * the main loop. Shared fields change only inside hal_critical_enter/exit (never nested).
 */
#ifndef BAND_LINK_H
#define BAND_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "band_config.h"
#include "band_device.h"

typedef struct {
    uint32_t epoch;
    uint16_t len;
    char     data[BAND_MAX_LINE + 1];
} band_link_line_t;

typedef struct {
    /* shared, written by the radio side inside a critical section */
    volatile uint32_t epoch;            /* +1 whenever connected / secured / notify changes */
    volatile bool     connected, secured, notify;
    volatile bool     bonded_pending;   /* a new bond was stored: the core closes the pairing window */
    band_link_line_t  q[BAND_LINK_QUEUE];
    volatile uint32_t w, r;             /* w: radio side, r: main loop */
    volatile uint32_t overflow;         /* lines refused since the queue filled (current epoch) */
    volatile uint32_t overflow_epoch;
    /* radio side only: line assembly */
    char     rx[BAND_MAX_LINE + 1];
    uint16_t rx_len;
    bool     rx_text;                   /* the line has a non-blank byte */
    uint32_t rx_epoch;
    /* main loop only */
    bool     core_up;                   /* the core has been told link_up */
    uint32_t core_epoch;                /* the epoch it was told about */
    uint32_t spent_epoch;               /* an epoch that went down is never brought up again */
    /* diagnostics */
    volatile uint32_t lines_overflowed, lines_unsecured;
    uint32_t lines_stale, forced_downs;
} band_link_t;

void band_link_init(band_link_t *l);

/* ---- radio side */
void band_link_radio_connected(band_link_t *l);
void band_link_radio_disconnected(band_link_t *l);
/* The link is encrypted; notify_enabled = TX notifications already on (a bonded host's restored CCCD). */
void band_link_radio_secured(band_link_t *l, bool notify_enabled);
void band_link_radio_notify(band_link_t *l, bool enabled);
void band_link_radio_bonded(band_link_t *l);
/* Raw bytes written to RX; complete lines end at '\n'. An over-long line is passed on as BAND_MAX_LINE + 1
 * bytes so the core answers it with exactly one invalid_envelope. */
void band_link_radio_rx(band_link_t *l, const uint8_t *data, size_t len);

/* ---- main loop */
/* Delivers, in this order: a new bond, link down, link up, queued lines (and denials for lines that did not
 * fit). radio_alive = the platform's live view (connection exists, encrypted, TX notifications on). */
void band_link_poll(band_link_t *l, band_device_t *d, bool radio_alive, uint32_t now_ms);
/* True if output may go to the radio now: the core's link is up and is still the radio's current link. */
bool band_link_current(band_link_t *l);

#endif
