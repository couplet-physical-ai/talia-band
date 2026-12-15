/*
 * band_proto.h - talia-band/0.1 host command validation (docs/protocol.md section 2,
 * protocol/README.md "Denial codes").
 *
 * band_proto_parse() checks one host line against the envelope rules in the documented order and
 * fills a band_cmd_t. It never mutates anything: the replay history is only read here and is updated
 * by the caller (band_device.c) after the command has been accepted. State-dependent checks
 * (stale_session, invalid_state, ...) belong to band_device's dispatch, which also runs before any
 * side effect.
 */
#ifndef BAND_PROTO_H
#define BAND_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "band_config.h"

typedef enum {
    BAND_OK = 0,
    BAND_DENY_INVALID_ENVELOPE,
    BAND_DENY_INCOMPATIBLE_CONTRACT,
    BAND_DENY_WRONG_DEVICE,
    BAND_DENY_STALE_CONNECTION,
    BAND_DENY_INVALID_ID,
    BAND_DENY_REPLAYED_REQUEST,
    BAND_DENY_STALE_SEQUENCE,
    BAND_DENY_UNSUPPORTED,
    BAND_DENY_UNSUPPORTED_OPERATION,
    BAND_DENY_HISTORY_FULL,
    BAND_DENY_INVALID_BODY,
    BAND_DENY_CONSENT_REQUIRED,
    BAND_DENY_STALE_SESSION,
    BAND_DENY_INVALID_STATE,
    BAND_DENY_REPLAYED_SESSION,
    BAND_DENY__COUNT
} band_code_t;

const char *band_code_str(band_code_t c);

typedef enum {
    BAND_OP_STATUS,
    BAND_OP_CONSENT,
    BAND_OP_START,
    BAND_OP_STOP,
    BAND_OP_FINALIZED,
    BAND_OP_SET_TIME,
    BAND_OP_HAPTIC,
} band_op_t;

typedef enum {
    /* the four patterns a host may request with op "haptic" (band_proto.c PATTERNS) */
    BAND_HAPTIC_ACK,
    BAND_HAPTIC_DOUBLE,
    BAND_HAPTIC_ERROR,
    BAND_HAPTIC_ANSWER_READY,
    /* local only: never accepted from the host */
    BAND_HAPTIC_REC_START,       /* capture has started (REC LED confirmed on): the wearer feels every start */
    BAND_HAPTIC_PAIRING,         /* the BLE pairing window opened */
    BAND_HAPTIC_LOW_BATTERY,     /* battery low (warning), and again just before a low-battery power-off */
    BAND_HAPTIC__COUNT
} band_haptic_pattern_t;

typedef struct {
    band_op_t op;
    char      request_id[BAND_ID_MAX + 1];
    bool      has_session;
    char      session_id[BAND_ID_MAX + 1];
    int64_t   seq;
    int64_t   unix_ms;                                /* set_time */
    band_haptic_pattern_t haptic;                     /* haptic */
    char      recording_id[BAND_RECORDING_ID_MAX + 1];  /* finalized */
} band_cmd_t;

/* Bounded replay history: 64-bit FNV-1a hashes of accepted request ids and consented session ids for
 * the whole boot (a hash collision can only cause a false denial, never a false accept). */
typedef struct {
    uint64_t req[BAND_MAX_REQUESTS];
    uint16_t nreq;
    uint64_t ses[BAND_MAX_SESSIONS];
    uint16_t nses;
} band_history_t;

uint64_t band_hash(const char *s);
bool band_history_has_request(const band_history_t *h, const char *id);
bool band_history_has_session(const band_history_t *h, const char *id);
void band_history_add_request(band_history_t *h, const char *id);
void band_history_add_session(band_history_t *h, const char *id);

typedef struct {
    const char *device_id;
    const char *connection_id;
    int64_t     next_seq;
    bool        at_rest;      /* state is idle or stopped (no stop slot needs reserving) */
    const band_history_t *history;
} band_proto_ctx_t;

/* True if s is a protocol ID: [a-z][a-z0-9-]{0,63}. */
bool band_is_id(const char *s, size_t n);

/* Validate one host line (without the newline). BAND_OK fills *cmd. */
band_code_t band_proto_parse(const char *line, size_t len, const band_proto_ctx_t *ctx, band_cmd_t *cmd);

#endif
