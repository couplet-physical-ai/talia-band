#include "band_json.h"

#include <string.h>

#include "band_config.h"

/* ====================================================================== reader */

typedef struct {
    bj_doc_t   *d;
    const char *s;
    size_t      n, i;
    int         depth;
} bj_p_t;

enum { BJ_ERR_SYNTAX = -1, BJ_ERR_FULL = -2, BJ_ERR_DEPTH = -3, BJ_ERR_DUP = -4, BJ_ERR_UTF8 = -5 };

static void skip_ws(bj_p_t *p)
{
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' || p->s[p->i] == '\r'))
        p->i++;
}

static int new_tok(bj_p_t *p, uint8_t type)
{
    if (p->d->ntok >= BJ_MAX_TOK) return BJ_ERR_FULL;
    int t = p->d->ntok++;
    bj_tok_t *k = &p->d->tok[t];
    memset(k, 0, sizeof *k);
    k->type = type;
    k->first = k->next = k->key = k->str = BJ_NONE;
    return t;
}

static int put_byte(bj_p_t *p, char c)
{
    if (p->d->nscratch >= BJ_MAX_STR) return BJ_ERR_FULL;
    p->d->scratch[p->d->nscratch++] = c;
    return 0;
}

static int put_utf8(bj_p_t *p, uint32_t cp)
{
    char b[4];
    int n;
    if (cp < 0x80) { b[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { b[0] = (char)(0xC0 | (cp >> 6)); b[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) {
        b[0] = (char)(0xE0 | (cp >> 12)); b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
    } else {
        b[0] = (char)(0xF0 | (cp >> 18)); b[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
    }
    for (int k = 0; k < n; k++)
        if (put_byte(p, b[k])) return BJ_ERR_FULL;
    return 0;
}

static int hex4(bj_p_t *p, uint32_t *out)
{
    uint32_t v = 0;
    if (p->i + 4 > p->n) return BJ_ERR_SYNTAX;
    for (int k = 0; k < 4; k++) {
        char c = p->s[p->i++];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
        else return BJ_ERR_SYNTAX;
    }
    *out = v;
    return 0;
}

/* Validates one raw UTF-8 sequence starting at p->i and copies it. */
static int copy_utf8(bj_p_t *p)
{
    const unsigned char *u = (const unsigned char *)p->s;
    unsigned char c = u[p->i];
    int len;
    uint32_t cp;
    if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
    else return BJ_ERR_UTF8;
    if (p->i + (size_t)len > p->n) return BJ_ERR_UTF8;
    for (int k = 1; k < len; k++) {
        if ((u[p->i + (size_t)k] & 0xC0) != 0x80) return BJ_ERR_UTF8;
        cp = (cp << 6) | (u[p->i + (size_t)k] & 0x3F);
    }
    if ((len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)))
        return BJ_ERR_UTF8;
    for (int k = 0; k < len; k++)
        if (put_byte(p, p->s[p->i + (size_t)k])) return BJ_ERR_FULL;
    p->i += (size_t)len;
    return 0;
}

/* Parses a string at p->s[p->i] == '"'; stores offset/len of the decoded bytes. */
static int parse_string(bj_p_t *p, uint16_t *off, uint16_t *len)
{
    p->i++;
    *off = p->d->nscratch;
    for (;;) {
        if (p->i >= p->n) return BJ_ERR_SYNTAX;
        unsigned char c = (unsigned char)p->s[p->i];
        if (c == '"') { p->i++; break; }
        if (c < 0x20) return BJ_ERR_SYNTAX;
        if (c == '\\') {
            p->i++;
            if (p->i >= p->n) return BJ_ERR_SYNTAX;
            char e = p->s[p->i++];
            int rc = 0;
            switch (e) {
            case '"': rc = put_byte(p, '"'); break;
            case '\\': rc = put_byte(p, '\\'); break;
            case '/': rc = put_byte(p, '/'); break;
            case 'b': rc = put_byte(p, '\b'); break;
            case 'f': rc = put_byte(p, '\f'); break;
            case 'n': rc = put_byte(p, '\n'); break;
            case 'r': rc = put_byte(p, '\r'); break;
            case 't': rc = put_byte(p, '\t'); break;
            case 'u': {
                uint32_t cp;
                if (hex4(p, &cp)) return BJ_ERR_SYNTAX;
                if (cp >= 0xD800 && cp <= 0xDBFF && p->i + 6 <= p->n && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
                    size_t save = p->i;
                    uint32_t lo;
                    p->i += 2;
                    if (hex4(p, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    else p->i = save;
                }
                rc = put_utf8(p, cp);   /* a lone surrogate is kept (as Python does); it never equals an ID */
                break;
            }
            default: return BJ_ERR_SYNTAX;
            }
            if (rc) return rc;
        } else if (c < 0x80) {
            if (put_byte(p, (char)c)) return BJ_ERR_FULL;
            p->i++;
        } else {
            int rc = copy_utf8(p);
            if (rc) return rc;
        }
    }
    *len = (uint16_t)(p->d->nscratch - *off);
    return put_byte(p, '\0');
}

static int parse_number(bj_p_t *p, int t)
{
    size_t start = p->i;
    bool neg = false, integer = true, overflow = false;
    uint64_t mag = 0;
    if (p->s[p->i] == '-') { neg = true; p->i++; }
    if (p->i >= p->n) return BJ_ERR_SYNTAX;
    if (p->s[p->i] == '0') {
        p->i++;
    } else if (p->s[p->i] >= '1' && p->s[p->i] <= '9') {
        while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
            uint64_t dgt = (uint64_t)(p->s[p->i] - '0');
            if (mag > (UINT64_MAX - dgt) / 10) overflow = true;
            else mag = mag * 10 + dgt;
            p->i++;
        }
    } else {
        return BJ_ERR_SYNTAX;
    }
    if (p->i < p->n && p->s[p->i] == '.') {
        integer = false;
        p->i++;
        if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return BJ_ERR_SYNTAX;
        while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') p->i++;
    }
    if (p->i < p->n && (p->s[p->i] == 'e' || p->s[p->i] == 'E')) {
        integer = false;
        p->i++;
        if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-')) p->i++;
        if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return BJ_ERR_SYNTAX;
        while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') p->i++;
    }
    bj_tok_t *k = &p->d->tok[t];
    if (integer && !overflow && (neg ? mag <= (uint64_t)INT64_MAX + 1u : mag <= (uint64_t)INT64_MAX)) {
        k->type = BJ_INT;
        k->ival = neg ? (mag == (uint64_t)INT64_MAX + 1u ? INT64_MIN : -(int64_t)mag) : (int64_t)mag;
    } else {
        k->type = BJ_NUM;   /* fraction, exponent or out of int64: never an integer for the protocol */
    }
    size_t n = p->i - start;
    k->str = p->d->nscratch;
    k->str_len = (uint16_t)n;
    for (size_t j = 0; j < n; j++)
        if (put_byte(p, p->s[start + j])) return BJ_ERR_FULL;
    return put_byte(p, '\0');
}

static int parse_literal(bj_p_t *p, const char *lit)
{
    size_t n = strlen(lit);
    if (p->i + n > p->n || memcmp(p->s + p->i, lit, n) != 0) return BJ_ERR_SYNTAX;
    p->i += n;
    return 0;
}

static int parse_value(bj_p_t *p, int *out);

static int parse_container(bj_p_t *p, int t, bool is_obj)
{
    char close = is_obj ? '}' : ']';
    int last = -1;
    if (++p->depth > BAND_MAX_JSON_DEPTH) return BJ_ERR_DEPTH;
    p->i++;
    skip_ws(p);
    if (p->i < p->n && p->s[p->i] == close) {
        p->i++;
        p->depth--;
        return 0;
    }
    for (;;) {
        uint16_t koff = BJ_NONE, klen = 0;
        skip_ws(p);
        if (is_obj) {
            if (p->i >= p->n || p->s[p->i] != '"') return BJ_ERR_SYNTAX;
            int rc = parse_string(p, &koff, &klen);
            if (rc) return rc;
            for (uint16_t c = p->d->tok[t].first; c != BJ_NONE; c = p->d->tok[c].next) {
                const bj_tok_t *m = &p->d->tok[c];
                if (m->key_len == klen && memcmp(p->d->scratch + m->key, p->d->scratch + koff, klen) == 0) return BJ_ERR_DUP;
            }
            skip_ws(p);
            if (p->i >= p->n || p->s[p->i] != ':') return BJ_ERR_SYNTAX;
            p->i++;
        }
        int v;
        int rc = parse_value(p, &v);
        if (rc) return rc;
        p->d->tok[v].key = koff;
        p->d->tok[v].key_len = klen;
        if (last < 0) p->d->tok[t].first = (uint16_t)v;
        else p->d->tok[last].next = (uint16_t)v;
        last = v;
        p->d->tok[t].count++;
        skip_ws(p);
        if (p->i >= p->n) return BJ_ERR_SYNTAX;
        if (p->s[p->i] == ',') { p->i++; continue; }
        if (p->s[p->i] == close) { p->i++; break; }
        return BJ_ERR_SYNTAX;
    }
    p->depth--;
    return 0;
}

static int parse_value(bj_p_t *p, int *out)
{
    skip_ws(p);
    if (p->i >= p->n) return BJ_ERR_SYNTAX;
    char c = p->s[p->i];
    int t, rc;
    switch (c) {
    case '{': t = new_tok(p, BJ_OBJ); if (t < 0) return t; rc = parse_container(p, t, true); break;
    case '[': t = new_tok(p, BJ_ARR); if (t < 0) return t; rc = parse_container(p, t, false); break;
    case '"':
        t = new_tok(p, BJ_STR);
        if (t < 0) return t;
        rc = parse_string(p, &p->d->tok[t].str, &p->d->tok[t].str_len);
        break;
    case 't': t = new_tok(p, BJ_TRUE); if (t < 0) return t; rc = parse_literal(p, "true"); break;
    case 'f': t = new_tok(p, BJ_FALSE); if (t < 0) return t; rc = parse_literal(p, "false"); break;
    case 'n': t = new_tok(p, BJ_NULL); if (t < 0) return t; rc = parse_literal(p, "null"); break;
    default:
        if (c != '-' && (c < '0' || c > '9')) return BJ_ERR_SYNTAX;
        t = new_tok(p, BJ_NUM);
        if (t < 0) return t;
        rc = parse_number(p, t);
        break;
    }
    *out = t;
    return rc;
}

int bj_parse(bj_doc_t *d, const char *text, size_t len)
{
    bj_p_t p = {d, text, len, 0, 0};
    int root;
    d->ntok = 0;
    d->nscratch = 0;
    int rc = parse_value(&p, &root);
    if (rc) return rc;
    skip_ws(&p);
    return p.i == p.n ? 0 : BJ_ERR_SYNTAX;
}

int bj_get(const bj_doc_t *d, int obj, const char *key)
{
    if (obj < 0 || d->tok[obj].type != BJ_OBJ) return -1;
    size_t kl = strlen(key);
    for (uint16_t c = d->tok[obj].first; c != BJ_NONE; c = d->tok[c].next)
        if (d->tok[c].key_len == kl && memcmp(d->scratch + d->tok[c].key, key, kl) == 0) return c;
    return -1;
}

const char *bj_key(const bj_doc_t *d, int t)
{
    if (t < 0 || d->tok[t].key == BJ_NONE) return NULL;
    return d->scratch + d->tok[t].key;
}

const char *bj_str(const bj_doc_t *d, int t, size_t *len)
{
    if (t < 0 || d->tok[t].str == BJ_NONE) return NULL;
    if (len) *len = d->tok[t].str_len;
    return d->scratch + d->tok[t].str;
}

bool bj_is_str(const bj_doc_t *d, int t, const char *s)
{
    size_t n = 0;
    if (t < 0 || d->tok[t].type != BJ_STR) return false;
    const char *v = bj_str(d, t, &n);
    return n == strlen(s) && memcmp(v, s, n) == 0;
}

bool bj_has_exact_keys(const bj_doc_t *d, int obj, const char *const *keys, size_t n)
{
    if (obj < 0 || d->tok[obj].type != BJ_OBJ || d->tok[obj].count != n) return false;
    for (size_t k = 0; k < n; k++)
        if (bj_get(d, obj, keys[k]) < 0) return false;   /* keys are unique, so count + presence = equality */
    return true;
}

bool bj_equal(const bj_doc_t *a, int ta, const bj_doc_t *b, int tb)
{
    const bj_tok_t *x = &a->tok[ta], *y = &b->tok[tb];
    if (x->type != y->type) return false;
    switch (x->type) {
    case BJ_NULL: case BJ_TRUE: case BJ_FALSE: return true;
    case BJ_INT: return x->ival == y->ival;
    case BJ_NUM: case BJ_STR:
        return x->str_len == y->str_len && memcmp(a->scratch + x->str, b->scratch + y->str, x->str_len) == 0;
    case BJ_ARR: {
        if (x->count != y->count) return false;
        uint16_t i = x->first, j = y->first;
        while (i != BJ_NONE) {
            if (!bj_equal(a, i, b, j)) return false;
            i = a->tok[i].next;
            j = b->tok[j].next;
        }
        return true;
    }
    case BJ_OBJ:
        if (x->count != y->count) return false;
        for (uint16_t i = x->first; i != BJ_NONE; i = a->tok[i].next) {
            int j = bj_get(b, tb, a->scratch + a->tok[i].key);
            if (j < 0 || !bj_equal(a, i, b, j)) return false;
        }
        return true;
    default: return false;
    }
}

/* ====================================================================== writer */

static void w_put(bj_writer_t *w, const char *s, size_t n)
{
    if (w->overflow || w->len + n >= w->cap) {   /* keep one byte for the NUL */
        w->overflow = true;
        return;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
}

static void w_c(bj_writer_t *w, char c)
{
    w_put(w, &c, 1);
}

/* Before a value: a comma if this level already has one. */
static void w_sep(bj_writer_t *w)
{
    uint32_t bit = 1u << (w->depth & 31);
    if (w->comma & bit) w_c(w, ',');
    w->comma |= bit;
}

void bj_w_init(bj_writer_t *w, char *buf, size_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->overflow = cap == 0;
    w->comma = 0;
    w->depth = 0;
    w->key_pending = false;
}

static void w_value_prefix(bj_writer_t *w)
{
    if (w->key_pending) w->key_pending = false;
    else w_sep(w);
}

static void w_open(bj_writer_t *w, char c)
{
    w_value_prefix(w);
    w_c(w, c);
    w->depth++;
    w->comma &= ~(1u << (w->depth & 31));
}

static void w_close(bj_writer_t *w, char c)
{
    w->key_pending = false;
    w->comma &= ~(1u << (w->depth & 31));
    w->depth--;
    w_c(w, c);
}

void bj_w_obj_begin(bj_writer_t *w) { w_open(w, '{'); }
void bj_w_obj_end(bj_writer_t *w) { w_close(w, '}'); }
void bj_w_arr_begin(bj_writer_t *w) { w_open(w, '['); }
void bj_w_arr_end(bj_writer_t *w) { w_close(w, ']'); }

static void w_escaped(bj_writer_t *w, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    w_c(w, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') w_put(w, "\\\"", 2);
        else if (c == '\\') w_put(w, "\\\\", 2);
        else if (c == '\n') w_put(w, "\\n", 2);
        else if (c == '\r') w_put(w, "\\r", 2);
        else if (c == '\t') w_put(w, "\\t", 2);
        else if (c < 0x20) {
            char u[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            w_put(w, u, 6);
        } else w_c(w, (char)c);
    }
    w_c(w, '"');
}

void bj_w_key(bj_writer_t *w, const char *key)
{
    w_sep(w);
    w_escaped(w, key, strlen(key));
    w_c(w, ':');
    w->key_pending = true;
}

void bj_w_strn(bj_writer_t *w, const char *s, size_t n)
{
    w_value_prefix(w);
    w_escaped(w, s, n);
}

void bj_w_str(bj_writer_t *w, const char *s)
{
    if (!s) {
        bj_w_null(w);
        return;
    }
    bj_w_strn(w, s, strlen(s));
}

void bj_w_int(bj_writer_t *w, int64_t v)
{
    char tmp[24];
    int n = 0;
    uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    do {
        tmp[n++] = (char)('0' + m % 10);
        m /= 10;
    } while (m);
    if (v < 0) tmp[n++] = '-';
    char out[24];
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    w_value_prefix(w);
    w_put(w, out, (size_t)n);
}

void bj_w_bool(bj_writer_t *w, bool v)
{
    w_value_prefix(w);
    if (v) w_put(w, "true", 4);
    else w_put(w, "false", 5);
}

void bj_w_null(bj_writer_t *w)
{
    w_value_prefix(w);
    w_put(w, "null", 4);
}

void bj_w_raw(bj_writer_t *w, const char *s, size_t n)
{
    w_value_prefix(w);
    w_put(w, s, n);
}

void bj_w_tok(bj_writer_t *w, const bj_doc_t *d, int t)
{
    const bj_tok_t *k = &d->tok[t];
    switch (k->type) {
    case BJ_NULL: bj_w_null(w); break;
    case BJ_TRUE: bj_w_bool(w, true); break;
    case BJ_FALSE: bj_w_bool(w, false); break;
    case BJ_INT: bj_w_int(w, k->ival); break;
    case BJ_NUM: bj_w_raw(w, d->scratch + k->str, k->str_len); break;
    case BJ_STR: bj_w_strn(w, d->scratch + k->str, k->str_len); break;
    case BJ_ARR:
        bj_w_arr_begin(w);
        for (uint16_t c = k->first; c != BJ_NONE; c = d->tok[c].next) bj_w_tok(w, d, c);
        bj_w_arr_end(w);
        break;
    case BJ_OBJ:
        bj_w_obj_begin(w);
        for (uint16_t c = k->first; c != BJ_NONE; c = d->tok[c].next) {
            bj_w_key(w, d->scratch + d->tok[c].key);
            bj_w_tok(w, d, c);
        }
        bj_w_obj_end(w);
        break;
    default: break;
    }
}

bool bj_w_finish(bj_writer_t *w)
{
    if (w->overflow) {
        if (w->cap) w->buf[0] = '\0';
        return false;
    }
    w->buf[w->len] = '\0';
    return true;
}
