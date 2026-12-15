/*
 * test_main.c - TALIA Band core host tests: JSON, protocol validation, key gestures, haptics, battery,
 * BLE audio framing, the capture gate under fault injection, and a replay of every
 * protocol/fixtures (every .jsonl) with the safety invariants checked after every tick.
 *
 *   test_band <fixtures-dir> [test-name]
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "band_audio.h"
#include "band_battery.h"
#include "band_codec.h"
#include "band_device.h"
#include "band_json.h"
#include "band_key.h"
#include "band_link.h"
#include "band_pins.h"
#include "band_power.h"
#include "band_proto.h"
#include "hal_host.h"
#include "opus.h"

static int g_checks, g_failures;
static const char *g_test;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        g_checks++;                                                                                  \
        if (!(cond)) {                                                                               \
            g_failures++;                                                                            \
            fprintf(stderr, "FAIL %s:%d [%s]: %s\n", __FILE__, __LINE__, g_test, #cond);             \
        }                                                                                            \
    } while (0)

static band_device_t g_dev;
static bj_doc_t g_da, g_db;
static uint32_t g_now;
static int g_ticks;

/* ====================================================================== invariants */

static void check_line_invariants(const char *line)
{
    CHECK(strlen(line) < BAND_MAX_LINE);
    CHECK(bj_parse(&g_da, line, strlen(line)) == 0);
    int ev = bj_get(&g_da, 0, "event");
    if (ev >= 0) {
        int cap = bj_get(&g_da, ev, "capture_active");
        int rec = bj_get(&g_da, ev, "rec_indicator");
        int st = bj_get(&g_da, ev, "state");
        CHECK(cap >= 0 && rec >= 0 && st >= 0);
        if (g_da.tok[cap].type == BJ_TRUE) CHECK(g_da.tok[rec].type == BJ_TRUE);
        if (bj_is_str(&g_da, st, "recording") || bj_is_str(&g_da, st, "asking")) CHECK(g_da.tok[cap].type == BJ_TRUE);
        CHECK(g_da.tok[bj_get(&g_da, ev, "playback_active")].type == BJ_FALSE);
    }
}

/* Checked after every tick of every test. */
static void check_invariants(band_device_t *d)
{
    bool cap = band_device_capture_active(d);
    bool rec = band_device_rec_indicator(d);
    /* physical: the PDM never runs with the REC LED pad low */
    if (hal_host_pdm_is_running()) CHECK(hal_host_pad(BAND_PIN_REC_LED) == 1);
    if (cap) CHECK(rec);
    if (d->state == BAND_ST_RECORDING || d->state == BAND_ST_ASKING) CHECK(cap);
    if (cap) CHECK(d->state == BAND_ST_RECORDING || d->state == BAND_ST_ASKING || d->rec.stop_requested);
    if (!band_haptic_busy(&d->haptic)) CHECK(hal_host_pad(BAND_PIN_MOTOR) == 0);
    CHECK(hal_host_audio_violations() == 0);
}

static void tick(void)
{
    hal_host_set_time(g_now);
    band_device_tick(&g_dev, g_now);
    g_ticks++;
    check_invariants(&g_dev);
}

static void advance(uint32_t ms)
{
    uint32_t end = g_now + ms;
    while (g_now + BAND_TICK_MS <= end) {
        g_now += BAND_TICK_MS;
        tick();
    }
    g_now = end;
    hal_host_set_time(g_now);
}

static void boot(const char *device_id, const char *boot_id, int pct, bool charging)
{
    hal_host_reset();
    hal_host_set_battery(pct, charging);
    g_now = 0;
    hal_host_set_time(0);
    band_device_init(&g_dev, device_id, boot_id, 0);
    check_invariants(&g_dev);
}

static void send_line_str(const char *line)
{
    hal_host_set_time(g_now);
    band_device_on_line(&g_dev, line, strlen(line), g_now);
    tick();
}

/* Sends a command with the device's own connection id and next seq. Returns the reply line index. */
static size_t cmd(const char *op, const char *session, const char *body, const char *rid)
{
    char line[1024];
    char ses[80];
    if (session) snprintf(ses, sizeof ses, "\"%s\"", session);
    else snprintf(ses, sizeof ses, "null");
    snprintf(line, sizeof line,
             "{\"type\":\"command\",\"command\":{\"contract\":\"talia-band/0.1\",\"device_id\":\"%s\","
             "\"connection_id\":\"%s\",\"request_id\":\"%s\",\"seq\":%lld,\"session_id\":%s,\"op\":\"%s\",\"body\":%s}}",
             g_dev.device_id, g_dev.connection_id, rid, (long long)g_dev.next_seq, ses, op, body ? body : "{}");
    size_t before = hal_host_nlines();
    send_line_str(line);
    return before;
}

static const char *reply_code(size_t idx)
{
    static char code[64];
    const char *l = hal_host_line(idx);
    if (!l || bj_parse(&g_da, l, strlen(l)) != 0) return "?";
    int c = bj_get(&g_da, 0, "code");
    if (c < 0) return bj_get(&g_da, 0, "accepted") >= 0 ? "accepted" : "?";
    snprintf(code, sizeof code, "%s", bj_str(&g_da, c, NULL));
    return code;
}

static const char *CONSENT = "{\"recording\":true,\"talk_back\":false,\"destination\":\"transcription-backend\",\"retention\":\"transcription-backend-default\"}";

static int g_rid;
static const char *next_rid(void)
{
    static char b[32];
    snprintf(b, sizeof b, "request-%d", ++g_rid);
    return b;
}

static void start_session(const char *session)
{
    CHECK(strcmp(reply_code(cmd("consent", session, CONSENT, next_rid())), "accepted") == 0);
    CHECK(strcmp(reply_code(cmd("start", session, NULL, next_rid())), "accepted") == 0);
    CHECK(g_dev.state == BAND_ST_RECORDING);
}

static void connected_boot(void)
{
    boot("band-3f9a1c", "boot-1", 82, false);
    g_rid = 0;
    band_device_link_up(&g_dev, g_now);
    tick();
    hal_host_clear_lines();
}

/* ====================================================================== JSON */

static void test_json_reader(void)
{
    const char *ok = "{\"a\":[1,-2,3.5,1e3,true,false,null,\"x\\u00e9\\n\"],\"b\":{\"c\":\"\\ud83d\\ude00\"}}";
    CHECK(bj_parse(&g_da, ok, strlen(ok)) == 0);
    int a = bj_get(&g_da, 0, "a");
    CHECK(a > 0 && g_da.tok[a].count == 8);
    int e = g_da.tok[a].first;
    CHECK(g_da.tok[e].type == BJ_INT && g_da.tok[e].ival == 1);
    e = g_da.tok[e].next;
    CHECK(g_da.tok[e].type == BJ_INT && g_da.tok[e].ival == -2);
    e = g_da.tok[e].next;
    CHECK(g_da.tok[e].type == BJ_NUM);
    e = g_da.tok[e].next;
    CHECK(g_da.tok[e].type == BJ_NUM);   /* 1e3 is not an integer for the protocol */
    CHECK(bj_parse(&g_da, "\"\\u00e9\"", 8) == 0 && bj_is_str(&g_da, 0, "\xc3\xa9"));
    CHECK(bj_parse(&g_da, "9223372036854775807", 19) == 0 && g_da.tok[0].type == BJ_INT);
    CHECK(bj_parse(&g_da, "9223372036854775808", 19) == 0 && g_da.tok[0].type == BJ_NUM);
    CHECK(bj_parse(&g_da, "-9223372036854775808", 20) == 0 && g_da.tok[0].type == BJ_INT);

    const char *bad[] = {
        "", "{", "{\"a\":1,}", "{\"a\":1,\"a\":2}", "[1 2]", "{\"a\":01}", "NaN", "Infinity", "-", "1.", "1e",
        "\"\x01\"", "\"\\x\"", "\"\xff\"", "\"\xc0\xaf\"", "\"\xed\xa0\x80\"", "{} x", "tru", "{\"a\":nul}", "'a'",
        "\"abc", "[", "{\"a\" 1}",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int rc = bj_parse(&g_da, bad[i], strlen(bad[i]));
        if (rc == 0) fprintf(stderr, "  accepted bad JSON #%zu\n", i);
        CHECK(rc != 0);
    }
    char deep[200];
    size_t n = 0;
    for (int i = 0; i < BAND_MAX_JSON_DEPTH; i++) deep[n++] = '[';
    for (int i = 0; i < BAND_MAX_JSON_DEPTH; i++) deep[n++] = ']';
    CHECK(bj_parse(&g_da, deep, n) == 0);
    n = 0;
    for (int i = 0; i <= BAND_MAX_JSON_DEPTH; i++) deep[n++] = '[';
    for (int i = 0; i <= BAND_MAX_JSON_DEPTH; i++) deep[n++] = ']';
    CHECK(bj_parse(&g_da, deep, n) != 0);
    /* unordered object equality */
    CHECK(bj_parse(&g_da, "{\"a\":1,\"b\":[1,2]}", 17) == 0);
    CHECK(bj_parse(&g_db, "{\"b\":[1,2],\"a\":1}", 17) == 0);
    CHECK(bj_equal(&g_da, 0, &g_db, 0));
    CHECK(bj_parse(&g_db, "{\"b\":[2,1],\"a\":1}", 17) == 0);
    CHECK(!bj_equal(&g_da, 0, &g_db, 0));
    CHECK(bj_parse(&g_db, "{\"a\":1}", 7) == 0);
    CHECK(!bj_equal(&g_da, 0, &g_db, 0));
}

static void test_json_writer(void)
{
    char buf[128];
    bj_writer_t w;
    bj_w_init(&w, buf, sizeof buf);
    bj_w_obj_begin(&w);
    bj_w_key(&w, "s"); bj_w_str(&w, "a\"b\\c\n\x01");
    bj_w_key(&w, "n"); bj_w_int(&w, -9007199254740991LL);
    bj_w_key(&w, "z"); bj_w_null(&w);
    bj_w_key(&w, "o"); bj_w_obj_begin(&w); bj_w_key(&w, "t"); bj_w_bool(&w, true); bj_w_obj_end(&w);
    bj_w_key(&w, "a"); bj_w_arr_begin(&w); bj_w_int(&w, 0); bj_w_int(&w, 7); bj_w_arr_end(&w);
    bj_w_obj_end(&w);
    CHECK(bj_w_finish(&w));
    CHECK(strcmp(buf, "{\"s\":\"a\\\"b\\\\c\\n\\u0001\",\"n\":-9007199254740991,\"z\":null,\"o\":{\"t\":true},\"a\":[0,7]}") == 0);
    CHECK(bj_parse(&g_da, buf, strlen(buf)) == 0);
    bj_w_init(&w, buf, 8);
    bj_w_str(&w, "too long for eight bytes");
    CHECK(!bj_w_finish(&w) && buf[0] == '\0');
}

/* ====================================================================== protocol */

static void test_ids(void)
{
    CHECK(band_is_id("a", 1));
    CHECK(band_is_id("request-1", 9));
    CHECK(!band_is_id("", 0));
    CHECK(!band_is_id("1abc", 4));
    CHECK(!band_is_id("Abc", 3));
    CHECK(!band_is_id("a_b", 3));
    char id[70];
    memset(id, 'a', sizeof id);
    CHECK(band_is_id(id, 64));
    CHECK(!band_is_id(id, 65));
    CHECK(strcmp(band_code_str(BAND_DENY_STALE_SEQUENCE), "stale_sequence") == 0);
}

static void test_history_full(void)
{
    connected_boot();
    /* fill the history to the stop reserve with status while a session is consented */
    CHECK(strcmp(reply_code(cmd("consent", "session-1", CONSENT, next_rid())), "accepted") == 0);
    CHECK(strcmp(reply_code(cmd("start", "session-1", NULL, next_rid())), "accepted") == 0);
    while (g_dev.history.nreq < BAND_MAX_REQUESTS - 1) {
        hal_host_clear_lines();
        CHECK(strcmp(reply_code(cmd("status", NULL, NULL, next_rid())), "accepted") == 0);
    }
    hal_host_clear_lines();
    CHECK(strcmp(reply_code(cmd("status", NULL, NULL, next_rid())), "history_full") == 0);
    CHECK(strcmp(reply_code(cmd("haptic", NULL, "{\"pattern\":\"ack\"}", next_rid())), "history_full") == 0);
    /* the reserved slot: a stop is still accepted and turns capture off */
    CHECK(strcmp(reply_code(cmd("stop", "session-1", NULL, next_rid())), "accepted") == 0);
    CHECK(!band_device_capture_active(&g_dev));
    CHECK(g_dev.state == BAND_ST_STOPPING);
    CHECK(strcmp(reply_code(cmd("status", NULL, NULL, next_rid())), "history_full") == 0);
}

static void test_bad_lines(void)
{
    connected_boot();
    size_t i = hal_host_nlines();
    send_line_str("");
    send_line_str("\r");
    CHECK(hal_host_nlines() == i);   /* blank lines: no response */
    send_line_str("{\"type\":\"command\",\"command\":{\"contract\":\"talia-band/0.1\",\"contract\":\"x\"}}");
    CHECK(strcmp(reply_code(i), "invalid_envelope") == 0);
    char big[1200];
    memset(big, ' ', sizeof big);
    memcpy(big, "{\"type\":\"command\"", 17);
    big[sizeof big - 2] = '}';
    big[sizeof big - 1] = '\0';
    send_line_str(big);
    CHECK(strcmp(reply_code(i + 1), "invalid_envelope") == 0);
    /* seq 1.0 is not an integer */
    char line[512];
    snprintf(line, sizeof line,
             "{\"type\":\"command\",\"command\":{\"contract\":\"talia-band/0.1\",\"device_id\":\"band-3f9a1c\","
             "\"connection_id\":\"connection-1\",\"request_id\":\"request-1\",\"seq\":1.0,\"session_id\":null,"
             "\"op\":\"status\",\"body\":{}}}");
    send_line_str(line);
    CHECK(strcmp(reply_code(i + 2), "stale_sequence") == 0);
    CHECK(g_dev.next_seq == 1 && g_dev.history.nreq == 0 && g_dev.event_seq == 0);
}

/* ====================================================================== key */

typedef struct {
    band_key_t k;
    band_gesture_t got[32];
    int n;
    uint32_t t;
} keysim_t;

static void key_run(keysim_t *s, bool pressed, uint32_t ms)
{
    uint32_t end = s->t + ms;
    while (s->t < end) {
        s->t += BAND_TICK_MS;
        band_gesture_t g[4];
        int n = band_key_update(&s->k, pressed, s->t, g, 4);
        for (int i = 0; i < n && s->n < 32; i++) s->got[s->n++] = g[i];
    }
}

static void key_init(keysim_t *s)
{
    memset(s, 0, sizeof *s);
    band_key_init(&s->k);
    band_key_update(&s->k, false, 0, NULL, 0);
}

static void test_key(void)
{
    keysim_t s;
    key_init(&s);
    key_run(&s, true, 100);
    key_run(&s, false, 500);
    CHECK(s.n == 1 && s.got[0] == BAND_G_PRESS);

    key_init(&s);
    key_run(&s, true, 100);
    key_run(&s, false, 150);
    key_run(&s, true, 100);
    key_run(&s, false, 500);
    CHECK(s.n == 1 && s.got[0] == BAND_G_DOUBLE);

    key_init(&s);   /* second press too late: two presses */
    key_run(&s, true, 100);
    key_run(&s, false, 450);
    key_run(&s, true, 100);
    key_run(&s, false, 500);
    CHECK(s.n == 2 && s.got[0] == BAND_G_PRESS && s.got[1] == BAND_G_PRESS);

    key_init(&s);
    key_run(&s, true, 1000);
    CHECK(s.n == 1 && s.got[0] == BAND_G_HOLD_START);
    key_run(&s, false, 500);
    CHECK(s.n == 2 && s.got[1] == BAND_G_HOLD_END);

    key_init(&s);
    key_run(&s, true, 3100);
    CHECK(s.n == 2 && s.got[0] == BAND_G_HOLD_START && s.got[1] == BAND_G_HOLD_3S);
    key_run(&s, false, 500);
    CHECK(s.n == 2);   /* no hold_end after hold_3s: the system is going off */

    key_init(&s);   /* bounce shorter than the debounce is ignored */
    for (int i = 0; i < 5; i++) {
        key_run(&s, true, 10);
        key_run(&s, false, 10);
    }
    key_run(&s, false, 500);
    CHECK(s.n == 0);

    key_init(&s);   /* click, then press-and-hold: the click is not lost */
    key_run(&s, true, 100);
    key_run(&s, false, 150);
    key_run(&s, true, 800);
    CHECK(s.n == 2 && s.got[0] == BAND_G_PRESS && s.got[1] == BAND_G_HOLD_START);

    key_init(&s);   /* held at boot: ignored until released */
    memset(&s.k, 0, sizeof s.k);
    band_key_update(&s.k, true, 0, NULL, 0);
    key_run(&s, true, 4000);
    key_run(&s, false, 500);
    CHECK(s.n == 0);
    CHECK(strcmp(band_gesture_str(BAND_G_HOLD_3S), "hold_3s") == 0);
}

/* ====================================================================== haptics, battery, BLE framing */

static void test_haptic(void)
{
    boot("band-3f9a1c", "boot-1", 82, false);
    band_haptic_play(&g_dev.haptic, BAND_HAPTIC_DOUBLE, g_now);
    CHECK(hal_host_pad(BAND_PIN_MOTOR) == 1);
    uint32_t on_ms = 0;
    for (int i = 0; i < 100; i++) {
        advance(BAND_TICK_MS);
        if (hal_host_pad(BAND_PIN_MOTOR)) on_ms += BAND_TICK_MS;
    }
    CHECK(hal_host_pad(BAND_PIN_MOTOR) == 0);
    CHECK(!band_haptic_busy(&g_dev.haptic));
    CHECK(on_ms >= 100 && on_ms <= 130);
    for (int p = 0; p < BAND_HAPTIC__COUNT; p++) CHECK(band_haptic_duration((band_haptic_pattern_t)p) > 0);
}

/* Patterns started back to back never chain into one continuous motor run (sim/firmware found a host repeating
 * "haptic" every 50 ms kept the motor on for as long as it kept sending, and a fault right after the start pulse
 * ran the motor for 540 ms). */
static void test_haptic_restart(void)
{
    boot("band-3f9a1c", "boot-1", 82, false);
    uint32_t run = 0, longest = 0;
    for (int i = 0; i < 200; i++) {
        if (i % 5 == 0) band_haptic_play(&g_dev.haptic, BAND_HAPTIC_ACK, g_now);   /* every 50 ms */
        advance(BAND_TICK_MS);
        run = hal_host_pad(BAND_PIN_MOTOR) ? run + BAND_TICK_MS : 0;
        if (run > longest) longest = run;
    }
    CHECK(longest <= BAND_HAPTIC_MAX_ON_MS);
    /* a fault 390 ms into the start pulse: the error pattern follows after an off gap */
    advance(1000);
    band_haptic_play(&g_dev.haptic, BAND_HAPTIC_REC_START, g_now);
    advance(390);
    CHECK(hal_host_pad(BAND_PIN_MOTOR) == 1);
    band_haptic_play(&g_dev.haptic, BAND_HAPTIC_ERROR, g_now);
    CHECK(hal_host_pad(BAND_PIN_MOTOR) == 0 && band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_ERROR));
    advance(BAND_HAPTIC_GAP_MS - BAND_TICK_MS);
    CHECK(hal_host_pad(BAND_PIN_MOTOR) == 0);
    advance(2 * BAND_TICK_MS);
    CHECK(hal_host_pad(BAND_PIN_MOTOR) == 1);
    uint32_t on_ms = 0;
    for (int i = 0; i < 100; i++) {
        advance(BAND_TICK_MS);
        if (hal_host_pad(BAND_PIN_MOTOR)) on_ms += BAND_TICK_MS;
    }
    CHECK(on_ms >= 420 && on_ms <= 470);   /* the error pattern in full: 3 x 150 ms */
    CHECK(!band_haptic_busy(&g_dev.haptic) && hal_host_pad(BAND_PIN_MOTOR) == 0);
}

/* Every accepted start that reaches recording plays the local rec_start pulse; a refused start does not, and a
 * host "haptic" command cannot cut the pulse short. */
static void test_start_haptic(void)
{
    CHECK(band_haptic_duration(BAND_HAPTIC_REC_START) != band_haptic_duration(BAND_HAPTIC_ACK));
    for (int p = 0; p < BAND_HAPTIC_REC_START; p++)
        CHECK(band_haptic_duration((band_haptic_pattern_t)p) != band_haptic_duration(BAND_HAPTIC_REC_START));

    connected_boot();
    CHECK(strcmp(reply_code(cmd("consent", "session-1", CONSENT, next_rid())), "accepted") == 0);
    CHECK(!band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_REC_START));
    uint32_t played = g_dev.haptic.played;
    CHECK(strcmp(reply_code(cmd("start", "session-1", NULL, next_rid())), "accepted") == 0);
    CHECK(g_dev.state == BAND_ST_RECORDING && hal_host_pad(BAND_PIN_REC_LED) == 1);
    CHECK(g_dev.haptic.played == played + 1);
    CHECK(band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_REC_START) && hal_host_pad(BAND_PIN_MOTOR) == 1);
    /* the host asks for another pattern straight away: accepted, but the start pulse keeps playing */
    CHECK(strcmp(reply_code(cmd("haptic", NULL, "{\"pattern\":\"ack\"}", next_rid())), "accepted") == 0);
    CHECK(band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_REC_START));
    uint32_t on_ms = 0;
    for (int i = 0; i < 150; i++) {
        advance(BAND_TICK_MS);
        if (hal_host_pad(BAND_PIN_MOTOR)) on_ms += BAND_TICK_MS;
    }
    CHECK(!band_haptic_busy(&g_dev.haptic) && hal_host_pad(BAND_PIN_MOTOR) == 0);
    CHECK(on_ms >= 760 && on_ms <= 820);   /* 2 x 400 ms (one tick already elapsed in cmd) */
    /* once it has finished, host patterns play again */
    CHECK(strcmp(reply_code(cmd("haptic", NULL, "{\"pattern\":\"ack\"}", next_rid())), "accepted") == 0);
    CHECK(band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_ACK));
    /* rec_start and pairing are not host patterns */
    CHECK(strcmp(reply_code(cmd("haptic", NULL, "{\"pattern\":\"rec_start\"}", next_rid())), "invalid_body") == 0);
    CHECK(strcmp(reply_code(cmd("haptic", NULL, "{\"pattern\":\"pairing\"}", next_rid())), "invalid_body") == 0);

    /* a start the gate refuses (REC LED cannot light) gives the error pattern, never rec_start */
    connected_boot();
    hal_host_led_stuck_low(true);
    CHECK(strcmp(reply_code(cmd("consent", "session-1", CONSENT, next_rid())), "accepted") == 0);
    cmd("start", "session-1", NULL, next_rid());
    CHECK(g_dev.state == BAND_ST_FAULT && !hal_host_pdm_is_running());
    CHECK(band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_ERROR));
}

static void test_battery(void)
{
    CHECK(band_battery_pct(4250) == 100);
    CHECK(band_battery_pct(3000) == 0);
    CHECK(band_battery_pct(BAND_BAT_CUTOFF_MV) == 0 && band_battery_pct(BAND_BAT_CUTOFF_MV + 40) > 0);
    CHECK(band_battery_pct(BAND_BAT_WARN_MV) >= 2 && band_battery_pct(BAND_BAT_WARN_MV) <= 5);
    int last = 101;
    for (int mv = 4200; mv >= 3200; mv -= 10) {
        int p = band_battery_pct(mv);
        CHECK(p <= last);
        last = p;
    }
    CHECK(band_battery_vbat_mv(1394) >= 4120 && band_battery_vbat_mv(1394) <= 4130);
    CHECK(band_battery_filter(0, 3900) == 3900);
    CHECK(band_battery_filter(3900, 3980) == 3910);
}

typedef struct {
    int n;
    size_t total;
    uint8_t hdr[8][3];
    size_t len[8];
    bool fail;        /* fail every call once fail_after calls have succeeded */
    int fail_after;
} pk_t;

static int pk_notify(void *ctx, const uint8_t *data, size_t len)
{
    pk_t *p = ctx;
    if (p->fail && p->n >= p->fail_after) return -5;
    if (p->n < 8) {
        memcpy(p->hdr[p->n], data, 3);
        p->len[p->n] = len;
    }
    p->n++;
    p->total += len - 3;
    return 0;
}

static void test_ble_framing(void)
{
    int16_t pcm[BAND_CHUNK_SAMPLES];
    uint8_t bytes[BAND_CHUNK_SAMPLES * 2];
    for (int i = 0; i < BAND_CHUNK_SAMPLES; i++) pcm[i] = (int16_t)(i * 100 - 16000);
    band_audio_pcm16le(pcm, BAND_CHUNK_SAMPLES, bytes);
    CHECK(bytes[0] == (uint8_t)((uint16_t)pcm[0] & 0xFF) && bytes[1] == (uint8_t)((uint16_t)pcm[0] >> 8));
    pk_t p = {0};
    uint16_t idx = 0xFFFF;
    int n = band_audio_ble_packetize(bytes, sizeof bytes, 244, &idx, pk_notify, &p);
    CHECK(n == 3 && p.n == 3 && p.total == 640);
    CHECK(p.len[0] == 243 && p.len[1] == 243 && p.len[2] == 640 - 2 * 240 + 3);   /* whole samples: 240 + 240 + 160 */
    for (int k = 0; k < 3; k++) CHECK((p.len[k] - 3) % 2 == 0);
    CHECK(p.hdr[0][0] == 0xFF && p.hdr[0][1] == 0xFF && p.hdr[0][2] == 0);   /* packet index wraps */
    CHECK(p.hdr[1][0] == 0x00 && p.hdr[1][1] == 0x00 && p.hdr[1][2] == 1);
    CHECK(idx == 2);

    /* loss is always a gap: a failed notification still uses up every index of its payload */
    CHECK(band_audio_ble_count(640, 244) == 3 && band_audio_ble_count(79, 244) == 1 && band_audio_ble_count(79, 20) == 5);
    CHECK(band_audio_ble_count(79, 3) == 0 && band_audio_ble_count(0, 244) == 0);
    pk_t f = {.fail = true, .fail_after = 1};
    idx = 100;
    CHECK(band_audio_ble_packetize(bytes, 79, 20, &idx, pk_notify, &f) < 0);   /* pre-MTU: 5 fragments, the 2nd fails */
    CHECK(f.n == 1 && idx == 105);
    f = (pk_t){.fail = true, .fail_after = 0};
    idx = 0xFFFF;
    CHECK(band_audio_ble_packetize(bytes, 79, 244, &idx, pk_notify, &f) < 0);  /* one notification, it fails */
    CHECK(f.n == 0 && idx == 0);
    /* a packet dropped from the queue (queue overflow) skips its indices */
    idx = 7;
    band_audio_ble_skip(79, 244, &idx);
    CHECK(idx == 8);
    band_audio_ble_skip(79, 20, &idx);
    CHECK(idx == 13);
    /* the next delivered packet carries the index after the gap */
    p = (pk_t){0};
    CHECK(band_audio_ble_packetize(bytes, 79, 244, &idx, pk_notify, &p) == 1);
    CHECK(p.hdr[0][0] == 13 && p.hdr[0][2] == 0 && idx == 14);
}

/* ====================================================================== capture gate under faults */

static void test_session_audio(void)
{
    connected_boot();
    cmd("set_time", NULL, "{\"unix_ms\":1765237000000}", next_rid());
    start_session("session-1");
    CHECK(hal_host_pad(BAND_PIN_REC_LED) == 1 && hal_host_pdm_is_running());
    advance(1000);
    uint32_t c = hal_host_audio_chunks();
    CHECK(c >= 48 && c <= 50);
    CHECK(strcmp(hal_host_last_stream(), "session") == 0 && strcmp(hal_host_last_session(), "session-1") == 0);
    CHECK(hal_host_last_chunk()->chunk_seq == c && hal_host_last_chunk()->samples == BAND_CHUNK_SAMPLES);
    band_device_gesture(&g_dev, BAND_G_HOLD_START, g_now);
    advance(200);
    CHECK(strcmp(hal_host_last_stream(), "ask") == 0);
    CHECK(hal_host_last_chunk()->chunk_seq > c);   /* one counter per session across both streams */
    band_device_gesture(&g_dev, BAND_G_HOLD_END, g_now);
    advance(200);
    CHECK(strcmp(hal_host_last_stream(), "session") == 0);
    CHECK(hal_host_last_chunk()->t_ms >= 1300 && hal_host_last_chunk()->t_ms <= 1400);
    cmd("stop", "session-1", NULL, next_rid());
    CHECK(!hal_host_pdm_is_running() && hal_host_pad(BAND_PIN_REC_LED) == 0);
    c = hal_host_audio_chunks();
    advance(500);
    CHECK(hal_host_audio_chunks() == c);   /* nothing after stop */
}

static void test_stop_unconfirmed(void)
{
    connected_boot();
    start_session("session-1");
    advance(100);
    hal_host_pdm_stop_fails(true);
    CHECK(strcmp(reply_code(cmd("stop", "session-1", NULL, next_rid())), "accepted") == 0);
    CHECK(g_dev.state == BAND_ST_STOPPING);
    CHECK(band_device_capture_active(&g_dev) && band_device_rec_indicator(&g_dev));   /* LED stays on */
    CHECK(strcmp(reply_code(cmd("finalized", "session-1", "{\"remote\":\"transcription-backend\",\"recording_id\":\"r1\"}", next_rid())),
                 "invalid_state") == 0);
    advance(BAND_TICK_MS * (BAND_STOP_RETRY_LIMIT + 5));
    CHECK(g_dev.state == BAND_ST_FAULT && g_dev.fault && strcmp(g_dev.fault, "stop_unconfirmed") == 0);
    CHECK(hal_host_pad(BAND_PIN_REC_LED) == 1);   /* never turned off by a timeout */
    size_t before = hal_host_nlines();
    hal_host_pdm_stop_fails(false);
    advance(20);
    CHECK(!band_device_capture_active(&g_dev) && hal_host_pad(BAND_PIN_REC_LED) == 0);
    CHECK(hal_host_nlines() > before);   /* the confirmed capture-off is reported */
    CHECK(strcmp(reply_code(cmd("stop", "session-1", NULL, next_rid())), "accepted") == 0);
    CHECK(strcmp(reply_code(cmd("finalized", "session-1", "{\"remote\":\"transcription-backend\",\"recording_id\":\"r1\"}", next_rid())),
                 "accepted") == 0);
    CHECK(g_dev.state == BAND_ST_STOPPED && g_dev.fault == NULL);
}

static void test_unknown_running(void)
{
    connected_boot();
    start_session("session-1");
    hal_host_pdm_running_unknown(true);
    cmd("stop", "session-1", NULL, next_rid());
    CHECK(band_device_capture_active(&g_dev));      /* unknown counts as running */
    CHECK(hal_host_pad(BAND_PIN_REC_LED) == 1);
    hal_host_pdm_running_unknown(false);
    advance(20);
    CHECK(!band_device_capture_active(&g_dev) && hal_host_pad(BAND_PIN_REC_LED) == 0);
}

static void test_mic_faults(void)
{
    connected_boot();
    hal_host_pdm_start_fails(true);
    CHECK(strcmp(reply_code(cmd("consent", "session-1", CONSENT, next_rid())), "accepted") == 0);
    cmd("start", "session-1", NULL, next_rid());
    CHECK(g_dev.state == BAND_ST_FAULT && strcmp(g_dev.fault, "mic_unavailable") == 0);
    CHECK(hal_host_pad(BAND_PIN_REC_LED) == 0 && !hal_host_pdm_is_running());
    hal_host_pdm_start_fails(false);
    cmd("stop", "session-1", NULL, next_rid());
    cmd("finalized", "session-1", "{\"remote\":\"transcription-backend\",\"recording_id\":\"r1\"}", next_rid());
    CHECK(g_dev.state == BAND_ST_STOPPED);

    start_session("session-2");
    advance(500);
    hal_host_pdm_silent(true);
    advance(300);
    CHECK(g_dev.state == BAND_ST_FAULT && strcmp(g_dev.fault, "mic_dead") == 0);
    CHECK(!hal_host_pdm_is_running() && hal_host_pad(BAND_PIN_REC_LED) == 0);
}

static void test_led_selftest(void)
{
    hal_host_reset();
    hal_host_led_stuck_low(true);
    band_device_init(&g_dev, "band-3f9a1c", "boot-1", 0);
    CHECK(!g_dev.led_selftest_ok);
    boot("band-3f9a1c", "boot-1", 82, false);
    CHECK(g_dev.led_selftest_ok);
}

static void test_link_and_off(void)
{
    connected_boot();
    band_device_link_down(&g_dev, g_now);
    uint32_t seq = g_dev.event_seq;
    band_device_gesture(&g_dev, BAND_G_PRESS, g_now);   /* armed with no host: no line generated */
    advance(100);
    CHECK(g_dev.state == BAND_ST_ARMED && g_dev.event_seq == seq && hal_host_nlines() == 0);
    band_device_link_up(&g_dev, g_now);
    tick();
    CHECK(strcmp(g_dev.connection_id, "connection-2") == 0 && g_dev.next_seq == 1);
    start_session("session-1");
    hal_host_refuse_off(true);
    band_device_gesture(&g_dev, BAND_G_HOLD_3S, g_now);
    tick();
    CHECK(g_dev.state == BAND_ST_OFF && !hal_host_off_called() && !hal_host_pdm_is_running());
    hal_host_refuse_off(false);
    tick();
    CHECK(hal_host_off_called());
    size_t n = hal_host_nlines();
    band_device_link_up(&g_dev, g_now);
    band_device_gesture(&g_dev, BAND_G_PRESS, g_now);
    tick();
    CHECK(hal_host_nlines() == n && g_dev.state == BAND_ST_OFF);
}

static void test_key_to_device(void)
{
    /* raw button edges -> band_key -> device: a short press arms, never starts capture */
    connected_boot();
    band_key_t k;
    band_key_init(&k);
    band_gesture_t g[4];
    band_key_update(&k, false, g_now, g, 4);
    for (int i = 0; i < 60; i++) {
        bool raw = i >= 5 && i < 15;
        g_now += BAND_TICK_MS;
        int n = band_key_update(&k, raw, g_now, g, 4);
        for (int j = 0; j < n; j++) band_device_gesture(&g_dev, g[j], g_now);
        tick();
    }
    CHECK(g_dev.state == BAND_ST_ARMED && !band_device_capture_active(&g_dev));
}

/* One main-loop tick as talia_band.ino runs it: raw button -> gestures -> pairing gesture -> device tick. */
static int g_gestures_seen;
static void key_tick(band_key_t *k, bool raw)
{
    band_gesture_t g[4];
    g_now += BAND_TICK_MS;
    int n = band_key_update(k, raw, g_now, g, 4);
    g_gestures_seen += n;
    for (int j = 0; j < n; j++) band_device_gesture(&g_dev, g[j], g_now);
    if (band_key_boot_hold(k, g_now)) band_device_pairing_open(&g_dev, g_now);
    tick();
}

static void test_pairing_window(void)
{
    band_key_t k;

    /* boot: closed */
    boot("band-3f9a1c", "boot-1", 82, false);
    CHECK(hal_host_pairing_calls() >= 1 && !hal_host_pairing_open() && !g_dev.pairing_open);

    /* button held from boot: nothing for 2 s, then the window opens once with the pairing pulse */
    band_key_init(&k);
    g_gestures_seen = 0;
    band_gesture_t g[4];
    band_key_update(&k, true, g_now, g, 4);   /* first sample after boot: already pressed */
    while (g_now < BAND_PAIR_BOOT_HOLD_MS - BAND_TICK_MS) key_tick(&k, true);
    CHECK(!hal_host_pairing_open());
    key_tick(&k, true);
    CHECK(hal_host_pairing_open() && g_dev.pairing_open);
    CHECK(band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_PAIRING));
    uint32_t opened = g_now;
    /* still held past 3 s: the boot-held press is not a hold_3s, so the Band stays on */
    while (g_now < 4500) key_tick(&k, true);
    for (int i = 0; i < 10; i++) key_tick(&k, false);
    CHECK(g_gestures_seen == 0 && !g_dev.off && g_dev.state == BAND_ST_IDLE);
    CHECK(!band_key_boot_hold(&k, g_now));   /* once per boot */

    /* the window closes by itself after BAND_PAIR_WINDOW_MS */
    advance(opened + BAND_PAIR_WINDOW_MS - BAND_TICK_MS - g_now);
    CHECK(hal_host_pairing_open());
    advance(2 * BAND_TICK_MS);
    CHECK(!hal_host_pairing_open() && !g_dev.pairing_open);

    /* a new bond closes it at once (ack pulse); a bond report while closed does nothing */
    band_device_pairing_open(&g_dev, g_now);
    CHECK(hal_host_pairing_open());
    band_device_pairing_bonded(&g_dev, g_now);
    CHECK(!hal_host_pairing_open() && band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_ACK));
    advance(500);
    uint32_t played = g_dev.haptic.played;
    band_device_pairing_bonded(&g_dev, g_now);
    CHECK(!hal_host_pairing_open() && g_dev.haptic.played == played);

    /* hold_3s (power off) closes it, and an off Band never opens it */
    band_device_pairing_open(&g_dev, g_now);
    band_device_gesture(&g_dev, BAND_G_HOLD_3S, g_now);
    tick();
    CHECK(!hal_host_pairing_open() && g_dev.off);
    band_device_pairing_open(&g_dev, g_now);
    CHECK(!hal_host_pairing_open());

    /* gestures after boot never open it: a press arms, a 2.5 s hold is hold_start, a double is a double */
    boot("band-3f9a1c", "boot-2", 82, false);
    band_key_init(&k);
    band_key_update(&k, false, g_now, g, 4);
    for (int i = 0; i < 10; i++) key_tick(&k, i < 5);           /* press */
    for (int i = 0; i < 50; i++) key_tick(&k, false);
    CHECK(g_dev.state == BAND_ST_ARMED && !hal_host_pairing_open());
    for (int i = 0; i < 250; i++) key_tick(&k, true);            /* 2.5 s hold */
    for (int i = 0; i < 10; i++) key_tick(&k, false);
    for (int i = 0; i < 4; i++) key_tick(&k, true);              /* double */
    for (int i = 0; i < 4; i++) key_tick(&k, false);
    for (int i = 0; i < 4; i++) key_tick(&k, true);
    for (int i = 0; i < 50; i++) key_tick(&k, false);
    CHECK(!hal_host_pairing_open() && !g_dev.pairing_open);
    /* pressed at boot but released before 2 s: no window either */
    boot("band-3f9a1c", "boot-3", 82, false);
    band_key_init(&k);
    band_key_update(&k, true, g_now, g, 4);
    for (int i = 0; i < 150; i++) key_tick(&k, true);
    for (int i = 0; i < 10; i++) key_tick(&k, false);
    for (int i = 0; i < 100; i++) key_tick(&k, true);
    CHECK(!hal_host_pairing_open());
}

/* ====================================================================== link mailbox (radio task -> loop) */

static band_link_t g_link;

static void fmt_cmd(char *out, size_t cap, const char *op, const char *session, const char *body, const char *rid,
                    long long seq)
{
    char ses[80];
    if (session) snprintf(ses, sizeof ses, "\"%s\"", session);
    else snprintf(ses, sizeof ses, "null");
    snprintf(out, cap,
             "{\"type\":\"command\",\"command\":{\"contract\":\"talia-band/0.1\",\"device_id\":\"%s\","
             "\"connection_id\":\"%s\",\"request_id\":\"%s\",\"seq\":%lld,\"session_id\":%s,\"op\":\"%s\",\"body\":%s}}\n",
             g_dev.device_id, g_dev.connection_id, rid, seq, ses, op, body ? body : "{}");
}

static void radio_rx(const char *s)
{
    band_link_radio_rx(&g_link, (const uint8_t *)s, strlen(s));
}

static void radio_cmd(const char *op, const char *session, const char *body, const char *rid, long long seq)
{
    char line[1100];
    fmt_cmd(line, sizeof line, op, session, body, rid, seq);
    radio_rx(line);
}

static void link_poll(bool alive)
{
    hal_host_set_time(g_now);
    band_link_poll(&g_link, &g_dev, alive, g_now);
    CHECK(hal_host_critical_depth() == 0);
    tick();
}

static void link_connect(void)
{
    band_link_radio_connected(&g_link);
    band_link_radio_secured(&g_link, false);
    band_link_radio_notify(&g_link, true);
    link_poll(true);
}

static void link_boot(void)
{
    boot("band-3f9a1c", "boot-1", 82, false);
    band_link_init(&g_link);
    g_rid = 0;
}

static void link_start_session(void)
{
    hal_host_clear_lines();
    radio_cmd("consent", "session-1", CONSENT, "request-1", 1);
    radio_cmd("start", "session-1", NULL, "request-2", 2);
    link_poll(true);
    CHECK(strcmp(reply_code(0), "accepted") == 0 && strcmp(reply_code(1), "accepted") == 0);
    CHECK(g_dev.state == BAND_ST_RECORDING && hal_host_pdm_is_running());
}

static void test_link_queue(void)
{
    char rid[32];

    /* A. the link drops while the line queue is full: link_down still reaches the core */
    link_boot();
    link_connect();
    CHECK(g_dev.link_up && strcmp(g_dev.connection_id, "connection-1") == 0);
    CHECK(strstr(hal_host_line(0), "\"type\":\"hello\"") != NULL);
    link_start_session();
    for (int i = 0; i < BAND_LINK_QUEUE + 4; i++) {
        snprintf(rid, sizeof rid, "request-%d", 3 + i);
        radio_cmd("status", NULL, NULL, rid, 3 + i);
    }
    CHECK(g_link.w - g_link.r == BAND_LINK_QUEUE && g_link.overflow == 4);
    band_link_radio_disconnected(&g_link);
    CHECK(g_link.overflow == 0);
    size_t before = hal_host_nlines();
    link_poll(false);
    CHECK(!g_dev.link_up && g_dev.state == BAND_ST_FAULT && g_dev.fault && strcmp(g_dev.fault, "connection_lost") == 0);
    CHECK(!hal_host_pdm_is_running() && hal_host_pad(BAND_PIN_REC_LED) == 0);
    CHECK(hal_host_nlines() == before);            /* the old host is gone: its lines are not answered */
    CHECK(g_link.lines_stale == BAND_LINK_QUEUE && g_dev.next_seq == 3);
    /* the next connection (same radio handle) starts fresh: new connection id, seq 1, hello, no resume */
    hal_host_clear_lines();
    link_connect();
    CHECK(g_dev.link_up && strcmp(g_dev.connection_id, "connection-2") == 0 && g_dev.next_seq == 1);
    CHECK(hal_host_nlines() == 1 && strstr(hal_host_line(0), "\"connection_id\":\"connection-2\"") != NULL);
    CHECK(g_dev.state == BAND_ST_FAULT && !hal_host_pdm_is_running());

    /* B. lines that do not fit are each denied, in order, and consume nothing */
    link_boot();
    link_connect();
    hal_host_clear_lines();
    for (int i = 1; i <= BAND_LINK_QUEUE + 2; i++) {
        snprintf(rid, sizeof rid, "request-%d", i);
        radio_cmd("status", NULL, NULL, rid, i);
    }
    link_poll(true);
    CHECK(hal_host_nlines() == BAND_LINK_QUEUE + 2);   /* one response per host line */
    for (size_t i = 0; i < BAND_LINK_QUEUE; i++) CHECK(strcmp(reply_code(i), "accepted") == 0);
    CHECK(strcmp(reply_code(BAND_LINK_QUEUE), "invalid_envelope") == 0);
    CHECK(strcmp(reply_code(BAND_LINK_QUEUE + 1), "invalid_envelope") == 0);
    CHECK(g_dev.next_seq == BAND_LINK_QUEUE + 1 && g_dev.lines_dropped == 2);
    snprintf(rid, sizeof rid, "request-%d", BAND_LINK_QUEUE + 1);   /* resent with the same seq and id */
    radio_cmd("status", NULL, NULL, rid, BAND_LINK_QUEUE + 1);
    link_poll(true);
    CHECK(strcmp(reply_code(BAND_LINK_QUEUE + 2), "accepted") == 0);

    /* C. once the queue has overflowed, later lines are counted (not queued) until the loop drains it, so a
     *    denial can never be overtaken by a later line's response */
    link_boot();
    link_connect();
    for (int i = 1; i <= BAND_LINK_QUEUE + 1; i++) {
        snprintf(rid, sizeof rid, "request-%d", i);
        radio_cmd("status", NULL, NULL, rid, i);
    }
    uint32_t w = g_link.w;
    g_link.r++;   /* as if the loop had taken one line: there is room again */
    radio_cmd("status", NULL, NULL, "request-x", 99);
    CHECK(g_link.w == w && g_link.overflow == 2);

    /* D. the radio is gone but no disconnect callback arrived: the poll forces link_down */
    link_boot();
    link_connect();
    link_start_session();
    link_poll(false);
    CHECK(!g_dev.link_up && g_dev.state == BAND_ST_FAULT && !hal_host_pdm_is_running() && g_link.forced_downs == 1);
    link_poll(true);   /* that epoch is spent: no silent re-up with the old connection */
    CHECK(!g_dev.link_up);
    band_link_radio_disconnected(&g_link);
    link_connect();
    CHECK(g_dev.link_up && strcmp(g_dev.connection_id, "connection-2") == 0);

    /* E. an unencrypted link is never up, and its lines are never queued */
    link_boot();
    band_link_radio_connected(&g_link);
    band_link_radio_notify(&g_link, true);
    hal_host_clear_lines();
    link_poll(true);
    CHECK(!g_dev.link_up && hal_host_nlines() == 0);
    radio_rx("{\"type\":\"command\"}\n");
    CHECK(g_link.w == 0 && g_link.lines_unsecured == 1);
    band_link_radio_secured(&g_link, true);   /* bonded host: CCCD restored */
    link_poll(true);
    CHECK(g_dev.link_up && hal_host_nlines() == 1);

    /* F. TX notifications off and on again between two polls: still a new link (connection-2), no resume */
    link_boot();
    link_connect();
    link_start_session();
    band_link_radio_notify(&g_link, false);
    band_link_radio_notify(&g_link, true);
    link_poll(true);
    CHECK(g_dev.link_up && strcmp(g_dev.connection_id, "connection-2") == 0);
    CHECK(g_dev.state == BAND_ST_FAULT && !hal_host_pdm_is_running());

    /* G. blank lines are not queued; a partial line does not survive a link change; an over-long line gets
     *    exactly one invalid_envelope */
    link_boot();
    link_connect();
    hal_host_clear_lines();
    radio_rx(" \t\r\n\n");
    CHECK(g_link.w == 0);
    radio_rx("{\"type\":\"command\",");
    band_link_radio_disconnected(&g_link);
    link_connect();
    hal_host_clear_lines();
    radio_cmd("status", NULL, NULL, "request-1", 1);
    link_poll(true);
    CHECK(hal_host_nlines() == 1 && strcmp(reply_code(0), "accepted") == 0);
    static char big[BAND_MAX_LINE + 300];
    memset(big, 'x', sizeof big - 2);
    big[sizeof big - 2] = '\n';
    big[sizeof big - 1] = '\0';
    radio_rx(big);
    link_poll(true);
    CHECK(hal_host_nlines() == 2 && strcmp(reply_code(1), "invalid_envelope") == 0);

    /* H. a new bond reported by the radio closes the pairing window */
    band_device_pairing_open(&g_dev, g_now);
    CHECK(hal_host_pairing_open());
    band_link_radio_bonded(&g_link);
    link_poll(true);
    CHECK(!hal_host_pairing_open() && !g_dev.pairing_open);

    /* I. output goes to the radio only while the core's link is the radio's current link */
    CHECK(band_link_current(&g_link));
    band_link_radio_notify(&g_link, false);
    CHECK(!band_link_current(&g_link));

    CHECK(hal_host_critical_violations() == 0);
}

/* ====================================================================== power: BLE connection parameters */

static bool same_params(const band_conn_params_t *a, band_conn_profile_t prof, int codec)
{
    band_conn_params_t b;
    return a && band_conn_params(prof, codec, &b) && memcmp(a, &b, sizeof b) == 0;
}

static void test_conn_params(void)
{
    /* every profile, for both codecs, is legal for the Bluetooth Core spec and Apple's accessory guidelines */
    const int codecs[2] = {BAND_CODEC_PCM16, BAND_CODEC_OPUS};
    const int notif_per_20ms[2] = {3, 1};   /* PCM16: 640 B in 241 B notifications; Opus: one 79 B packet */
    band_conn_params_t p;
    for (int c = 0; c < 2; c++) {
        CHECK(band_conn_params(BAND_CONN_IDLE, codecs[c], &p) && band_conn_params_valid(&p));
        /* idle: the Band wakes for the link at most every 1-2 s when it has nothing to send */
        uint32_t wake_us = (uint32_t)p.max_interval * 1250u * (p.latency + 1u);
        CHECK(p.latency > 0 && wake_us >= 1000000u && wake_us <= 2000000u);
        CHECK(band_conn_params(BAND_CONN_STREAM, codecs[c], &p) && band_conn_params_valid(&p));
        CHECK(p.latency == 0);
        /* streaming: at the slowest interval the central may pick, one event needs <= 3 notification slots */
        CHECK((uint32_t)notif_per_20ms[c] * p.max_interval * 1250u <= 3u * 20000u);
    }
    CHECK(!band_conn_params(BAND_CONN_NONE, BAND_CODEC_OPUS, &p));
    /* the checker rejects what it should: Bluefruit's 20-30 ms default (min + 15 > max), 7.5 ms, a 2.4 s idle
     * wake, a timeout shorter than 3 wakes, latency 31, a 1.25 ms timeout */
    const band_conn_params_t bad[] = {
        {16, 24, 0, 400}, {6, 18, 0, 400}, {468, 480, 3, 600}, {468, 480, 2, 500}, {12, 24, 31, 400}, {24, 36, 0, 0},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(!band_conn_params_valid(&bad[i]));

    /* selection */
    CHECK(band_conn_select(false, 999999, true) == BAND_CONN_NONE);
    CHECK(band_conn_select(true, 0, true) == BAND_CONN_STREAM);
    CHECK(band_conn_select(true, BAND_CONN_SETTLE_MS - 1, false) == BAND_CONN_NONE);
    CHECK(band_conn_select(true, BAND_CONN_SETTLE_MS, false) == BAND_CONN_IDLE);

    /* the device: nothing during the settle time, then idle; armed/consented/recording stream; back to idle as
     * soon as capture is confirmed off; nothing repeated; a new link starts over */
    connected_boot();
    CHECK(g_dev.codec == BAND_CODEC_PCM16);
    advance(BAND_CONN_SETTLE_MS - 20);
    CHECK(hal_host_conn_calls() == 0 && g_dev.conn_req == BAND_CONN_NONE);
    advance(40);
    CHECK(hal_host_conn_calls() == 1 && same_params(hal_host_conn_last(), BAND_CONN_IDLE, BAND_CODEC_PCM16));
    advance(20000);
    CHECK(hal_host_conn_calls() == 1);
    band_device_gesture(&g_dev, BAND_G_PRESS, g_now);   /* armed: the host's consent + start come next */
    tick();
    CHECK(g_dev.state == BAND_ST_ARMED && hal_host_conn_calls() == 2);
    CHECK(same_params(hal_host_conn_last(), BAND_CONN_STREAM, BAND_CODEC_PCM16));
    start_session("session-1");
    advance(1000);
    CHECK(hal_host_conn_calls() == 2 && g_dev.conn_req == BAND_CONN_STREAM);
    /* an unconfirmed stop keeps streaming parameters (capture is still running) */
    hal_host_pdm_stop_fails(true);
    cmd("stop", "session-1", NULL, next_rid());
    advance(200);
    CHECK(band_device_capture_active(&g_dev) && g_dev.conn_req == BAND_CONN_STREAM);
    hal_host_pdm_stop_fails(false);
    advance(20);
    CHECK(!band_device_capture_active(&g_dev) && g_dev.state == BAND_ST_STOPPING);
    CHECK(hal_host_conn_calls() == 3 && same_params(hal_host_conn_last(), BAND_CONN_IDLE, BAND_CODEC_PCM16));
    cmd("finalized", "session-1", "{\"remote\":\"transcription-backend\",\"recording_id\":\"r1\"}", next_rid());
    advance(1000);
    CHECK(hal_host_conn_calls() == 3);
    band_device_link_down(&g_dev, g_now);
    band_device_link_up(&g_dev, g_now);
    tick();
    CHECK(g_dev.conn_req == BAND_CONN_NONE);
    advance(BAND_CONN_SETTLE_MS + 20);
    CHECK(hal_host_conn_calls() == 4 && g_dev.conn_req == BAND_CONN_IDLE);
    /* a refused request is retried every BAND_CONN_RETRY_MS, not every tick */
    hal_host_conn_fails(true);
    CHECK(strcmp(reply_code(cmd("consent", "session-2", CONSENT, next_rid())), "accepted") == 0);
    CHECK(hal_host_conn_calls() == 5 && g_dev.conn_req == BAND_CONN_IDLE);
    advance(BAND_CONN_RETRY_MS - 20);
    CHECK(hal_host_conn_calls() == 5);
    advance(40);
    CHECK(hal_host_conn_calls() == 6);
    hal_host_conn_fails(false);
    advance(BAND_CONN_RETRY_MS + 20);
    CHECK(hal_host_conn_calls() == 7 && g_dev.conn_req == BAND_CONN_STREAM);
    CHECK(same_params(hal_host_conn_last(), BAND_CONN_STREAM, BAND_CODEC_PCM16));
    /* no link, no requests */
    band_device_link_down(&g_dev, g_now);
    uint32_t calls = hal_host_conn_calls();
    advance(BAND_CONN_SETTLE_MS * 2);
    CHECK(hal_host_conn_calls() == calls);

    /* a boot whose HAL streams Opus: hello and every snapshot say codec 20, streaming uses the Opus interval */
    hal_host_set_codec(BAND_CODEC_OPUS);
    boot("band-3f9a1c", "boot-1", 82, false);
    g_rid = 0;
    band_device_link_up(&g_dev, g_now);
    tick();
    CHECK(hal_host_nlines() >= 1 && strstr(hal_host_line(0), "\"type\":\"hello\"") &&
          strstr(hal_host_line(0), "\"codec\":20"));
    size_t r = cmd("status", NULL, NULL, next_rid());
    CHECK(strstr(hal_host_line(r), "\"codec\":20") != NULL);
    start_session("session-1");
    CHECK(same_params(hal_host_conn_last(), BAND_CONN_STREAM, BAND_CODEC_OPUS));
    hal_host_set_codec(BAND_CODEC_PCM16);
}

/* ====================================================================== codec 20: Opus */

/* Test vector: 3 s of a synthetic, deterministic signal (220 Hz + 1375 Hz, 3 Hz envelope; never real audio),
 * encoded in 20 ms chunks. Fixed-point libopus is integer-only, so the bytes are the same on every host and
 * compiler; the pinned hash catches any change to the vendored source or the encoder settings. */
#define OPUS_TV_CHUNKS 150
#define OPUS_TV_FNV    0x0372b0a5b0db0168ULL   /* FNV-1a 64 of every packet, in order */
#define OPUS_TV_FIRST  "b17d317ac11152e3a9899504b4557f6a4a7f66fd0dc376924afa11a0ec831244e3b2c5495e40eebb66c472e5ccad4b4fa08b3758cba15d562602e1502351146d5f1d9cfc390070772d7a9388002e79" /* the first packet, hex */

#define TV_TWO_PI 6.283185307179586

static void tv_signal(int16_t *pcm, size_t n, size_t t0)
{
    for (size_t i = 0; i < n; i++) {
        double t = (double)(t0 + i) / 16000.0;
        double env = 0.5 + 0.5 * sin(TV_TWO_PI * 3.0 * t);
        pcm[i] = (int16_t)lrint(6000.0 * env * (sin(TV_TWO_PI * 220.0 * t) + 0.5 * sin(TV_TWO_PI * 1375.0 * t)));
    }
}

static uint64_t fnv1a(uint64_t h, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

/* The vector as files for the hosts (protocol/fixtures/audio/README.md): the packets ([u16 LE length][packet] each),
 * the synthetic input and this fixed-point decoder's output (PCM16 LE, 16 kHz mono). They must match what this test
 * produces; BAND_OPUS_TV_WRITE=1 rewrites them after a deliberate change to the vector. */
static const char *g_fixtures_dir;

static bool tv_file_matches(const char *name, const uint8_t *data, size_t n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/audio/%s", g_fixtures_dir, name);
    if (getenv("BAND_OPUS_TV_WRITE")) {
        FILE *w = fopen(path, "wb");
        if (!w) return false;
        size_t put = fwrite(data, 1, n, w);
        return fclose(w) == 0 && put == n;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "  %s: missing (BAND_OPUS_TV_WRITE=1 writes it)\n", path);
        return false;
    }
    bool same = true;
    for (size_t i = 0; i < n && same; i++) same = fgetc(f) == data[i];
    same = same && fgetc(f) == EOF;
    fclose(f);
    if (!same) fprintf(stderr, "  %s: differs from the vector\n", path);
    return same;
}

static void pcm16le(const int16_t *pcm, size_t n, uint8_t *out)
{
    for (size_t i = 0; i < n; i++) {
        uint16_t v = (uint16_t)pcm[i];
        out[2 * i] = (uint8_t)(v & 0xff);
        out[2 * i + 1] = (uint8_t)(v >> 8);
    }
}

static void test_opus(void)
{
    static int16_t in[OPUS_TV_CHUNKS * BAND_CHUNK_SAMPLES], out[OPUS_TV_CHUNKS * BAND_CHUNK_SAMPLES];
    static uint8_t dec_mem[32768];
    uint8_t pkt[BAND_OPUS_MAX_PACKET];
    char first_hex[2 * BAND_OPUS_MAX_PACKET + 1] = "";
    CHECK(band_opus_encode(in, BAND_CHUNK_SAMPLES, pkt, sizeof pkt) == HAL_ERR_STATE);   /* not initialised */
    CHECK(band_opus_init() == HAL_OK && band_opus_ready());
    CHECK(BAND_CHUNK_SAMPLES == 2 * BAND_OPUS_FRAME_SAMPLES);
    CHECK(opus_decoder_get_size(1) <= (int)sizeof dec_mem);
    OpusDecoder *dec = (OpusDecoder *)(void *)dec_mem;
    CHECK(opus_decoder_init(dec, 16000, 1) == OPUS_OK);
    tv_signal(in, sizeof in / sizeof in[0], 0);

    static uint8_t packets[OPUS_TV_CHUNKS * (2 + BAND_OPUS_MAX_PACKET)], pcm_bytes[sizeof in];
    size_t packets_len = 0;
    uint64_t h = 0xcbf29ce484222325ULL, h10 = 0;
    int bad_len = 0, bad_toc = 0, bad_dec = 0;
    for (int c = 0; c < OPUS_TV_CHUNKS; c++) {
        int n = band_opus_encode(in + c * BAND_CHUNK_SAMPLES, BAND_CHUNK_SAMPLES, pkt, sizeof pkt);
        if (n != BAND_OPUS_PACKET_BYTES) {
            bad_len++;
            continue;
        }
        /* one TOC byte: config 22 = CELT-only wideband 10 ms, mono, code 1 = two equal-size frames */
        if ((pkt[0] >> 3) != 22 || (pkt[0] & 4) != 0 || (pkt[0] & 3) != 1 || opus_packet_get_nb_frames(pkt, n) != 2 ||
            opus_packet_get_samples_per_frame(pkt, 16000) != BAND_OPUS_FRAME_SAMPLES || opus_packet_get_bandwidth(pkt) != OPUS_BANDWIDTH_WIDEBAND)
            bad_toc++;
        if (opus_decode(dec, pkt, n, out + c * BAND_CHUNK_SAMPLES, BAND_CHUNK_SAMPLES, 0) != BAND_CHUNK_SAMPLES) bad_dec++;
        h = fnv1a(h, pkt, (size_t)n);
        packets[packets_len++] = (uint8_t)(n & 0xff);
        packets[packets_len++] = (uint8_t)(n >> 8);
        memcpy(packets + packets_len, pkt, (size_t)n);
        packets_len += (size_t)n;
        if (c == 9) h10 = h;
        if (c == 0)
            for (int i = 0; i < n; i++) snprintf(first_hex + 2 * i, 3, "%02x", pkt[i]);
    }
    CHECK(bad_len == 0 && bad_toc == 0 && bad_dec == 0);

    /* decoded audio follows the input, skipping the first 0.5 s; the decoder output lags by the encoder's
     * lookahead, 2.5 ms (40 samples) for RESTRICTED_LOWDELAY at 16 kHz */
    const size_t la = 40;
    double sig = 0, err = 0;
    for (size_t i = 8000; i + la < sizeof in / sizeof in[0]; i++) {
        double a = in[i], b = out[i + la];
        sig += a * a;
        err += (a - b) * (a - b);
    }
    double snr = 10.0 * log10(sig / err);
    CHECK(snr >= 15.0);

    /* pseudostack: well inside its buffer; the guard was never reached */
    size_t used = band_opus_scratch_used();
    CHECK(used > 1000 && used <= BAND_OPUS_SCRATCH_BYTES - BAND_OPUS_SCRATCH_GUARD);
    CHECK(band_opus_ready());

    /* deterministic: after a reset the same input gives the same bytes */
    CHECK(band_opus_reset() == HAL_OK);
    uint64_t h2 = 0xcbf29ce484222325ULL;
    for (int c = 0; c < 10; c++) {
        int n = band_opus_encode(in + c * BAND_CHUNK_SAMPLES, BAND_CHUNK_SAMPLES, pkt, sizeof pkt);
        if (n > 0) h2 = fnv1a(h2, pkt, (size_t)n);
    }
    CHECK(h2 == h10);

    /* the pinned vector */
    printf("  opus: %d chunks, %d B packets, SNR %.1f dB, scratch %zu/%d B, static %zu B, encoder state %d B, repacketizer %d B, "
           "fnv %016llx\n", OPUS_TV_CHUNKS, BAND_OPUS_PACKET_BYTES, snr, used, BAND_OPUS_SCRATCH_BYTES,
           band_opus_static_bytes(), opus_encoder_get_size(1), opus_repacketizer_get_size(), (unsigned long long)h);
    if (getenv("BAND_TEST_LOG")) printf("  opus first packet %s\n", first_hex);
    CHECK(h == OPUS_TV_FNV);
    CHECK(strcmp(first_hex, OPUS_TV_FIRST) == 0);

    /* the same vector as files, for the hosts' decoder tests */
    CHECK(tv_file_matches("opus-tv.packets", packets, packets_len));
    pcm16le(in, sizeof in / sizeof in[0], pcm_bytes);
    CHECK(tv_file_matches("opus-tv.input.pcm", pcm_bytes, sizeof pcm_bytes));
    pcm16le(out, sizeof out / sizeof out[0], pcm_bytes);
    CHECK(tv_file_matches("opus-tv.decoded.pcm", pcm_bytes, sizeof pcm_bytes));

    /* bad calls */
    CHECK(band_opus_encode(in, BAND_CHUNK_SAMPLES - 1, pkt, sizeof pkt) == HAL_ERR_ARG);
    CHECK(band_opus_encode(NULL, BAND_CHUNK_SAMPLES, pkt, sizeof pkt) == HAL_ERR_ARG);
    CHECK(band_opus_encode(in, BAND_CHUNK_SAMPLES, pkt, 10) < 0);
    CHECK(band_opus_ready());
}

/* ====================================================================== power: low battery */

static void test_low_battery_levels(void)
{
    band_lowbat_t b;
    band_lowbat_init(&b);
    const uint32_t H = BAND_BAT_HOLD_MS;
    CHECK(band_lowbat_update(&b, 3700, false, 0) == BAND_BAT_EV_NONE && b.level == BAND_BAT_OK);
    /* warning only after the hold time */
    CHECK(band_lowbat_update(&b, 3490, false, 1000) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, 3490, false, 1000 + H - 1) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, 3490, false, 1000 + H) == BAND_BAT_EV_WARN && b.level == BAND_BAT_LOW);
    CHECK(band_lowbat_update(&b, 3490, false, 2000 + H) == BAND_BAT_EV_NONE);   /* once */
    /* hysteresis: back above 3.5 V is not enough, above 3.6 V clears */
    CHECK(band_lowbat_update(&b, 3590, false, 10000) == BAND_BAT_EV_NONE && b.level == BAND_BAT_LOW);
    CHECK(band_lowbat_update(&b, 3600, false, 11000) == BAND_BAT_EV_CLEAR && b.level == BAND_BAT_OK);
    /* a dip shorter than the hold time does nothing; the timer restarts after it */
    CHECK(band_lowbat_update(&b, 3490, false, 20000) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, 3520, false, 20000 + H - 10) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, 3490, false, 20000 + H + 10) == BAND_BAT_EV_NONE && b.level == BAND_BAT_OK);
    /* charging clears a warning and suppresses everything, even far below the cut-off */
    CHECK(band_lowbat_update(&b, 3490, false, 30000) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, 3490, false, 30000 + H) == BAND_BAT_EV_WARN);
    CHECK(band_lowbat_update(&b, 3490, true, 40000) == BAND_BAT_EV_CLEAR && b.level == BAND_BAT_OK);
    CHECK(band_lowbat_update(&b, 3100, true, 41000) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, 3100, true, 41000 + 10 * H) == BAND_BAT_EV_NONE && b.level == BAND_BAT_OK);
    /* unplugged: the hold time starts again; an invalid reading changes nothing */
    CHECK(band_lowbat_update(&b, 3250, false, 100000) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, 0, false, 100000 + H) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, -1, false, 100000 + H) == BAND_BAT_EV_NONE);
    /* the cut-off wins over the warning when both have held */
    CHECK(band_lowbat_update(&b, 3250, false, 100000 + H) == BAND_BAT_EV_CUTOFF && b.level == BAND_BAT_CUTOFF);
    /* latched until the next boot, even if the cell recovers or is plugged in */
    CHECK(band_lowbat_update(&b, 3900, false, 200000) == BAND_BAT_EV_NONE && b.level == BAND_BAT_CUTOFF);
    CHECK(band_lowbat_update(&b, 3900, true, 200000) == BAND_BAT_EV_NONE && b.level == BAND_BAT_CUTOFF);
    /* a cut-off straight from OK (sudden sag) */
    band_lowbat_init(&b);
    CHECK(band_lowbat_update(&b, 3200, false, 0) == BAND_BAT_EV_NONE);
    CHECK(band_lowbat_update(&b, 3200, false, H) == BAND_BAT_EV_CUTOFF);
    /* boot hysteresis */
    CHECK(!band_lowbat_boot_allowed(BAND_BAT_BOOT_MIN_MV - 1, false));
    CHECK(band_lowbat_boot_allowed(BAND_BAT_BOOT_MIN_MV, false));
    CHECK(band_lowbat_boot_allowed(3000, true));
    CHECK(band_lowbat_boot_allowed(0, false));   /* no reading: boot (the DW01 is the backstop) */
    CHECK(BAND_BAT_CUTOFF_MV < BAND_BAT_BOOT_MIN_MV && BAND_BAT_BOOT_MIN_MV < BAND_BAT_WARN_MV &&
          BAND_BAT_WARN_MV < BAND_BAT_WARN_CLEAR_MV && BAND_BAT_CUTOFF_MV - 2750 >= 500);
}

static int count_lines_with(size_t from, const char *a, const char *b)
{
    int n = 0;
    for (size_t i = from; i < hal_host_nlines(); i++)
        if (strstr(hal_host_line(i), a) && (!b || strstr(hal_host_line(i), b))) n++;
    return n;
}

static void test_low_battery_device(void)
{
    /* warning while recording: low-battery pattern at once, a battery event within the 60 s limit, capture goes on */
    connected_boot();
    start_session("session-1");
    advance(2000);   /* the start pulse is over */
    hal_host_set_battery_mv(3480);
    size_t from = hal_host_nlines();
    advance(BAND_BAT_HOLD_MS + 20);
    CHECK(g_dev.lowbat.level == BAND_BAT_LOW && band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_LOW_BATTERY));
    CHECK(g_dev.state == BAND_ST_RECORDING && hal_host_pdm_is_running());
    advance(BAND_BATTERY_MIN_INTERVAL_MS);
    CHECK(count_lines_with(from, "\"kind\":\"battery\"", "\"state\":\"recording\"") == 1);
    CHECK(!g_dev.bat_warn_report);

    /* a warning that falls inside the start pulse waits for it: the wearer still feels the start */
    connected_boot();
    hal_host_set_battery_mv(3480);
    advance(BAND_BAT_HOLD_MS - 30);
    start_session("session-1");
    CHECK(band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_REC_START));
    advance(60);
    CHECK(g_dev.lowbat.level == BAND_BAT_LOW && band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_REC_START));
    while (band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_REC_START)) advance(BAND_TICK_MS);
    CHECK(band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_LOW_BATTERY));

    /* cut-off while recording: capture off through the gate (stopping), then the last event says off, then the
     * pattern, then System OFF - never with the PDM running */
    connected_boot();
    start_session("session-1");
    advance(2000);
    hal_host_set_battery_mv(3250);
    from = hal_host_nlines();
    advance(BAND_BAT_HOLD_MS - 20);
    CHECK(g_dev.state == BAND_ST_RECORDING && !g_dev.lowbat_shutdown);
    advance(40);
    CHECK(g_dev.lowbat_shutdown && g_dev.state == BAND_ST_OFF && g_dev.off);
    CHECK(!hal_host_pdm_is_running() && hal_host_pad(BAND_PIN_REC_LED) == 0);
    CHECK(count_lines_with(from, "\"state\":\"stopping\"", "\"capture_active\":false") == 1);
    CHECK(count_lines_with(from, "\"state\":\"off\"", "\"capture_active\":false") == 1);
    CHECK(strstr(hal_host_line(hal_host_nlines() - 1), "\"state\":\"off\"") != NULL);   /* the last line */
    CHECK(!hal_host_off_called() && band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_LOW_BATTERY));
    size_t n = hal_host_nlines();
    advance(band_haptic_duration(BAND_HAPTIC_LOW_BATTERY) + 20);
    CHECK(hal_host_off_called() && hal_host_nlines() == n);
    /* nothing gets through any more */
    cmd("status", NULL, NULL, next_rid());
    band_device_gesture(&g_dev, BAND_G_PRESS, g_now);
    CHECK(hal_host_nlines() == n && hal_host_pdm_starts() == 1);

    /* cut-off with an unconfirmed stop: no power-off, REC LED stays on, the usual stop_unconfirmed fault; the
     * power-off follows only once the PDM reports stopped */
    connected_boot();
    start_session("session-1");
    advance(2000);
    hal_host_pdm_stop_fails(true);
    hal_host_set_battery_mv(3250);
    advance(BAND_BAT_HOLD_MS + 20);
    CHECK(g_dev.lowbat_shutdown && g_dev.state == BAND_ST_STOPPING && !g_dev.off);
    CHECK(band_device_capture_active(&g_dev) && hal_host_pad(BAND_PIN_REC_LED) == 1);
    advance(BAND_TICK_MS * (BAND_STOP_RETRY_LIMIT + 5));
    CHECK(g_dev.state == BAND_ST_FAULT && strcmp(g_dev.fault, "stop_unconfirmed") == 0 && !g_dev.off);
    CHECK(hal_host_pad(BAND_PIN_REC_LED) == 1 && !hal_host_off_called());
    /* a new session is refused meanwhile, and a press does nothing */
    CHECK(strcmp(reply_code(cmd("consent", "session-2", CONSENT, next_rid())), "invalid_state") == 0);
    band_device_gesture(&g_dev, BAND_G_PRESS, g_now);
    tick();
    CHECK(g_dev.state == BAND_ST_FAULT);
    hal_host_pdm_stop_fails(false);
    advance(20);
    CHECK(!band_device_capture_active(&g_dev) && hal_host_pad(BAND_PIN_REC_LED) == 0 && g_dev.state == BAND_ST_OFF);
    advance(1000);
    CHECK(hal_host_off_called());

    /* idle at the cut-off: straight to off; a pairing window closes */
    connected_boot();
    band_device_pairing_open(&g_dev, g_now);
    advance(500);
    hal_host_set_battery_mv(3250);
    advance(BAND_BAT_HOLD_MS + 20);
    CHECK(g_dev.state == BAND_ST_OFF && !hal_host_pairing_open());
    advance(1000);
    CHECK(hal_host_off_called());

    /* charging: no warning, no cut-off */
    connected_boot();
    hal_host_set_battery(5, true);
    hal_host_set_battery_mv(3200);
    advance(BAND_BAT_HOLD_MS * 4);
    CHECK(g_dev.lowbat.level == BAND_BAT_OK && !g_dev.lowbat_shutdown && !g_dev.off);
    /* a failed battery read holds the level: no cut-off on a missing reading */
    hal_host_set_battery(5, false);
    hal_host_set_battery_fails(true);
    advance(BAND_BAT_HOLD_MS * 4);
    CHECK(!g_dev.lowbat_shutdown && !g_dev.off);
    hal_host_set_battery_fails(false);

    /* boot guard: below 3.45 V and not charging, the Band goes back to System OFF without a word */
    hal_host_reset();
    hal_host_set_battery(2, false);
    hal_host_set_battery_mv(BAND_BAT_BOOT_MIN_MV - 10);
    g_now = 0;
    hal_host_set_time(0);
    band_device_init(&g_dev, "band-3f9a1c", "boot-2", 0);
    CHECK(g_dev.state == BAND_ST_OFF && g_dev.off && band_haptic_playing(&g_dev.haptic, BAND_HAPTIC_LOW_BATTERY));
    band_device_link_up(&g_dev, g_now);
    advance(band_haptic_duration(BAND_HAPTIC_LOW_BATTERY) + 20);
    CHECK(hal_host_off_called() && hal_host_nlines() == 0 && hal_host_pdm_starts() == 0);
    /* ... but boots normally while charging, or above the boot threshold */
    hal_host_reset();
    hal_host_set_battery(2, true);
    hal_host_set_battery_mv(BAND_BAT_BOOT_MIN_MV - 10);
    band_device_init(&g_dev, "band-3f9a1c", "boot-3", 0);
    CHECK(g_dev.state == BAND_ST_IDLE && !g_dev.off);
    hal_host_reset();
    hal_host_set_battery(2, false);
    hal_host_set_battery_mv(BAND_BAT_BOOT_MIN_MV);
    band_device_init(&g_dev, "band-3f9a1c", "boot-4", 0);
    CHECK(g_dev.state == BAND_ST_IDLE && !g_dev.off);
}

/* ====================================================================== fixtures */

static int replay_fixture(const char *path)
{
    static char line[8192];
    static char expect_lines[64][4096];
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        g_failures++;
        return -1;
    }
    int lineno = 0, mismatches = 0;
    size_t emitted_seen = 0;
    hal_host_set_codec(BAND_CODEC_PCM16);   /* fixtures are codec 0 */
    hal_host_reset();   /* drop the previous test's captured lines */
    while (fgets(line, sizeof line, f)) {
        lineno++;
        size_t len = strcspn(line, "\n");
        line[len] = '\0';
        if (len == 0) continue;
        if (bj_parse(&g_db, line, len) != 0) {
            fprintf(stderr, "%s:%d: fixture line is not JSON\n", path, lineno);
            mismatches++;
            break;
        }
        int dir = bj_get(&g_db, 0, "dir");
        int msg = bj_get(&g_db, 0, "msg");
        if (bj_is_str(&g_db, dir, "d2h")) {
            /* compare with the next emitted line */
            const char *got = hal_host_line(emitted_seen);
            if (!got) {
                fprintf(stderr, "%s:%d: expected a device line, device sent nothing\n", path, lineno);
                mismatches++;
                continue;
            }
            emitted_seen++;
            static bj_doc_t got_doc;
            if (bj_parse(&got_doc, got, strlen(got)) != 0 || !bj_equal(&got_doc, 0, &g_db, msg)) {
                fprintf(stderr, "%s:%d: mismatch\n  expected %s\n  device   %s\n", path, lineno, line, got);
                mismatches++;
            }
            continue;
        }
        /* before acting, every earlier device line must have been expected */
        if (emitted_seen != hal_host_nlines()) {
            fprintf(stderr, "%s:%d: device sent an unexpected line: %s\n", path, lineno, hal_host_line(emitted_seen));
            mismatches++;
            emitted_seen = hal_host_nlines();
        }
        if (bj_is_str(&g_db, dir, "h2d")) {
            char out[4096];
            bj_writer_t w;
            bj_w_init(&w, out, sizeof out);
            bj_w_tok(&w, &g_db, msg);
            CHECK(bj_w_finish(&w));
            send_line_str(out);
            continue;
        }
        CHECK(bj_is_str(&g_db, dir, "sim"));
        int st = bj_get(&g_db, msg, "stim");
        if (bj_is_str(&g_db, st, "boot")) {
            char dev[80], bootid[80];
            snprintf(dev, sizeof dev, "%s", bj_str(&g_db, bj_get(&g_db, msg, "device_id"), NULL));
            snprintf(bootid, sizeof bootid, "%s", bj_str(&g_db, bj_get(&g_db, msg, "boot_id"), NULL));
            int pct = (int)g_db.tok[bj_get(&g_db, msg, "battery_pct")].ival;
            bool chg = g_db.tok[bj_get(&g_db, msg, "charging")].type == BJ_TRUE;
            boot(dev, bootid, pct, chg);
            emitted_seen = 0;
        } else if (bj_is_str(&g_db, st, "connect")) {
            band_device_link_up(&g_dev, g_now);
            tick();
        } else if (bj_is_str(&g_db, st, "drop_link")) {
            band_device_link_down(&g_dev, g_now);
            tick();
        } else if (bj_is_str(&g_db, st, "advance")) {
            advance((uint32_t)g_db.tok[bj_get(&g_db, msg, "ms")].ival);
        } else if (bj_is_str(&g_db, st, "battery")) {
            hal_host_set_battery((int)g_db.tok[bj_get(&g_db, msg, "pct")].ival,
                                 g_db.tok[bj_get(&g_db, msg, "charging")].type == BJ_TRUE);
            tick();
        } else if (bj_is_str(&g_db, st, "led_fail")) {
            hal_host_led_stuck_low(true);
            tick();
        } else {
            int gi = -1;
            for (int i = 0; i < BAND_G__COUNT; i++)
                if (bj_is_str(&g_db, st, band_gesture_str((band_gesture_t)i))) gi = i;
            if (gi < 0) {
                fprintf(stderr, "%s:%d: unknown stim\n", path, lineno);
                mismatches++;
                continue;
            }
            band_device_gesture(&g_dev, (band_gesture_t)gi, g_now);
            tick();
        }
    }
    fclose(f);
    if (emitted_seen != hal_host_nlines()) {
        fprintf(stderr, "%s: device sent %zu unexpected trailing line(s), first: %s\n", path,
                hal_host_nlines() - emitted_seen, hal_host_line(emitted_seen));
        mismatches++;
    }
    for (size_t i = 0; i < hal_host_nlines(); i++) check_line_invariants(hal_host_line(i));
    (void)expect_lines;
    g_checks++;
    if (mismatches) g_failures++;
    return mismatches;
}

static int g_fixture_count;

static int cmpstr(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void test_fixtures(void)
{
    DIR *dir = opendir(g_fixtures_dir);
    CHECK(dir != NULL);
    if (!dir) return;
    static char names[64][256];
    const char *sorted[64];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(dir)) && n < 64) {
        size_t l = strlen(e->d_name);
        if (l > 6 && strcmp(e->d_name + l - 6, ".jsonl") == 0) {
            snprintf(names[n], sizeof names[n], "%s", e->d_name);
            sorted[n] = names[n];
            n++;
        }
    }
    closedir(dir);
    qsort(sorted, (size_t)n, sizeof sorted[0], cmpstr);
    CHECK(n >= 8);
    for (int i = 0; i < n; i++) {
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", g_fixtures_dir, sorted[i]);
        int bad = replay_fixture(path);
        printf("  fixture %-34s %s\n", sorted[i], bad == 0 ? "ok" : "FAILED");
        if (bad == 0) g_fixture_count++;
        if (strcmp(sorted[i], "hold-3s-off.jsonl") == 0) CHECK(hal_host_off_called());
    }
}

/* ====================================================================== main */

typedef struct {
    const char *name;
    void (*fn)(void);
} test_t;

static const test_t TESTS[] = {
    {"json_reader", test_json_reader},
    {"json_writer", test_json_writer},
    {"ids", test_ids},
    {"bad_lines", test_bad_lines},
    {"history_full", test_history_full},
    {"key", test_key},
    {"haptic", test_haptic},
    {"haptic_restart", test_haptic_restart},
    {"start_haptic", test_start_haptic},
    {"battery", test_battery},
    {"ble_framing", test_ble_framing},
    {"session_audio", test_session_audio},
    {"stop_unconfirmed", test_stop_unconfirmed},
    {"unknown_running", test_unknown_running},
    {"mic_faults", test_mic_faults},
    {"led_selftest", test_led_selftest},
    {"link_and_off", test_link_and_off},
    {"key_to_device", test_key_to_device},
    {"pairing_window", test_pairing_window},
    {"link_queue", test_link_queue},
    {"conn_params", test_conn_params},
    {"opus", test_opus},
    {"low_battery_levels", test_low_battery_levels},
    {"low_battery_device", test_low_battery_device},
    {"fixtures", test_fixtures},
};

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <fixtures-dir> [test]\n", argv[0]);
        return 2;
    }
    g_fixtures_dir = argv[1];
    const char *only = argc > 2 ? argv[2] : NULL;
    if (getenv("BAND_TEST_LOG")) hal_host_set_log(true);
    int ran = 0;
    for (size_t i = 0; i < sizeof TESTS / sizeof TESTS[0]; i++) {
        if (only && strcmp(only, TESTS[i].name) != 0) continue;
        g_test = TESTS[i].name;
        int before = g_failures;
        TESTS[i].fn();
        printf("%-18s %s\n", TESTS[i].name, g_failures == before ? "ok" : "FAILED");
        ran++;
    }
    printf("%d tests, %d fixtures replayed, %d checks, %d ticks, %d failures\n", ran, g_fixture_count, g_checks, g_ticks,
           g_failures);
    return g_failures ? 1 : 0;
}
