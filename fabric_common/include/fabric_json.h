/*
 * Minimal JSON helpers used by the server web API and the MQTT cloud link.
 *
 * The writer is a bounded string builder. The reader is a tiny recursive
 * descent parser that extracts flat members of the top-level object and
 * arrays of numbers. It is not a general purpose JSON library: payloads are
 * small, flat and produced by this project (or by its web UI).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool ok; /* false once the buffer overflowed */
} fabric_jw_t;

void fabric_jw_init(fabric_jw_t *w, char *buf, size_t cap);
void fabric_jw_raw(fabric_jw_t *w, const char *s);
void fabric_jw_char(fabric_jw_t *w, char c);

/* Writes a quoted, escaped JSON string. NULL is written as null. */
void fabric_jw_str(fabric_jw_t *w, const char *s);

/* Writes "key": (with quotes and colon). */
void fabric_jw_key(fabric_jw_t *w, const char *key);

void fabric_jw_u32(fabric_jw_t *w, uint32_t v);
void fabric_jw_i32(fabric_jw_t *w, int32_t v);
void fabric_jw_bool(fabric_jw_t *w, bool v);

/* NUL-terminates the buffer if possible; returns current length. */
size_t fabric_jw_finish(fabric_jw_t *w);

/* --- reader ------------------------------------------------------------- */

bool fabric_json_get_u32(const char *json, const char *key, uint32_t *out);
bool fabric_json_get_i32(const char *json, const char *key, int32_t *out);
bool fabric_json_get_bool(const char *json, const char *key, bool *out);
bool fabric_json_get_str(const char *json, const char *key, char *out,
                         size_t out_cap);
/* Parses [a,b,c] into out[0..max-1]; *count receives the number parsed. */
bool fabric_json_get_u16_array(const char *json, const char *key,
                               uint16_t *out, size_t max, size_t *count);

#ifdef __cplusplus
}
#endif
