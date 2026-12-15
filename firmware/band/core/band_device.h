/*
 * band_device.h - the TALIA Band state machine (docs/protocol.md section 3) and command dispatch.
 *
 * Capture goes only through the vendored Signal Key gate (vendor/signal-key-core/sk_rec.c): start lights
 * the REC LED and reads the pad back before the PDM mic starts; stop is confirmed by the PDM state before
 * the LED goes off; every tick sk_rec_enforce re-drives a dropped LED or stops capture. capture_active in
 * every snapshot is the HAL's answer and rec_indicator is a fresh pad readback.
 *
 * The platform calls, in its main loop / BLE callbacks (all from one thread):
 *   band_device_link_up / band_device_link_down     a host link appeared / was lost
 *   band_device_on_line                              one complete host line (without '\n')
 *   band_device_line_dropped                         a host line the platform could not buffer
 *   band_device_gesture                              a decoded button gesture (band_key)
 *   band_device_pairing_open                         the pairing gesture (band_key_boot_hold)
 *   band_device_pairing_bonded                       the radio stored a new bond
 *   band_device_tick                                 every BAND_TICK_MS
 * Output goes through hal_link_send_line / hal_link_send_audio.
 *
 * Mirrors tools/band-emulator/band_model.py rule for rule; both replay protocol/fixtures.
 */
#ifndef BAND_DEVICE_H
#define BAND_DEVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "band_config.h"
#include "band_haptic.h"
#include "band_key.h"
#include "band_power.h"
#include "band_proto.h"
#include "sk_amp.h"
#include "sk_led.h"
#include "sk_mic.h"
#include "sk_rec.h"

typedef enum {
    BAND_ST_IDLE,
    BAND_ST_ARMED,
    BAND_ST_CONSENTED,
    BAND_ST_CONNECTING,
    BAND_ST_RECORDING,
    BAND_ST_ASKING,
    BAND_ST_STOPPING,
    BAND_ST_STOPPED,
    BAND_ST_FAULT,
    BAND_ST_OFF,
    BAND_ST__COUNT
} band_state_t;

const char *band_state_str(band_state_t s);

typedef struct {
    /* identity */
    char     device_id[BAND_ID_MAX + 1];
    char     boot_id[BAND_ID_MAX + 1];
    char     connection_id[BAND_ID_MAX + 1];
    /* link */
    bool     link_up;
    uint32_t generation;
    int64_t  next_seq;
    band_history_t history;
    uint32_t event_seq;
    /* session */
    band_state_t state;
    bool     has_session;
    char     session_id[BAND_ID_MAX + 1];
    const char *fault;           /* static string or NULL */
    bool     start_attempted;
    bool     remote_finalized;
    bool     pending_start;
    char     pending_rid[BAND_ID_MAX + 1];
    bool     armed;
    uint32_t armed_at;
    uint32_t chunk_seq;
    /* time base */
    uint32_t now;
    uint32_t anchor_ms;          /* device ms at the last set_time (0 = boot) */
    int64_t  unix_ms_at_anchor;  /* 0 = never set */
    /* battery */
    int      battery_pct;
    bool     charging;
    int      reported_pct;
    bool     reported_charging;
    uint32_t battery_emit_ms;
    int      vbat_mv;                /* last HAL reading (loaded, filtered); 0 = none yet */
    band_lowbat_t lowbat;            /* band_power.c thresholds */
    bool     bat_warn_report;        /* a battery event is due for the low-battery warning (same 60 s limit) */
    bool     bat_warn_haptic;        /* the warning pattern waits for the start pulse to finish */
    bool     lowbat_shutdown;        /* cut-off reached: capture going off (confirmed by state), then System OFF */
    /* audio codec of this boot (hal_audio_codec): hello.codec and every snapshot */
    int      codec;
    /* BLE connection parameters (band_power.c) */
    band_conn_profile_t conn_req;    /* last profile the HAL accepted a request for on this link */
    bool     conn_retry_pending;
    uint32_t conn_retry_at;
    uint32_t link_up_at;
    uint32_t conn_requests;
    /* capture gate (vendored) and peripherals */
    sk_led_t led;
    sk_mic_t mic;
    sk_amp_t amp;
    sk_rec_t rec;
    band_haptic_t haptic;
    /* audio accumulation (one 20 ms chunk) */
    int16_t  audio[BAND_CHUNK_SAMPLES];
    size_t   audio_n;
    int64_t  audio_t0;
    /* BLE pairing window (hal_link_set_pairing): not part of the wire protocol */
    bool     pairing_open;
    uint32_t pairing_opened_at;
    /* power */
    bool     off;
    bool     off_requested;
    bool     off_after_haptic;       /* low-battery power-off: let the pattern finish before System OFF */
    /* diagnostics */
    uint32_t lines_in, lines_dropped, denials, events_dropped, chunks_sent, stop_unconfirmed_ticks;
    bool     led_selftest_ok;
} band_device_t;

int  band_device_init(band_device_t *d, const char *device_id, const char *boot_id, uint32_t now_ms);
void band_device_link_up(band_device_t *d, uint32_t now_ms);
void band_device_link_down(band_device_t *d, uint32_t now_ms);
void band_device_on_line(band_device_t *d, const char *line, size_t len, uint32_t now_ms);
/* A non-blank host line arrived but could not be buffered: answered with one invalid_envelope denial, in its
 * place in the line order, and nothing is consumed (the host may resend it with the same seq). */
void band_device_line_dropped(band_device_t *d, uint32_t now_ms);
void band_device_gesture(band_device_t *d, band_gesture_t g, uint32_t now_ms);
void band_device_tick(band_device_t *d, uint32_t now_ms);

/* Pairing window (docs/protocol.md section 1). _open (re)starts the BAND_PAIR_WINDOW_MS window and plays the
 * pairing pulse; _bonded closes it after a new bond (ack pulse). The tick closes it when it expires, and
 * hold_3s closes it. Neither generates a wire message. */
void band_device_pairing_open(band_device_t *d, uint32_t now_ms);
void band_device_pairing_bonded(band_device_t *d, uint32_t now_ms);

/* Snapshot values exactly as the next event would report them (tests, the twin). */
bool band_device_capture_active(band_device_t *d);
bool band_device_rec_indicator(band_device_t *d);
int64_t band_device_t_ms(const band_device_t *d);

#endif
