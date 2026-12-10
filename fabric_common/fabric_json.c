#include "fabric_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- writer ------------------------------------------------------------- */

static void jw_putc(fabric_jw_t *w, char c)
{
    if (w->len + 1 < w->cap) {
        w->buf[w->len++] = c;
    } else {
        w->ok = false;
    }
}

static void jw_write(fabric_jw_t *w, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        jw_putc(w, s[i]);
    }
}

void fabric_jw_init(fabric_jw_t *w, char *buf, size_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->ok = cap > 0;
    if (cap > 0) {
        buf[0] = '\0';
    }
}

void fabric_jw_raw(fabric_jw_t *w, const char *s)
{
    if (s != NULL) {
        jw_write(w, s, strlen(s));
    }
}

void fabric_jw_char(fabric_jw_t *w, char c)
{
    jw_putc(w, c);
}

void fabric_jw_str(fabric_jw_t *w, const char *s)
{
    static const char hex[] = "0123456789abcdef";

    if (s == NULL) {
        fabric_jw_raw(w, "null");
        return;
    }

    jw_putc(w, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':
            jw_write(w, "\\\"", 2);
            break;
        case '\\':
            jw_write(w, "\\\\", 2);
            break;
        case '\n':
            jw_write(w, "\\n", 2);
            break;
        case '\r':
            jw_write(w, "\\r", 2);
            break;
        case '\t':
            jw_write(w, "\\t", 2);
            break;
        default:
            if (*p < 0x20) {
                char esc[6] = {'\\', 'u', '0', '0', hex[*p >> 4], hex[*p & 0x0F]};
                jw_write(w, esc, sizeof(esc));
            } else {
                jw_putc(w, (char)*p);
            }
            break;
        }
    }
    jw_putc(w, '"');
}

void fabric_jw_key(fabric_jw_t *w, const char *key)
{
    fabric_jw_str(w, key);
    jw_putc(w, ':');
}

void fabric_jw_u32(fabric_jw_t *w, uint32_t v)
{
    char tmp[12];
    snprintf(tmp, sizeof(tmp), "%lu", (unsigned long)v);
    fabric_jw_raw(w, tmp);
}

void fabric_jw_i32(fabric_jw_t *w, int32_t v)
{
    char tmp[12];
    snprintf(tmp, sizeof(tmp), "%ld", (long)v);
    fabric_jw_raw(w, tmp);
}

void fabric_jw_bool(fabric_jw_t *w, bool v)
{
    fabric_jw_raw(w, v ? "true" : "false");
}

size_t fabric_jw_finish(fabric_jw_t *w)
{
    if (w->cap > 0) {
        w->buf[w->len < w->cap ? w->len : w->cap - 1] = '\0';
    }
    return w->len;
}

/* --- reader ------------------------------------------------------------- */

static const char *skip_ws(const char *p)
{
    while (p != NULL && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        p++;
    }
    return p;
}

static const char *skip_string(const char *p)
{
    if (p == NULL || *p != '"') {
        return NULL;
    }
    p++;
    while (*p) {
        if (*p == '\\') {
            p++;
            if (*p == '\0') {
                return NULL;
            }
            if (*p == 'u') {
                for (int i = 0; i < 4; i++) {
                    p++;
                    if (*p == '\0') {
                        return NULL;
                    }
                }
            }
            p++;
        } else if (*p == '"') {
            return p + 1;
        } else if ((unsigned char)*p < 0x20) {
            return NULL;
        } else {
            p++;
        }
    }
    return NULL;
}

static int hex4(const char *p)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') {
            v |= c - '0';
        } else if (c >= 'a' && c <= 'f') {
            v |= c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            v |= c - 'A' + 10;
        } else {
            return -1;
        }
    }
    return v;
}

static size_t utf8_encode(uint32_t cp, char *out)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

/* Parses a JSON string starting at '"'. Returns pointer after the closing
 * quote, or NULL on error. The value is decoded into out (NUL terminated). */
static const char *parse_string(const char *p, char *out, size_t cap)
{
    if (p == NULL || *p != '"') {
        return NULL;
    }
    p++;
    size_t n = 0;
    while (*p) {
        if (*p == '"') {
            if (cap > 0) {
                out[n < cap ? n : cap - 1] = '\0';
            }
            return p + 1;
        }
        if (*p == '\\') {
            p++;
            char c = *p;
            if (c == '\0') {
                return NULL;
            }
            if (c == 'u') {
                int cp = hex4(p + 1);
                if (cp < 0) {
                    return NULL;
                }
                p += 5;
                char enc[3];
                size_t len = utf8_encode((uint32_t)cp, enc);
                for (size_t i = 0; i < len; i++) {
                    if (n + 1 < cap) {
                        out[n++] = enc[i];
                    }
                }
                continue;
            }
            switch (c) {
            case 'n':
                c = '\n';
                break;
            case 'r':
                c = '\r';
                break;
            case 't':
                c = '\t';
                break;
            case 'b':
                c = '\b';
                break;
            case 'f':
                c = '\f';
                break;
            default:
                break; /* \" \\ \/ and anything else: keep as is */
            }
            if (n + 1 < cap) {
                out[n++] = c;
            }
            p++;
            continue;
        }
        if ((unsigned char)*p < 0x20) {
            return NULL;
        }
        if (n + 1 < cap) {
            out[n++] = *p;
        }
        p++;
    }
    return NULL;
}

static const char *skip_value(const char *p)
{
    p = skip_ws(p);
    if (p == NULL || *p == '\0') {
        return NULL;
    }
    if (*p == '"') {
        return skip_string(p);
    }
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = (open == '{') ? '}' : ']';
        int depth = 0;
        while (*p) {
            if (*p == '"') {
                p = skip_string(p);
                if (p == NULL) {
                    return NULL;
                }
                continue;
            }
            if (*p == open) {
                depth++;
            } else if (*p == close) {
                depth--;
                if (depth == 0) {
                    return p + 1;
                }
            }
            p++;
        }
        return NULL;
    }
    /* number, true, false, null */
    const char *start = p;
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' &&
           *p != '\r' && *p != '\n') {
        p++;
    }
    return p > start ? p : NULL;
}

static const char *json_find(const char *json, const char *key)
{
    if (json == NULL || key == NULL) {
        return NULL;
    }

    const char *p = skip_ws(json);
    if (p == NULL || *p != '{') {
        return NULL;
    }
    p++;

    while (*p) {
        p = skip_ws(p);
        if (*p == '}') {
            return NULL;
        }
        if (*p != '"') {
            return NULL;
        }

        char name[64];
        p = parse_string(p, name, sizeof(name));
        if (p == NULL) {
            return NULL;
        }

        p = skip_ws(p);
        if (*p != ':') {
            return NULL;
        }
        p = skip_ws(p + 1);

        if (strcmp(name, key) == 0) {
            return p;
        }

        p = skip_value(p);
        if (p == NULL) {
            return NULL;
        }
        p = skip_ws(p);
        if (*p == ',') {
            p++;
        } else if (*p == '}') {
            return NULL;
        } else {
            return NULL;
        }
    }
    return NULL;
}

bool fabric_json_get_u32(const char *json, const char *key, uint32_t *out)
{
    const char *p = json_find(json, key);
    if (p == NULL || *p < '0' || *p > '9') {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p) {
        return false;
    }
    if (out != NULL) {
        *out = (uint32_t)v;
    }
    return true;
}

bool fabric_json_get_i32(const char *json, const char *key, int32_t *out)
{
    const char *p = json_find(json, key);
    if (p == NULL || ((*p < '0' || *p > '9') && *p != '-')) {
        return false;
    }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) {
        return false;
    }
    if (out != NULL) {
        *out = (int32_t)v;
    }
    return true;
}

bool fabric_json_get_bool(const char *json, const char *key, bool *out)
{
    const char *p = json_find(json, key);
    if (p == NULL) {
        return false;
    }
    if (strncmp(p, "true", 4) == 0) {
        if (out != NULL) {
            *out = true;
        }
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        if (out != NULL) {
            *out = false;
        }
        return true;
    }
    return false;
}

bool fabric_json_get_str(const char *json, const char *key, char *out,
                         size_t out_cap)
{
    const char *p = json_find(json, key);
    if (p == NULL || out == NULL || out_cap == 0) {
        return false;
    }
    return parse_string(p, out, out_cap) != NULL;
}

bool fabric_json_get_u16_array(const char *json, const char *key,
                               uint16_t *out, size_t max, size_t *count)
{
    const char *p = json_find(json, key);
    if (p == NULL) {
        return false;
    }
    p = skip_ws(p);
    if (*p != '[') {
        return false;
    }
    p++;

    size_t n = 0;
    while (*p) {
        p = skip_ws(p);
        if (*p == ']') {
            if (count != NULL) {
                *count = n;
            }
            return true;
        }
        if (*p < '0' || *p > '9') {
            return false;
        }
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 10);
        if (end == p) {
            return false;
        }
        if (out != NULL && n < max) {
            out[n] = (uint16_t)(v > 0xFFFF ? 0xFFFF : v);
        }
        if (n < max) {
            n++;
        }
        p = skip_ws(end);
        if (*p == ',') {
            p++;
        } else if (*p != ']') {
            return false;
        }
    }
    return false;
}
