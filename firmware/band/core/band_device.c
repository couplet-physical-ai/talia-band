#include "band_device.h"

#include <stdio.h>
#include <string.h>

#include "band_hal.h"
#include "band_json.h"
#include "band_pins.h"

static const char *TAG = "band";

static const char *const ST_STR[BAND_ST__COUNT] = {
    "idle", "armed", "consented", "connecting", "recording", "asking", "stopping", "stopped", "fault", "off",
};

const char *band_state_str(band_state_t s)
{
    return ((unsigned)s < BAND_ST__COUNT) ? ST_STR[s] : "fault";
}

/* Fault codes (bounded, static). */
static const char F_CONNECTION_LOST[] = "connection_lost";
static const char F_INDICATOR_LOST[] = "indicator_lost";
static const char F_INDICATOR_UNAVAILABLE[] = "indicator_unavailable";
static const char F_MIC_UNAVAILABLE[] = "mic_unavailable";
static const char F_MIC_DEAD[] = "mic_dead";
static const char F_STOP_UNCONFIRMED[] = "stop_unconfirmed";

/* ====================================================================== snapshot values */

bool band_device_capture_active(band_device_t *d)
{
    return sk_rec_capturing(&d->rec);   /* the HAL's answer, never a cached intention */
}

bool band_device_rec_indicator(band_device_t *d)
{
    return sk_led_confirmed_on(&d->led);   /* fresh pad readback */
}

int64_t band_device_t_ms(const band_device_t *d)
{
    return (int64_t)(uint32_t)(d->now - d->anchor_ms);
}

static bool at_rest(const band_device_t *d)
{
    return d->state == BAND_ST_IDLE || d->state == BAND_ST_STOPPED;
}

/* ====================================================================== output */

static void send_line(band_device_t *d, bj_writer_t *w)
{
    if (!bj_w_finish(w)) {
        d->events_dropped++;
        hal_log(HAL_LOG_ERROR, TAG, "line buffer overflow: message dropped");
        return;
    }
    w->buf[w->len++] = '\n';   /* bj_w_finish left room for the NUL; reuse it for the newline */
    hal_link_send_line(w->buf, w->len);
}

typedef enum { EX_NONE, EX_KEY, EX_FLAG, EX_ASK } extra_kind_t;

typedef struct {
    extra_kind_t kind;
    band_gesture_t gesture;
    const char *phase;
} extra_t;

static void write_snapshot(band_device_t *d, bj_writer_t *w, const char *kind, const char *request_id, const extra_t *ex)
{
    bool capture = band_device_capture_active(d);
    bool rec = band_device_rec_indicator(d);
    d->event_seq++;
    bj_w_obj_begin(w);
    bj_w_key(w, "contract"); bj_w_str(w, BAND_CONTRACT);
    bj_w_key(w, "device_id"); bj_w_str(w, d->device_id);
    bj_w_key(w, "boot_id"); bj_w_str(w, d->boot_id);
    bj_w_key(w, "connection_id"); bj_w_str(w, d->connection_id);
    bj_w_key(w, "event_seq"); bj_w_int(w, d->event_seq);
    bj_w_key(w, "request_id"); bj_w_str(w, request_id);
    bj_w_key(w, "kind"); bj_w_str(w, kind);
    bj_w_key(w, "state"); bj_w_str(w, band_state_str(d->state));
    bj_w_key(w, "session_id"); bj_w_str(w, d->has_session ? d->session_id : NULL);
    bj_w_key(w, "fault"); bj_w_str(w, d->fault);
    bj_w_key(w, "capture_active"); bj_w_bool(w, capture);
    bj_w_key(w, "rec_indicator"); bj_w_bool(w, rec);
    bj_w_key(w, "playback_active"); bj_w_bool(w, false);
    bj_w_key(w, "local_stop_confirmed"); bj_w_bool(w, !capture);
    bj_w_key(w, "remote_finalized"); bj_w_bool(w, d->remote_finalized);
    bj_w_key(w, "battery_pct"); bj_w_int(w, d->battery_pct);
    bj_w_key(w, "charging"); bj_w_bool(w, d->charging);
    bj_w_key(w, "codec"); bj_w_int(w, d->codec);
    bj_w_key(w, "revision");
    bj_w_obj_begin(w);
    bj_w_key(w, "firmware"); bj_w_str(w, BAND_FW_VERSION);
    bj_w_key(w, "hardware"); bj_w_str(w, BAND_HW_REVISION);
    bj_w_key(w, "upstream"); bj_w_str(w, BAND_UPSTREAM);
    bj_w_obj_end(w);
    bj_w_key(w, "capabilities");
    bj_w_obj_begin(w);
    bj_w_key(w, "recording"); bj_w_bool(w, true);
    bj_w_key(w, "talk_back"); bj_w_bool(w, false);
    bj_w_key(w, "full_duplex"); bj_w_bool(w, false);
    bj_w_key(w, "offline_buffer"); bj_w_bool(w, false);
    bj_w_key(w, "flag"); bj_w_bool(w, true);
    bj_w_key(w, "ask"); bj_w_bool(w, true);
    bj_w_obj_end(w);
    if (ex && ex->kind == EX_KEY) {
        bj_w_key(w, "gesture"); bj_w_str(w, band_gesture_str(ex->gesture));
    } else if (ex && ex->kind == EX_FLAG) {
        bj_w_key(w, "t_ms"); bj_w_int(w, band_device_t_ms(d));
    } else if (ex && ex->kind == EX_ASK) {
        bj_w_key(w, "phase"); bj_w_str(w, ex->phase);
        bj_w_key(w, "t_ms"); bj_w_int(w, band_device_t_ms(d));
    }
    bj_w_obj_end(w);
}

static void emit_event(band_device_t *d, const char *kind, const char *request_id, const extra_t *ex)
{
    char buf[1024];
    bj_writer_t w;
    if (!d->link_up) return;   /* nothing is generated while no link is up */
    bj_w_init(&w, buf, sizeof buf - 1);
    bj_w_obj_begin(&w);
    bj_w_key(&w, "type"); bj_w_str(&w, "event");
    bj_w_key(&w, "event");
    write_snapshot(d, &w, kind, request_id, ex);
    bj_w_obj_end(&w);
    send_line(d, &w);
}

static void emit_accepted(band_device_t *d, const char *request_id)
{
    char buf[1024];
    bj_writer_t w;
    if (!d->link_up) return;
    bj_w_init(&w, buf, sizeof buf - 1);
    bj_w_obj_begin(&w);
    bj_w_key(&w, "type"); bj_w_str(&w, "response");
    bj_w_key(&w, "request_id"); bj_w_str(&w, request_id);
    bj_w_key(&w, "accepted"); bj_w_bool(&w, true);
    bj_w_key(&w, "event");
    write_snapshot(d, &w, "state", request_id, NULL);
    bj_w_obj_end(&w);
    send_line(d, &w);
}

static void emit_denied(band_device_t *d, band_code_t code)
{
    char buf[128];
    bj_writer_t w;
    d->denials++;
    if (!d->link_up) return;
    bj_w_init(&w, buf, sizeof buf - 1);
    bj_w_obj_begin(&w);
    bj_w_key(&w, "type"); bj_w_str(&w, "response");
    bj_w_key(&w, "accepted"); bj_w_bool(&w, false);
    bj_w_key(&w, "code"); bj_w_str(&w, band_code_str(code));
    bj_w_obj_end(&w);
    send_line(d, &w);
}

static void emit_hello(band_device_t *d)
{
    char buf[512];
    bj_writer_t w;
    bj_w_init(&w, buf, sizeof buf - 1);
    bj_w_obj_begin(&w);
    bj_w_key(&w, "type"); bj_w_str(&w, "hello");
    bj_w_key(&w, "contract"); bj_w_str(&w, BAND_CONTRACT);
    bj_w_key(&w, "model"); bj_w_str(&w, BAND_MODEL);
    bj_w_key(&w, "device_id"); bj_w_str(&w, d->device_id);
    bj_w_key(&w, "boot_id"); bj_w_str(&w, d->boot_id);
    bj_w_key(&w, "connection_id"); bj_w_str(&w, d->connection_id);
    bj_w_key(&w, "firmware"); bj_w_str(&w, BAND_FW_VERSION);
    bj_w_key(&w, "hardware"); bj_w_str(&w, BAND_HW_REVISION);
    bj_w_key(&w, "codec"); bj_w_int(&w, d->codec);
    bj_w_key(&w, "battery_pct"); bj_w_int(&w, d->battery_pct);
    bj_w_obj_end(&w);
    send_line(d, &w);
}

/* ====================================================================== capture (through the gate only) */

static void capture_off(band_device_t *d)
{
    d->audio_n = 0;
    if (sk_rec_stop(&d->rec) != SK_REC_OK)
        hal_log(HAL_LOG_WARN, TAG, "capture stop not yet confirmed: REC LED stays on, retrying every tick");
}

static void enter_fault(band_device_t *d, const char *code, const char *request_id)
{
    capture_off(d);
    d->state = BAND_ST_FAULT;
    d->fault = code;
    d->pending_start = false;
    d->armed = false;
    band_haptic_play(&d->haptic, BAND_HAPTIC_ERROR, d->now);
    hal_log(HAL_LOG_ERROR, TAG, "fault %s", code);
    emit_event(d, "state", request_id, NULL);
}

/* ====================================================================== pairing window */

static void pairing_set(band_device_t *d, bool open)
{
    d->pairing_open = open;
    if (hal_link_set_pairing(open) != HAL_OK)
        hal_log(HAL_LOG_ERROR, TAG, "pairing window: HAL refused to %s it", open ? "open" : "close");
    else
        hal_log(HAL_LOG_INFO, TAG, "pairing window %s", open ? "open" : "closed");
}

void band_device_pairing_open(band_device_t *d, uint32_t now_ms)
{
    d->now = now_ms;
    if (d->off) return;
    d->pairing_opened_at = now_ms;
    pairing_set(d, true);
    band_haptic_play(&d->haptic, BAND_HAPTIC_PAIRING, now_ms);
}

void band_device_pairing_bonded(band_device_t *d, uint32_t now_ms)
{
    d->now = now_ms;
    if (!d->pairing_open) return;
    pairing_set(d, false);   /* one bond per gesture */
    band_haptic_play(&d->haptic, BAND_HAPTIC_ACK, now_ms);
}

/* ====================================================================== init / link */

static void copy_id(char *dst, const char *src)
{
    size_t n = strlen(src);
    if (n > BAND_ID_MAX) n = BAND_ID_MAX;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void read_battery(band_device_t *d)
{
    int pct = d->battery_pct;
    bool chg = d->charging;
    if (hal_battery_read(&pct, &chg) == HAL_OK) {
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        d->battery_pct = pct;
        d->charging = chg;
    }
}

int band_device_init(band_device_t *d, const char *device_id, const char *boot_id, uint32_t now_ms)
{
    memset(d, 0, sizeof *d);
    copy_id(d->device_id, device_id);
    copy_id(d->boot_id, boot_id);
    d->now = now_ms;
    d->state = BAND_ST_IDLE;
    d->remote_finalized = true;
    d->next_seq = 1;
    d->codec = hal_audio_codec() == BAND_CODEC_OPUS ? BAND_CODEC_OPUS : BAND_CODEC_PCM16;
    band_lowbat_init(&d->lowbat);
    int rc = sk_led_init(&d->led);
    sk_mic_init(&d->mic);
    sk_amp_init(&d->amp);
    sk_rec_init(&d->rec, &d->led, &d->mic, &d->amp);
    band_haptic_init(&d->haptic);
    pairing_set(d, false);   /* closed at boot: only the gesture opens it */
    /* Boot self-test: the LED must light and read back while nothing is capturing. A failure is logged;
     * every later start is refused by the gate anyway (fault indicator_unavailable). */
    d->led_selftest_ok = (sk_rec_led_selftest(&d->rec) == HAL_OK);
    if (!d->led_selftest_ok) hal_log(HAL_LOG_ERROR, TAG, "REC LED self-test failed: recording will be refused");
    read_battery(d);
    d->reported_pct = d->battery_pct;
    d->reported_charging = d->charging;
    d->battery_emit_ms = now_ms;
    /* Low-battery boot guard: after a cut-off the rested cell recovers a little; booting on that would only cut
     * off again under load. Below BAND_BAT_BOOT_MIN_MV (and not charging) the Band goes straight back to System
     * OFF after one low-battery pattern. Nothing is sent: no host link exists yet. */
    int mv = 0;
    if (hal_battery_read_mv(&mv) == HAL_OK) d->vbat_mv = mv;
    if (!band_lowbat_boot_allowed(d->vbat_mv, d->charging)) {
        hal_log(HAL_LOG_WARN, TAG, "battery %d mV < %d mV at boot: back to System OFF", d->vbat_mv, BAND_BAT_BOOT_MIN_MV);
        d->lowbat.level = BAND_BAT_CUTOFF;
        d->state = BAND_ST_OFF;
        d->off = true;
        d->off_after_haptic = true;
        band_haptic_play(&d->haptic, BAND_HAPTIC_LOW_BATTERY, now_ms);
    }
    return rc;
}

void band_device_link_up(band_device_t *d, uint32_t now_ms)
{
    d->now = now_ms;
    if (d->off || d->link_up) return;
    d->generation++;
    snprintf(d->connection_id, sizeof d->connection_id, "connection-%lu", (unsigned long)d->generation);
    d->next_seq = 1;
    d->link_up = true;
    d->link_up_at = now_ms;
    d->conn_req = BAND_CONN_NONE;        /* a new link starts at the central's parameters */
    d->conn_retry_pending = false;
    read_battery(d);
    d->reported_pct = d->battery_pct;
    d->reported_charging = d->charging;
    d->battery_emit_ms = now_ms;
    emit_hello(d);
}

void band_device_link_down(band_device_t *d, uint32_t now_ms)
{
    d->now = now_ms;
    if (!d->link_up) return;
    d->link_up = false;
    d->conn_req = BAND_CONN_NONE;
    d->conn_retry_pending = false;
    if (d->state == BAND_ST_ARMED) {
        d->state = BAND_ST_IDLE;
        d->armed = false;
    } else if (!at_rest(d) && d->state != BAND_ST_OFF) {
        /* No offline buffering in v0.1: capture off at once, no auto-resume after reconnect. */
        enter_fault(d, F_CONNECTION_LOST, NULL);
    }
}

/* ====================================================================== commands */

/* All state checks run before the first mutation; a denial returns before anything changes. */
static band_code_t dispatch(band_device_t *d, const band_cmd_t *c)
{
    switch (c->op) {
    case BAND_OP_STATUS:
    case BAND_OP_SET_TIME:
    case BAND_OP_HAPTIC:
        if (c->has_session) return BAND_DENY_STALE_SESSION;
        if (c->op == BAND_OP_SET_TIME) {
            d->anchor_ms = d->now;
            d->unix_ms_at_anchor = c->unix_ms;
        } else if (c->op == BAND_OP_HAPTIC) {
            /* A host pattern never cuts the start pulse short: the wearer must feel every start. The command
             * is still accepted (haptics are not visible on the wire). */
            if (!band_haptic_playing(&d->haptic, BAND_HAPTIC_REC_START)) band_haptic_play(&d->haptic, c->haptic, d->now);
        }
        return BAND_OK;
    case BAND_OP_CONSENT:
        if (!c->has_session) return BAND_DENY_INVALID_ID;
        if (d->lowbat_shutdown) return BAND_DENY_INVALID_STATE;   /* powering off: no new session */
        if (!(d->state == BAND_ST_IDLE || d->state == BAND_ST_ARMED || d->state == BAND_ST_STOPPED))
            return BAND_DENY_INVALID_STATE;
        if (band_history_has_session(&d->history, c->session_id)) return BAND_DENY_REPLAYED_SESSION;
        if (d->history.nses >= BAND_MAX_SESSIONS) return BAND_DENY_HISTORY_FULL;
        band_history_add_session(&d->history, c->session_id);
        d->has_session = true;
        memcpy(d->session_id, c->session_id, sizeof d->session_id);
        d->chunk_seq = 0;
        d->start_attempted = false;
        d->remote_finalized = true;
        d->state = BAND_ST_CONSENTED;
        d->fault = NULL;
        d->armed = false;
        return BAND_OK;
    default:
        break;
    }
    if (!c->has_session || !d->has_session || strcmp(c->session_id, d->session_id) != 0) return BAND_DENY_STALE_SESSION;
    switch (c->op) {
    case BAND_OP_START:
        if (d->state != BAND_ST_CONSENTED) return BAND_DENY_CONSENT_REQUIRED;
        if (d->lowbat_shutdown) return BAND_DENY_INVALID_STATE;
        d->state = BAND_ST_CONNECTING;
        d->start_attempted = true;
        d->remote_finalized = false;
        d->pending_start = true;
        memcpy(d->pending_rid, c->request_id, sizeof d->pending_rid);
        return BAND_OK;
    case BAND_OP_STOP:
        switch (d->state) {
        case BAND_ST_CONSENTED: case BAND_ST_CONNECTING: case BAND_ST_RECORDING:
        case BAND_ST_ASKING: case BAND_ST_FAULT: case BAND_ST_STOPPING:
            break;
        default:
            return BAND_DENY_INVALID_STATE;
        }
        capture_off(d);
        d->pending_start = false;
        if (d->start_attempted) {
            d->state = BAND_ST_STOPPING;
        } else {
            d->state = BAND_ST_STOPPED;
            d->remote_finalized = true;
            d->fault = NULL;
        }
        return BAND_OK;
    case BAND_OP_FINALIZED:
        if (d->state != BAND_ST_STOPPING || band_device_capture_active(d)) return BAND_DENY_INVALID_STATE;
        d->state = BAND_ST_STOPPED;
        d->remote_finalized = true;
        d->fault = NULL;
        return BAND_OK;
    default:
        return BAND_DENY_UNSUPPORTED_OPERATION;
    }
}

void band_device_on_line(band_device_t *d, const char *line, size_t len, uint32_t now_ms)
{
    band_cmd_t cmd;
    d->now = now_ms;
    if (!d->link_up || d->off) return;
    /* blank lines (a stray CR/LF) are ignored without a response */
    size_t i = 0;
    while (i < len && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r' || line[i] == '\n')) i++;
    if (i == len) return;
    d->lines_in++;
    band_proto_ctx_t ctx = {d->device_id, d->connection_id, d->next_seq, at_rest(d), &d->history};
    band_code_t code = band_proto_parse(line, len, &ctx, &cmd);
    if (code == BAND_OK) code = dispatch(d, &cmd);
    if (code != BAND_OK) {
        emit_denied(d, code);
        return;
    }
    band_history_add_request(&d->history, cmd.request_id);
    d->next_seq++;
    emit_accepted(d, cmd.request_id);
}

void band_device_line_dropped(band_device_t *d, uint32_t now_ms)
{
    d->now = now_ms;
    if (!d->link_up || d->off) return;
    d->lines_in++;
    d->lines_dropped++;
    emit_denied(d, BAND_DENY_INVALID_ENVELOPE);
}

/* ====================================================================== gestures */

void band_device_gesture(band_device_t *d, band_gesture_t g, uint32_t now_ms)
{
    extra_t key = {EX_KEY, g, NULL};
    extra_t after = {EX_NONE, g, NULL};
    d->now = now_ms;
    if (d->off) return;
    if (d->lowbat_shutdown && g != BAND_G_HOLD_3S) return;   /* powering off; hold 3 s still turns off at once */
    switch (g) {
    case BAND_G_PRESS:
        if (at_rest(d)) {
            d->state = BAND_ST_ARMED;   /* only a request to the host: never starts capture */
            d->armed = true;
            d->armed_at = now_ms;
            band_haptic_play(&d->haptic, BAND_HAPTIC_ACK, now_ms);
        } else if (d->state == BAND_ST_ARMED) {
            d->armed_at = now_ms;
        } else if (d->state == BAND_ST_CONSENTED || d->state == BAND_ST_CONNECTING || d->state == BAND_ST_RECORDING ||
                   d->state == BAND_ST_ASKING) {
            /* local escape: capture off without the host */
            capture_off(d);
            d->pending_start = false;
            if (d->start_attempted) {
                d->state = BAND_ST_STOPPING;
            } else {
                d->state = BAND_ST_STOPPED;
                d->remote_finalized = true;
                d->fault = NULL;
            }
            band_haptic_play(&d->haptic, BAND_HAPTIC_DOUBLE, now_ms);
        }
        break;
    case BAND_G_DOUBLE:
        if (d->state == BAND_ST_RECORDING) {
            after.kind = EX_FLAG;
            band_haptic_play(&d->haptic, BAND_HAPTIC_ACK, now_ms);
        }
        break;
    case BAND_G_HOLD_START:
        if (d->state == BAND_ST_RECORDING) {
            d->state = BAND_ST_ASKING;
            d->audio_n = 0;            /* the session chunk in progress is not continued as ask audio */
            after.kind = EX_ASK;
            after.phase = "start";
        }
        break;
    case BAND_G_HOLD_END:
        if (d->state == BAND_ST_ASKING) {
            d->state = BAND_ST_RECORDING;
            d->audio_n = 0;
            after.kind = EX_ASK;
            after.phase = "end";
        }
        break;
    case BAND_G_HOLD_3S:
        capture_off(d);
        d->pending_start = false;
        d->armed = false;
        if (d->pairing_open) pairing_set(d, false);
        d->state = BAND_ST_OFF;
        emit_event(d, "key", NULL, &key);
        d->link_up = false;
        d->off = true;              /* band_device_tick() powers off on its next call */
        return;
    default:
        return;
    }
    emit_event(d, "key", NULL, &key);
    if (after.kind == EX_FLAG) emit_event(d, "flag", NULL, &after);
    else if (after.kind == EX_ASK) emit_event(d, "ask", NULL, &after);
}

/* ====================================================================== tick */

static void service_audio(band_device_t *d)
{
    int16_t tmp[BAND_CHUNK_SAMPLES];
    const char *stream = d->state == BAND_ST_RECORDING ? "session" : d->state == BAND_ST_ASKING ? "ask" : NULL;
    for (;;) {
        size_t want = BAND_CHUNK_SAMPLES - d->audio_n;
        size_t got = sk_mic_poll(&d->mic, d->now, tmp, want);
        if (got == 0) break;
        if (!stream || !d->link_up) {
            d->audio_n = 0;   /* captured outside recording/asking (stop pending): discarded, never sent */
            continue;
        }
        if (d->audio_n == 0) {
            /* t_ms of this chunk's first sample: samples already buffered in the HAL are older than now */
            d->audio_t0 = band_device_t_ms(d);
        }
        memcpy(d->audio + d->audio_n, tmp, got * sizeof tmp[0]);
        d->audio_n += got;
        if (d->audio_n == BAND_CHUNK_SAMPLES) {
            band_audio_chunk_t c = {stream, d->session_id, ++d->chunk_seq, d->audio_t0, d->audio, BAND_CHUNK_SAMPLES};
            hal_link_send_audio(&c);
            d->chunks_sent++;
            d->audio_n = 0;
        }
    }
}

/* ---------------------------------------------------------------- power (band_power.c) */

/* The cut-off is reached: stop capture through the gate, exactly like a local stop, and refuse anything new.
 * The power-off itself waits in finish_low_battery() until the PDM reports stopped (stop confirmed by state). */
static void begin_low_battery(band_device_t *d)
{
    d->lowbat_shutdown = true;
    hal_log(HAL_LOG_WARN, TAG, "battery %d mV below %d mV: capture off, then System OFF", d->vbat_mv, BAND_BAT_CUTOFF_MV);
    if (d->pairing_open) pairing_set(d, false);
    d->armed = false;
    d->pending_start = false;
    bool active = d->state == BAND_ST_CONSENTED || d->state == BAND_ST_CONNECTING || d->state == BAND_ST_RECORDING ||
                  d->state == BAND_ST_ASKING;
    capture_off(d);
    if (active) {
        if (d->start_attempted) {
            d->state = BAND_ST_STOPPING;
        } else {
            d->state = BAND_ST_STOPPED;
            d->remote_finalized = true;
            d->fault = NULL;
        }
        emit_event(d, "state", NULL, NULL);
    }
}

static void service_low_battery(band_device_t *d)
{
    int mv = 0;
    if (hal_battery_read_mv(&mv) != HAL_OK) return;   /* no reading: hold the current level */
    d->vbat_mv = mv;
    switch (band_lowbat_update(&d->lowbat, mv, d->charging, d->now)) {
    case BAND_BAT_EV_WARN:
        hal_log(HAL_LOG_WARN, TAG, "battery low: %d mV", mv);
        d->bat_warn_report = true;
        d->bat_warn_haptic = true;
        break;
    case BAND_BAT_EV_CLEAR:
        d->bat_warn_haptic = false;
        break;
    case BAND_BAT_EV_CUTOFF:
        d->bat_warn_haptic = false;
        begin_low_battery(d);
        break;
    default:
        break;
    }
    /* the start pulse is never cut short, by a host or by this warning */
    if (d->bat_warn_haptic && !band_haptic_playing(&d->haptic, BAND_HAPTIC_REC_START)) {
        d->bat_warn_haptic = false;
        band_haptic_play(&d->haptic, BAND_HAPTIC_LOW_BATTERY, d->now);
    }
}

/* Power off only once capture is confirmed off: an unconfirmed stop keeps the Band on, the REC LED lit and the
 * existing stop retries / stop_unconfirmed fault running; the DW01 cell protection is the backstop below that.
 * The last event reports state "off" (as hold 3 s does), then the low-battery pattern, then System OFF. */
static void finish_low_battery(band_device_t *d)
{
    if (!d->lowbat_shutdown || d->off) return;
    if (band_device_capture_active(d) || d->rec.stop_requested) return;
    d->state = BAND_ST_OFF;
    emit_event(d, "state", NULL, NULL);
    d->link_up = false;
    d->off = true;
    d->off_after_haptic = true;
    band_haptic_play(&d->haptic, BAND_HAPTIC_LOW_BATTERY, d->now);
}

static bool session_active(band_device_t *d)
{
    switch (d->state) {
    case BAND_ST_ARMED: case BAND_ST_CONSENTED: case BAND_ST_CONNECTING: case BAND_ST_RECORDING: case BAND_ST_ASKING:
        return true;
    default:
        return d->rec.stop_requested || band_device_capture_active(d);
    }
}

static void service_conn(band_device_t *d)
{
    band_conn_profile_t want = band_conn_select(d->link_up, d->now - d->link_up_at, session_active(d));
    band_conn_params_t p;
    if (want == BAND_CONN_NONE || want == d->conn_req) return;
    if (d->conn_retry_pending && (int32_t)(d->now - d->conn_retry_at) < 0) return;
    if (!band_conn_params(want, d->codec, &p)) return;
    if (hal_link_set_conn_params(&p) == HAL_OK) {
        d->conn_req = want;
        d->conn_retry_pending = false;
        d->conn_requests++;
        hal_log(HAL_LOG_INFO, TAG, "connection parameters: %s (%u-%u x 1.25 ms, latency %u, timeout %u0 ms)",
                band_conn_profile_str(want), p.min_interval, p.max_interval, p.latency, p.timeout);
    } else {
        d->conn_retry_pending = true;
        d->conn_retry_at = d->now + BAND_CONN_RETRY_MS;
    }
}

void band_device_tick(band_device_t *d, uint32_t now_ms)
{
    d->now = now_ms;
    band_haptic_tick(&d->haptic, now_ms);
    if (d->off) {
        if (d->off_after_haptic && band_haptic_busy(&d->haptic)) return;   /* low battery: pattern first */
        if (!d->off_requested) {
            hal_wake_gpio_t wake = {BAND_PIN_BUTTON, 0};
            d->off_requested = true;
            band_haptic_tick(&d->haptic, now_ms);
            if (hal_sleep_off(&wake, 1) != HAL_OK) {
                d->off_requested = false;   /* refused: stay off-state, retry next tick */
            }
        }
        return;
    }
    read_battery(d);
    service_low_battery(d);

    /* 0. the pairing window expires */
    if (d->pairing_open && now_ms - d->pairing_opened_at >= BAND_PAIR_WINDOW_MS) pairing_set(d, false);

    /* 1. the capture gate, every tick: LED re-driven or capture stopped; pending stops retried */
    bool stop_was_pending = d->rec.stop_requested;
    if (sk_rec_enforce(&d->rec)) {
        if (d->state == BAND_ST_RECORDING || d->state == BAND_ST_ASKING || d->state == BAND_ST_CONNECTING)
            enter_fault(d, F_INDICATOR_LOST, NULL);
        else
            emit_event(d, "state", NULL, NULL);
    } else if (stop_was_pending && !d->rec.stop_requested) {
        d->stop_unconfirmed_ticks = 0;
        emit_event(d, "state", NULL, NULL);   /* capture off now confirmed */
    } else if (d->rec.stop_requested) {
        if (++d->stop_unconfirmed_ticks == BAND_STOP_RETRY_LIMIT && d->state != BAND_ST_FAULT) {
            /* stays in fault with the LED on until the PDM confirms stopped */
            d->state = BAND_ST_FAULT;
            d->fault = F_STOP_UNCONFIRMED;
            emit_event(d, "state", NULL, NULL);
        }
    }

    /* 2. audio and dead-mic detection while capturing */
    if (band_device_capture_active(d)) {
        service_audio(d);
        if (d->mic.dead && (d->state == BAND_ST_RECORDING || d->state == BAND_ST_ASKING))
            enter_fault(d, F_MIC_DEAD, NULL);
    }

    /* 3. pending start: LED on and read back, then the mic (sk_rec_start) */
    if (d->state == BAND_ST_CONNECTING && d->pending_start) {
        char rid[BAND_ID_MAX + 1];
        memcpy(rid, d->pending_rid, sizeof rid);
        d->pending_start = false;
        int rc = sk_rec_start(&d->rec, now_ms);
        if (rc == SK_REC_OK && band_device_rec_indicator(d)) {
            d->state = BAND_ST_RECORDING;
            d->audio_n = 0;
            band_haptic_play(&d->haptic, BAND_HAPTIC_REC_START, now_ms);   /* felt on every start */
            emit_event(d, "state", rid, NULL);
        } else {
            enter_fault(d, rc == SK_REC_ERR_LED || rc == SK_REC_OK ? F_INDICATOR_UNAVAILABLE : F_MIC_UNAVAILABLE, rid);
        }
    }

    /* 4. armed times out */
    if (d->state == BAND_ST_ARMED && d->armed && now_ms - d->armed_at >= BAND_ARM_TIMEOUT_MS) {
        d->state = BAND_ST_IDLE;
        d->armed = false;
        emit_event(d, "state", NULL, NULL);
    }

    /* 5. battery: on change or a low-battery warning, at most once per minute; a charging edge immediately */
    if (d->link_up && (d->battery_pct != d->reported_pct || d->charging != d->reported_charging || d->bat_warn_report)) {
        if (d->charging != d->reported_charging || now_ms - d->battery_emit_ms >= BAND_BATTERY_MIN_INTERVAL_MS) {
            d->reported_pct = d->battery_pct;
            d->reported_charging = d->charging;
            d->battery_emit_ms = now_ms;
            d->bat_warn_report = false;
            emit_event(d, "battery", NULL, NULL);
        }
    }

    /* 6. low-battery power-off once capture is confirmed off */
    finish_low_battery(d);

    /* 7. BLE connection parameters for what the link is doing now */
    service_conn(d);
}
