/*
 * notable: the calls of one interval that are sent to the fleet server in
 * full.
 *
 * A call is notable when it was slow (its total time is at or above the
 * limit) or got no reply. Other failed calls are not: ENOENT is normal, and
 * they are counted per error name in the summary anyway.
 *
 * At most NOTABLE_MAX are kept per interval, the slowest ones. During a live
 * tail every call is kept, up to NOTABLE_TAIL_MAX. What does not fit is
 * counted. Plain C, no QNX header.
 */
#ifndef MSGSCOPE_NOTABLE_H
#define MSGSCOPE_NOTABLE_H

#include "tracker.h"

#define NOTABLE_MAX      200
#define NOTABLE_TAIL_MAX 2000

struct notable;

struct notable *notable_new(uint64_t slow_ns);
void            notable_free(struct notable *n);

/* Is this call worth sending whole? Ask before making its line. With tail set: every call is. */
int notable_wants(const struct notable *n, const struct ms_call *c, int tail);

/* Keeps a copy of the call's line (len bytes, no newline). */
void notable_keep(struct notable *n, const struct ms_call *c, const char *line, size_t len, int tail);

/* Hands out the kept lines, in the order the calls ended, and how many calls
 * were left out. Ends the interval: the next notable_keep() starts an empty
 * one. *lines is valid until then. Returns how many lines there are. */
size_t notable_take(struct notable *n, const char *const **lines, uint64_t *left_out);

#endif
