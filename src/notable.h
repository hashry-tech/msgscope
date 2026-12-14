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
 * counted.
 *
 * A call made inside another is sent with it: the lines of one tree are kept
 * as one unit, and go or stay together. Half a tree is never sent. Plain C,
 * no QNX header.
 */
#ifndef MSGSCOPE_NOTABLE_H
#define MSGSCOPE_NOTABLE_H

#include "tracker.h"

#define NOTABLE_MAX      200     /* lines kept per interval */
#define NOTABLE_TAIL_MAX 2000
#define NOTABLE_TREE_MAX 64      /* lines of one tree; the caller cuts a bigger tree to its slowest calls */

struct notable;

struct notable *notable_new(uint64_t slow_ns);
void            notable_free(struct notable *n);

/* Is this call worth sending whole? Ask before making its line. With tail set: every call is. */
int notable_wants(const struct notable *n, const struct ms_call *c, int tail);

/* Keeps a copy of the call's line (len bytes, no newline). */
void notable_keep(struct notable *n, const struct ms_call *c, const char *line, size_t len, int tail);

/*
 * Keeps the lines of one tree as a unit. text is its `lines` lines with a
 * newline between them (none at the end), the top call's first; top is the
 * top call. cut is how many calls of the tree the caller left out of text:
 * they are counted as left out.
 *
 * NOTABLE_MAX counts lines. A unit that does not fit is left out whole and
 * its lines are counted, unless its top call was slower than those of units
 * that can make room for it: then those go, the fastest first.
 */
void notable_keep_tree(struct notable *n, const struct ms_call *top, const char *text, size_t len, size_t lines, uint64_t cut);

/* Hands out the kept units, in the order their calls ended (a tree: its top
 * call), and how many calls were left out. A unit is one line, or the lines
 * of a tree with a newline between them. Ends the interval: the next keep
 * starts an empty one. *lines is valid until then. Returns how many units
 * there are. */
size_t notable_take(struct notable *n, const char *const **lines, uint64_t *left_out);

#endif
