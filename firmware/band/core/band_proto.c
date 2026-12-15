#include "band_proto.h"

#include <string.h>

#include "band_json.h"

static const char *const CODE_STR[BAND_DENY__COUNT] = {
    [BAND_OK] = "ok",
    [BAND_DENY_INVALID_ENVELOPE] = "invalid_envelope",
    [BAND_DENY_INCOMPATIBLE_CONTRACT] = "incompatible_contract",
    [BAND_DENY_WRONG_DEVICE] = "wrong_device",
    [BAND_DENY_STALE_CONNECTION] = "stale_connection",
    [BAND_DENY_INVALID_ID] = "invalid_id",
    [BAND_DENY_REPLAYED_REQUEST] = "replayed_request",
    [BAND_DENY_STALE_SEQUENCE] = "stale_sequence",
    [BAND_DENY_UNSUPPORTED] = "unsupported",
    [BAND_DENY_UNSUPPORTED_OPERATION] = "unsupported_operation",
    [BAND_DENY_HISTORY_FULL] = "history_full",
    [BAND_DENY_INVALID_BODY] = "invalid_body",
    [BAND_DENY_CONSENT_REQUIRED] = "consent_required",
    [BAND_DENY_STALE_SESSION] = "stale_session",
    [BAND_DENY_INVALID_STATE] = "invalid_state",
    [BAND_DENY_REPLAYED_SESSION] = "replayed_session",
};

const char *band_code_str(band_code_t c)
{
    return ((unsigned)c < BAND_DENY__COUNT) ? CODE_STR[c] : "invalid_envelope";
}

/* ---------------------------------------------------------------- history */

uint64_t band_hash(const char *s)
{
    uint64_t h = 1469598103934665603ULL;
    for (; *s; s++) {
        h ^= (unsigned char)*s;
        h *= 1099511628211ULL;
    }
    return h;
}

static bool has(const uint64_t *v, uint16_t n, uint64_t h)
{
    for (uint16_t i = 0; i < n; i++)
        if (v[i] == h) return true;
    return false;
}

bool band_history_has_request(const band_history_t *h, const char *id) { return has(h->req, h->nreq, band_hash(id)); }
bool band_history_has_session(const band_history_t *h, const char *id) { return has(h->ses, h->nses, band_hash(id)); }

void band_history_add_request(band_history_t *h, const char *id)
{
    if (h->nreq < BAND_MAX_REQUESTS) h->req[h->nreq++] = band_hash(id);
}

void band_history_add_session(band_history_t *h, const char *id)
{
    if (h->nses < BAND_MAX_SESSIONS) h->ses[h->nses++] = band_hash(id);
}

/* ---------------------------------------------------------------- helpers */

bool band_is_id(const char *s, size_t n)
{
    if (n < 1 || n > BAND_ID_MAX || s[0] < 'a' || s[0] > 'z') return false;
    for (size_t i = 1; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

static bool is_recording_id(const char *s, size_t n)
{
    if (n < 1 || n > BAND_RECORDING_ID_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == ':' || c == '-'))
            return false;
    }
    return true;
}

/* True if token t is a string equal to s (exact bytes, no NUL tricks: lengths must match). */
static bool str_eq(const bj_doc_t *d, int t, const char *s)
{
    return bj_is_str(d, t, s);
}

static bool id_tok(const bj_doc_t *d, int t, char *out)
{
    size_t n;
    if (t < 0 || d->tok[t].type != BJ_STR) return false;
    const char *v = bj_str(d, t, &n);
    if (!band_is_id(v, n)) return false;
    memcpy(out, v, n);
    out[n] = '\0';
    return true;
}

static const char *const OPS[] = {"status", "consent", "start", "stop", "finalized", "set_time", "haptic"};
/* Host-requestable patterns only, in band_haptic_pattern_t order; rec_start and pairing are local. */
static const char *const PATTERNS[] = {"ack", "double", "error", "answer_ready"};

/* The parse document is large (BJ_MAX_TOK tokens); one static instance, the core is single-threaded. */
static bj_doc_t g_doc;

band_code_t band_proto_parse(const char *line, size_t len, const band_proto_ctx_t *ctx, band_cmd_t *cmd)
{
    static const char *const OUTER[] = {"type", "command"};
    static const char *const FIELDS[] = {"contract", "device_id", "connection_id", "request_id",
                                         "seq", "session_id", "op", "body"};
    bj_doc_t *d = &g_doc;
    memset(cmd, 0, sizeof *cmd);

    /* invalid_envelope */
    if (len > BAND_MAX_LINE || bj_parse(d, line, len) != 0) return BAND_DENY_INVALID_ENVELOPE;
    if (!bj_has_exact_keys(d, 0, OUTER, 2) || !str_eq(d, bj_get(d, 0, "type"), "command"))
        return BAND_DENY_INVALID_ENVELOPE;
    int c = bj_get(d, 0, "command");
    if (!bj_has_exact_keys(d, c, FIELDS, 8)) return BAND_DENY_INVALID_ENVELOPE;

    /* identity */
    if (!str_eq(d, bj_get(d, c, "contract"), BAND_CONTRACT)) return BAND_DENY_INCOMPATIBLE_CONTRACT;
    if (!str_eq(d, bj_get(d, c, "device_id"), ctx->device_id)) return BAND_DENY_WRONG_DEVICE;
    if (!ctx->connection_id || !str_eq(d, bj_get(d, c, "connection_id"), ctx->connection_id))
        return BAND_DENY_STALE_CONNECTION;

    /* request id, replay, sequence */
    if (!id_tok(d, bj_get(d, c, "request_id"), cmd->request_id)) return BAND_DENY_INVALID_ID;
    if (band_history_has_request(ctx->history, cmd->request_id)) return BAND_DENY_REPLAYED_REQUEST;
    int t = bj_get(d, c, "seq");
    if (d->tok[t].type != BJ_INT || d->tok[t].ival != ctx->next_seq) return BAND_DENY_STALE_SEQUENCE;
    cmd->seq = d->tok[t].ival;

    /* session id */
    t = bj_get(d, c, "session_id");
    if (d->tok[t].type == BJ_NULL) {
        cmd->has_session = false;
    } else if (id_tok(d, t, cmd->session_id)) {
        cmd->has_session = true;
    } else {
        return BAND_DENY_INVALID_ID;
    }

    /* operation */
    t = bj_get(d, c, "op");
    if (str_eq(d, t, "playback")) return BAND_DENY_UNSUPPORTED;   /* shared envelope op; the Band has no speaker */
    int op = -1;
    for (size_t i = 0; i < sizeof OPS / sizeof OPS[0]; i++)
        if (str_eq(d, t, OPS[i])) op = (int)i;
    if (op < 0) return BAND_DENY_UNSUPPORTED_OPERATION;
    cmd->op = (band_op_t)op;

    /* bounded history: keep one slot for a stop while anything is active */
    bool reserve_stop = op == BAND_OP_CONSENT || op == BAND_OP_START || !ctx->at_rest;
    unsigned limit = BAND_MAX_REQUESTS - ((reserve_stop && op != BAND_OP_STOP) ? 1u : 0u);
    if (ctx->history->nreq >= limit) return BAND_DENY_HISTORY_FULL;

    /* body */
    int b = bj_get(d, c, "body");
    if (d->tok[b].type != BJ_OBJ) return BAND_DENY_INVALID_BODY;
    switch (cmd->op) {
    case BAND_OP_CONSENT: {
        static const char *const K[] = {"recording", "talk_back", "destination", "retention"};
        if (!bj_has_exact_keys(d, b, K, 4)) return BAND_DENY_INVALID_BODY;
        if (d->tok[bj_get(d, b, "recording")].type != BJ_TRUE) return BAND_DENY_CONSENT_REQUIRED;
        int tb = bj_get(d, b, "talk_back");
        if (d->tok[tb].type != BJ_TRUE && d->tok[tb].type != BJ_FALSE) return BAND_DENY_INVALID_BODY;
        if (d->tok[tb].type == BJ_TRUE) return BAND_DENY_UNSUPPORTED;
        if (!str_eq(d, bj_get(d, b, "destination"), "transcription-backend") || !str_eq(d, bj_get(d, b, "retention"), "transcription-backend-default"))
            return BAND_DENY_INVALID_BODY;
        break;
    }
    case BAND_OP_FINALIZED: {
        static const char *const K[] = {"remote", "recording_id"};
        if (!bj_has_exact_keys(d, b, K, 2) || !str_eq(d, bj_get(d, b, "remote"), "transcription-backend")) return BAND_DENY_INVALID_BODY;
        int r = bj_get(d, b, "recording_id");
        size_t n;
        const char *v = d->tok[r].type == BJ_STR ? bj_str(d, r, &n) : NULL;
        if (!v || !is_recording_id(v, n)) return BAND_DENY_INVALID_BODY;
        memcpy(cmd->recording_id, v, n);
        cmd->recording_id[n] = '\0';
        break;
    }
    case BAND_OP_SET_TIME: {
        static const char *const K[] = {"unix_ms"};
        if (!bj_has_exact_keys(d, b, K, 1)) return BAND_DENY_INVALID_BODY;
        int u = bj_get(d, b, "unix_ms");
        if (d->tok[u].type != BJ_INT || d->tok[u].ival <= 0 || d->tok[u].ival > BAND_MAX_UNIX_MS) return BAND_DENY_INVALID_BODY;
        cmd->unix_ms = d->tok[u].ival;
        break;
    }
    case BAND_OP_HAPTIC: {
        static const char *const K[] = {"pattern"};
        if (!bj_has_exact_keys(d, b, K, 1)) return BAND_DENY_INVALID_BODY;
        int p = bj_get(d, b, "pattern");
        int found = -1;
        for (size_t i = 0; i < sizeof PATTERNS / sizeof PATTERNS[0]; i++)
            if (str_eq(d, p, PATTERNS[i])) found = (int)i;
        if (found < 0) return BAND_DENY_INVALID_BODY;
        cmd->haptic = (band_haptic_pattern_t)found;
        break;
    }
    default:
        if (d->tok[b].count != 0) return BAND_DENY_INVALID_BODY;
        break;
    }
    return BAND_OK;
}
