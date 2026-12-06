/* buf: see buf.h. */
#include "buf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void buf_init(struct buf *b)
{
    memset(b, 0, sizeof(*b));
}

void buf_free(struct buf *b)
{
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
    b->failed = 0;
}

void buf_reset(struct buf *b)
{
    b->len = 0;
    b->failed = 0;
    if (b->p != NULL) b->p[0] = '\0';
}

void buf_set_limit(struct buf *b, size_t limit)
{
    b->limit = limit;
}

/* Makes room for `more` bytes and the 0 after them. 0 when that cannot be done. */
static int room(struct buf *b, size_t more)
{
    if (b->failed) return 0;
    size_t want = b->len + more + 1;
    if (b->limit != 0 && want > b->limit) { b->failed = 1; return 0; }
    if (want <= b->cap) return 1;

    size_t cap = b->cap != 0 ? b->cap : 256;
    while (cap < want) cap *= 2;
    if (b->limit != 0 && cap > b->limit) cap = b->limit;
    char *p = realloc(b->p, cap);
    if (p == NULL) { b->failed = 1; return 0; }
    b->p = p;
    b->cap = cap;
    return 1;
}

void buf_append(struct buf *b, const char *data, size_t len)
{
    if (!room(b, len)) return;
    memcpy(b->p + b->len, data, len);
    b->len += len;
    b->p[b->len] = '\0';
}

void buf_puts(struct buf *b, const char *s)
{
    buf_append(b, s, strlen(s));
}

void buf_printf(struct buf *b, const char *fmt, ...)
{
    va_list ap, again;
    va_start(ap, fmt);
    va_copy(again, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);          /* how long will it be? */
    va_end(ap);
    if (n >= 0 && room(b, (size_t)n)) {
        vsnprintf(b->p + b->len, (size_t)n + 1, fmt, again);
        b->len += (size_t)n;
    } else if (n < 0) {
        b->failed = 1;
    }
    va_end(again);
}

void buf_json_string(struct buf *b, const char *s)
{
    if (s == NULL) { buf_puts(b, "null"); return; }
    buf_append(b, "\"", 1);
    for (; *s != '\0'; s++) {
        unsigned char ch = (unsigned char)*s;
        switch (ch) {
        case '"':  buf_append(b, "\\\"", 2); break;
        case '\\': buf_append(b, "\\\\", 2); break;
        case '\n': buf_append(b, "\\n", 2); break;
        case '\r': buf_append(b, "\\r", 2); break;
        case '\t': buf_append(b, "\\t", 2); break;
        default:
            if (ch < 0x20) buf_printf(b, "\\u%04x", ch);
            else           buf_append(b, s, 1);
        }
    }
    buf_append(b, "\"", 1);
}

int buf_ok(const struct buf *b)
{
    return !b->failed;
}

const char *buf_text(const struct buf *b)
{
    return b->p != NULL ? b->p : "";
}

char *buf_take(struct buf *b, size_t *len)
{
    char *p = NULL;
    if (len != NULL) *len = 0;
    if (!b->failed && b->len > 0) {
        p = b->p;
        if (len != NULL) *len = b->len;
        b->p = NULL;
        b->cap = 0;
    }
    b->len = 0;
    b->failed = 0;
    if (b->p != NULL) b->p[0] = '\0';
    return p;
}
