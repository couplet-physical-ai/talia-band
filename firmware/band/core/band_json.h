/*
 * band_json.h - small strict JSON reader and writer for the Band protocol. No heap, no recursion beyond
 * BAND_MAX_JSON_DEPTH, no floating point.
 *
 * Reader: RFC 8259 grammar, UTF-8 validated, control characters in strings rejected, duplicate object keys
 * rejected, NaN/Infinity rejected, nothing but whitespace after the value. Integers without fraction or
 * exponent that fit int64 are BJ_INT; any other number is BJ_NUM (raw text kept, never converted).
 * Strings are decoded into the document's scratch buffer and NUL-terminated.
 *
 * Writer: appends compact JSON to a caller buffer; sets overflow instead of writing past the end.
 */
#ifndef BAND_JSON_H
#define BAND_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef BJ_MAX_TOK
#define BJ_MAX_TOK 520       /* a 1024-byte line holds at most ~512 values */
#endif
#ifndef BJ_MAX_STR
#define BJ_MAX_STR 4096
#endif

typedef enum { BJ_NULL, BJ_FALSE, BJ_TRUE, BJ_INT, BJ_NUM, BJ_STR, BJ_ARR, BJ_OBJ } bj_type_t;

#define BJ_NONE 0xFFFFu

typedef struct {
    uint8_t  type;
    uint16_t first;      /* first child (array element / object member value), BJ_NONE */
    uint16_t next;       /* next sibling, BJ_NONE */
    uint16_t count;      /* children */
    uint16_t key;        /* object member: scratch offset of the key, BJ_NONE otherwise */
    uint16_t key_len;
    uint16_t str;        /* BJ_STR / BJ_NUM: scratch offset */
    uint16_t str_len;
    int64_t  ival;       /* BJ_INT */
} bj_tok_t;

typedef struct {
    bj_tok_t tok[BJ_MAX_TOK];
    uint16_t ntok;
    char     scratch[BJ_MAX_STR];
    uint16_t nscratch;
} bj_doc_t;

/* Parse len bytes. Returns 0 (root is token 0) or a negative error. */
int  bj_parse(bj_doc_t *d, const char *text, size_t len);
/* Object member lookup by key; returns the value token index or -1. */
int  bj_get(const bj_doc_t *d, int obj, const char *key);
/* Key of object member value token t (NULL if t is not an object member). */
const char *bj_key(const bj_doc_t *d, int t);
/* String (or raw number text) of token t; NULL if t has neither. */
const char *bj_str(const bj_doc_t *d, int t, size_t *len);
bool bj_is_str(const bj_doc_t *d, int t, const char *s);
/* True if obj is an object whose key set is exactly keys[0..n-1]. */
bool bj_has_exact_keys(const bj_doc_t *d, int obj, const char *const *keys, size_t n);
/* Deep equality; objects compare as unordered key sets. */
bool bj_equal(const bj_doc_t *a, int ta, const bj_doc_t *b, int tb);

typedef struct {
    char    *buf;
    size_t   cap;
    size_t   len;
    bool     overflow;
    uint32_t comma;      /* bit n: a value was already written at nesting level n */
    int      depth;
    bool     key_pending;  /* a key was written; the next value belongs to it */
} bj_writer_t;

void bj_w_init(bj_writer_t *w, char *buf, size_t cap);
void bj_w_obj_begin(bj_writer_t *w);
void bj_w_obj_end(bj_writer_t *w);
void bj_w_arr_begin(bj_writer_t *w);
void bj_w_arr_end(bj_writer_t *w);
void bj_w_key(bj_writer_t *w, const char *key);          /* next value is this member's */
void bj_w_str(bj_writer_t *w, const char *s);            /* NULL writes null */
void bj_w_strn(bj_writer_t *w, const char *s, size_t n);
void bj_w_int(bj_writer_t *w, int64_t v);
void bj_w_bool(bj_writer_t *w, bool v);
void bj_w_null(bj_writer_t *w);
void bj_w_raw(bj_writer_t *w, const char *s, size_t n);   /* a pre-validated value, e.g. a BJ_NUM */
/* Re-serialise token t of d (compact, original member order). */
void bj_w_tok(bj_writer_t *w, const bj_doc_t *d, int t);
/* NUL-terminate; returns false on overflow. */
bool bj_w_finish(bj_writer_t *w);

#endif
