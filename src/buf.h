/*
 * buf: a text buffer that grows.
 *
 * msgscope builds the text of a batch in memory before it is sent. QNX has no
 * open_memstream(), so that cannot be done through a FILE.
 *
 * When memory runs out, or the limit is reached, the buffer is marked as
 * failed and every later write does nothing. So a caller may write a whole
 * text and check once at the end. Plain C, no QNX header.
 */
#ifndef MSGSCOPE_BUF_H
#define MSGSCOPE_BUF_H

#include <stddef.h>

struct buf {
    char  *p;        /* the text, always ended by a 0 once anything is in it */
    size_t len;      /* its length, without the 0 */
    size_t cap;
    size_t limit;    /* the buffer never holds more than this many bytes with the 0. 0: no limit. */
    int    failed;
};

void buf_init(struct buf *b);
void buf_free(struct buf *b);

/* Empties the buffer and keeps its memory. A failed buffer is usable again. */
void buf_reset(struct buf *b);

void buf_set_limit(struct buf *b, size_t limit);

void buf_append(struct buf *b, const char *data, size_t len);
void buf_puts(struct buf *b, const char *s);

#if defined(__GNUC__)
void buf_printf(struct buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#else
void buf_printf(struct buf *b, const char *fmt, ...);
#endif

/* Writes s as a JSON string, with quotes, and with ", \ and control characters escaped. NULL gives null. */
void buf_json_string(struct buf *b, const char *s);

/* 1 while nothing has failed. */
int buf_ok(const struct buf *b);

/* The text, or "" for an empty buffer. Valid until the next write. */
const char *buf_text(const struct buf *b);

/* Hands the text over: the caller frees it. The buffer is empty afterwards.
 * NULL when the buffer had failed, or is empty. */
char *buf_take(struct buf *b, size_t *len);

#endif
